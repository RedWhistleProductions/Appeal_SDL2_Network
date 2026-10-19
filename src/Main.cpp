#ifdef __MINGW32__
#include "SDL2/SDL.h"
#include "SDL2/SDL_net.h"
#endif

#ifdef __linux__
#include <SDL2/SDL.h>
#include <SDL2/SDL_net.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "File_IO.h"

struct Endpoint
{
    std::string Host;
    int Port = 0;
};

struct Client_Connection
{
    TCPsocket Socket = nullptr;
    std::string Buffer;
    std::string Last_Data;
};

struct Server_Listener
{
    TCPsocket Socket = nullptr;
    std::string Type;
    int Port = 0;
};

struct Server_Connection
{
    TCPsocket Socket = nullptr;
    std::string Type;
    std::string Buffer;
};

std::atomic<bool> DEBUG(false);
std::atomic<bool> Server_Running(false);
bool Network_Ready = false;
std::string Resources = "./Resources";
std::string HTML_Path = "./Resources/Network/HTML";

std::mutex Network_Mutex;
std::mutex Config_Mutex;
std::mutex Client_Mutex;

std::map<std::string, Endpoint> Endpoints = {
    {"HTTP", {"127.0.0.1", 8080}},
    {"ECHO", {"127.0.0.1", 34567}},
    {"APPEAL", {"127.0.0.1", 34568}},
    {"CHAT", {"127.0.0.1", 34569}}
};

std::map<std::string, Client_Connection> Clients;
std::map<int, Server_Listener> Server_Listeners;
std::map<std::uint64_t, Server_Connection> Server_Connections;
std::uint64_t Next_Server_Connection = 1;
SDLNet_SocketSet Server_Socket_Set = nullptr;
std::thread Server_Thread;

void Log(const std::string &Message)
{
    if(DEBUG.load())
    {
        std::cout << Message << std::endl;
    }
}

std::string Upper(std::string Value)
{
    std::transform(Value.begin(), Value.end(), Value.begin(),
        [](unsigned char Character)
        {
            return static_cast<char>(std::toupper(Character));
        });
    return Value;
}

std::string Trim_Line(std::string Line)
{
    while(!Line.empty() && (Line.back() == '\n' || Line.back() == '\r'))
    {
        Line.pop_back();
    }
    return Line;
}

bool Ensure_Network()
{
    std::lock_guard<std::mutex> Lock(Network_Mutex);
    if(Network_Ready)
    {
        return true;
    }

    if(SDLNet_Init() < 0)
    {
        Log(std::string("SDL_net could not initialize: ") + SDLNet_GetError());
        return false;
    }

    Network_Ready = true;
    return true;
}

bool Get_Endpoint(const std::string &Type, Endpoint &Value)
{
    std::lock_guard<std::mutex> Lock(Config_Mutex);
    auto It = Endpoints.find(Upper(Type));
    if(It == Endpoints.end() || It->second.Port < 1 || It->second.Port > 65535)
    {
        return false;
    }

    Value = It->second;
    return true;
}

bool Send_All(TCPsocket Socket, const char *Data, std::size_t Size)
{
    std::size_t Sent_Total = 0;
    while(Sent_Total < Size)
    {
        int Sent = SDLNet_TCP_Send(
            Socket,
            Data + Sent_Total,
            static_cast<int>(Size - Sent_Total));

        if(Sent <= 0)
        {
            Log(std::string("Network send failed: ") + SDLNet_GetError());
            return false;
        }

        Sent_Total += static_cast<std::size_t>(Sent);
    }

    return true;
}

bool Send_All(TCPsocket Socket, const std::string &Data)
{
    return Send_All(Socket, Data.data(), Data.size());
}

void Close_Client(Client_Connection &Client)
{
    if(Client.Socket != nullptr)
    {
        SDLNet_TCP_Close(Client.Socket);
        Client.Socket = nullptr;
    }
    Client.Buffer.clear();
    Client.Last_Data.clear();
}

bool Connect_Client(const std::string &Requested_Type)
{
    const std::string Type = Upper(Requested_Type);
    Endpoint Target;
    if(!Get_Endpoint(Type, Target))
    {
        Log("Network endpoint is not configured: " + Type);
        return false;
    }

    if(!Ensure_Network())
    {
        return false;
    }

    IPaddress Address;
    if(SDLNet_ResolveHost(&Address, Target.Host.c_str(), static_cast<Uint16>(Target.Port)) < 0)
    {
        Log(std::string("Network could not resolve ") + Target.Host + ": " + SDLNet_GetError());
        return false;
    }

    TCPsocket Socket = SDLNet_TCP_Open(&Address);
    if(Socket == nullptr)
    {
        Log(std::string("Network could not connect to ") + Target.Host + ":" +
            std::to_string(Target.Port) + ": " + SDLNet_GetError());
        return false;
    }

    std::lock_guard<std::mutex> Lock(Client_Mutex);
    Client_Connection &Client = Clients[Type];
    Close_Client(Client);
    Client.Socket = Socket;
    Log("Network connected " + Type + " to " + Target.Host + ":" + std::to_string(Target.Port));
    return true;
}

bool Ensure_Client(const std::string &Type)
{
    const std::string Key = Upper(Type);
    {
        std::lock_guard<std::mutex> Lock(Client_Mutex);
        auto It = Clients.find(Key);
        if(It != Clients.end() && It->second.Socket != nullptr)
        {
            return true;
        }
    }
    return Connect_Client(Key);
}

void Rebuild_Server_Socket_Set()
{
    if(Server_Socket_Set != nullptr)
    {
        SDLNet_FreeSocketSet(Server_Socket_Set);
        Server_Socket_Set = nullptr;
    }

    int Count = 0;
    for(const auto &Item : Server_Listeners)
    {
        if(Item.second.Socket != nullptr) ++Count;
    }
    for(const auto &Item : Server_Connections)
    {
        if(Item.second.Socket != nullptr) ++Count;
    }

    if(Count == 0)
    {
        return;
    }

    Server_Socket_Set = SDLNet_AllocSocketSet(Count);
    if(Server_Socket_Set == nullptr)
    {
        Log(std::string("Network could not allocate the server socket set: ") + SDLNet_GetError());
        return;
    }

    for(auto &Item : Server_Listeners)
    {
        if(Item.second.Socket != nullptr)
        {
            SDLNet_TCP_AddSocket(Server_Socket_Set, Item.second.Socket);
        }
    }
    for(auto &Item : Server_Connections)
    {
        if(Item.second.Socket != nullptr)
        {
            SDLNet_TCP_AddSocket(Server_Socket_Set, Item.second.Socket);
        }
    }
}

void Close_Server_State()
{
    for(auto &Item : Server_Connections)
    {
        if(Item.second.Socket != nullptr)
        {
            SDLNet_TCP_Close(Item.second.Socket);
        }
    }
    Server_Connections.clear();

    for(auto &Item : Server_Listeners)
    {
        if(Item.second.Socket != nullptr)
        {
            SDLNet_TCP_Close(Item.second.Socket);
        }
    }
    Server_Listeners.clear();

    if(Server_Socket_Set != nullptr)
    {
        SDLNet_FreeSocketSet(Server_Socket_Set);
        Server_Socket_Set = nullptr;
    }
}

bool Open_Server_Listeners()
{
    std::map<std::string, Endpoint> Configured;
    {
        std::lock_guard<std::mutex> Lock(Config_Mutex);
        Configured = Endpoints;
    }

    std::set<int> Opened_Ports;
    for(const auto &Item : Configured)
    {
        const std::string &Type = Item.first;
        const int Port = Item.second.Port;
        if(Port < 1 || Port > 65535)
        {
            Log("Network ignored invalid " + Type + " port: " + std::to_string(Port));
            continue;
        }
        if(Opened_Ports.count(Port) != 0)
        {
            Log("Network ignored duplicate service port: " + std::to_string(Port));
            continue;
        }

        IPaddress Address;
        if(SDLNet_ResolveHost(&Address, nullptr, static_cast<Uint16>(Port)) < 0)
        {
            Log(std::string("Network could not resolve listener port ") +
                std::to_string(Port) + ": " + SDLNet_GetError());
            continue;
        }

        TCPsocket Socket = SDLNet_TCP_Open(&Address);
        if(Socket == nullptr)
        {
            Log(std::string("Network could not listen for ") + Type + " on port " +
                std::to_string(Port) + ": " + SDLNet_GetError());
            continue;
        }

        Server_Listeners[Port] = {Socket, Type, Port};
        Opened_Ports.insert(Port);
        Log("Network server listening for " + Type + " on port " + std::to_string(Port));
    }

    Rebuild_Server_Socket_Set();
    return !Server_Listeners.empty();
}

void Broadcast_Chat(const std::string &Message)
{
    for(auto &Item : Server_Connections)
    {
        Server_Connection &Connection = Item.second;
        if(Connection.Type == "CHAT" && Connection.Socket != nullptr)
        {
            Send_All(Connection.Socket, Message);
        }
    }
}

bool Complete_HTTP_Request(const std::string &Buffer)
{
    if(Buffer.rfind("Type ", 0) == 0)
    {
        return Buffer.find('\n') != std::string::npos;
    }
    return Buffer.find("\r\n\r\n") != std::string::npos ||
           Buffer.find("\n\n") != std::string::npos;
}

bool Process_HTTP(Server_Connection &Connection)
{
    if(!Complete_HTTP_Request(Connection.Buffer))
    {
        return true;
    }

    std::size_t End = Connection.Buffer.find('\n');
    std::string First_Line = Trim_Line(Connection.Buffer.substr(0, End));

    if(First_Line.rfind("Type ", 0) == 0)
    {
        const std::string Requested_Type = Upper(First_Line.substr(5));
        Endpoint Target;
        if(Requested_Type != "HTTP" && Get_Endpoint(Requested_Type, Target))
        {
            Send_All(Connection.Socket,
                "Port " + Requested_Type + " " + std::to_string(Target.Port) + "\n");
        }
        else
        {
            Send_All(Connection.Socket, "Error Unknown_Type\n");
        }
        return false;
    }

    const bool Is_GET = First_Line.rfind("GET ", 0) == 0;
    const bool Is_POST = First_Line.rfind("POST ", 0) == 0;
    if(!Is_GET && !Is_POST)
    {
        Send_All(Connection.Socket,
            "HTTP/1.1 400 Bad Request\r\n"
            "Content-Length: 0\r\n"
            "Connection: close\r\n\r\n");
        return false;
    }

    File_IO Page;
    {
        std::lock_guard<std::mutex> Lock(Config_Mutex);
        Page.Path = HTML_Path;
    }
    if(!Page.Path.empty() && Page.Path.back() != '/' && Page.Path.back() != '\\')
    {
        Page.Path += '/';
    }
    Page.File = "index.html";
    std::string Body;
    if(!Page.Open())
    {
        Send_All(Connection.Socket,
            "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return false;
    }
    if(!Page.Read_All(Body))
    {
        Send_All(Connection.Socket,
            "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return false;
    }

    const std::string Response =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Content-Length: " + std::to_string(Body.size()) + "\r\n"
        "Connection: close\r\n\r\n" + Body;
    Send_All(Connection.Socket, Response);
    return false;
}

bool Process_Server_Data(Server_Connection &Connection, const char *Data, int Size)
{
    std::string Message(Data, static_cast<std::size_t>(Size));

    if(Connection.Type == "ECHO")
    {
        return Send_All(Connection.Socket, Message);
    }
    if(Connection.Type == "CHAT")
    {
        Broadcast_Chat(Message);
        return true;
    }
    if(Connection.Type == "HTTP")
    {
        Connection.Buffer.append(Message);
        return Process_HTTP(Connection);
    }
    if(Connection.Type == "APPEAL")
    {
        Connection.Buffer.append(Message);
        Log("Network Appeal server received: " + Trim_Line(Message));
        return true;
    }

    return false;
}

void Accept_Server_Connections(bool &Changed)
{
    for(auto &Item : Server_Listeners)
    {
        Server_Listener &Listener = Item.second;
        if(Listener.Socket == nullptr || !SDLNet_SocketReady(Listener.Socket))
        {
            continue;
        }

        while(true)
        {
            TCPsocket Socket = SDLNet_TCP_Accept(Listener.Socket);
            if(Socket == nullptr)
            {
                break;
            }

            const std::uint64_t ID = Next_Server_Connection++;
            Server_Connections[ID] = {Socket, Listener.Type, ""};
            Changed = true;
            Log("Network server accepted " + Listener.Type +
                " connection " + std::to_string(ID));
        }
    }
}

void Process_Server_Connections(bool &Changed)
{
    std::vector<std::uint64_t> Closed;
    char Data[4096];

    for(auto &Item : Server_Connections)
    {
        Server_Connection &Connection = Item.second;
        if(Connection.Socket == nullptr || !SDLNet_SocketReady(Connection.Socket))
        {
            continue;
        }

        int Received = SDLNet_TCP_Recv(Connection.Socket, Data, sizeof(Data));
        if(Received <= 0 || !Process_Server_Data(Connection, Data, Received))
        {
            Closed.push_back(Item.first);
        }
    }

    for(std::uint64_t ID : Closed)
    {
        auto It = Server_Connections.find(ID);
        if(It != Server_Connections.end())
        {
            if(It->second.Socket != nullptr)
            {
                SDLNet_TCP_Close(It->second.Socket);
            }
            Log("Network server closed connection " + std::to_string(ID));
            Server_Connections.erase(It);
            Changed = true;
        }
    }
}

void Run_Server()
{
    while(Server_Running.load())
    {
        if(Server_Socket_Set == nullptr)
        {
            SDL_Delay(10);
            continue;
        }

        const int Ready = SDLNet_CheckSockets(Server_Socket_Set, 25);
        if(Ready <= 0)
        {
            continue;
        }

        bool Changed = false;
        Accept_Server_Connections(Changed);
        Process_Server_Connections(Changed);
        if(Changed)
        {
            Rebuild_Server_Socket_Set();
        }
    }
}

void Stop_Generic_Server()
{
    Server_Running.store(false);
    if(Server_Thread.joinable())
    {
        Server_Thread.join();
    }
    Close_Server_State();
}

extern "C" void Constructor()
{
    Ensure_Network();
}

extern "C" void Destructor()
{
    Stop_Generic_Server();

    {
        std::lock_guard<std::mutex> Lock(Client_Mutex);
        for(auto &Item : Clients)
        {
            Close_Client(Item.second);
        }
        Clients.clear();
    }

    std::lock_guard<std::mutex> Lock(Network_Mutex);
    if(Network_Ready)
    {
        SDLNet_Quit();
        Network_Ready = false;
    }
}

extern "C" void Debug(bool Enable)
{
    DEBUG.store(Enable);
}

extern "C" void Set_Paths(std::string Path)
{
    std::lock_guard<std::mutex> Lock(Config_Mutex);
    Resources = Path;
}

extern "C" void Set_HTML_Path(std::string Path)
{
    std::lock_guard<std::mutex> Lock(Config_Mutex);
    HTML_Path = Path;
}

extern "C" void Configure(std::string Type, std::string Host, int Port)
{
    Type = Upper(Type);
    if(Type.empty() || Host.empty() || Port < 1 || Port > 65535)
    {
        Log("Network rejected invalid endpoint configuration");
        return;
    }

    std::lock_guard<std::mutex> Lock(Config_Mutex);
    Endpoints[Type] = {Host, Port};
    Log("Network configured " + Type + " as " + Host + ":" + std::to_string(Port));
}

extern "C" void Server()
{
    if(!Ensure_Network())
    {
        return;
    }

    Stop_Generic_Server();
    if(!Open_Server_Listeners())
    {
        Log("Network server did not open any listeners");
        return;
    }

    Server_Running.store(true);
    Server_Thread = std::thread(Run_Server);
}

extern "C" void Stop_Server()
{
    Stop_Generic_Server();
}

extern "C" void Connect(std::string Type)
{
    Connect_Client(Type);
}

extern "C" void Disconnect(std::string Type)
{
    Type = Upper(Type);
    std::lock_guard<std::mutex> Lock(Client_Mutex);
    auto It = Clients.find(Type);
    if(It == Clients.end())
    {
        return;
    }

    Close_Client(It->second);
    Clients.erase(It);
    Log("Network disconnected " + Type);
}

extern "C" void Send(std::string Type, std::string Message)
{
    Type = Upper(Type);
    std::lock_guard<std::mutex> Lock(Client_Mutex);
    auto It = Clients.find(Type);
    if(It == Clients.end() || It->second.Socket == nullptr)
    {
        Log("Network is not connected to " + Type);
        return;
    }

    if(Message.find('\n') == std::string::npos)
    {
        Message += "\n";
    }
    Send_All(It->second.Socket, Message);
}

extern "C" void Receive(std::string Type)
{
    Type = Upper(Type);
    std::lock_guard<std::mutex> Lock(Client_Mutex);
    auto It = Clients.find(Type);
    if(It == Clients.end() || It->second.Socket == nullptr)
    {
        Log("Network is not connected to " + Type);
        return;
    }

    SDLNet_SocketSet Set = SDLNet_AllocSocketSet(1);
    if(Set == nullptr)
    {
        Log(std::string("Network could not allocate receive socket set: ") + SDLNet_GetError());
        return;
    }

    SDLNet_TCP_AddSocket(Set, It->second.Socket);
    int Ready = SDLNet_CheckSockets(Set, 5000);
    if(Ready > 0 && SDLNet_SocketReady(It->second.Socket))
    {
        char Data[4096];
        int Received = SDLNet_TCP_Recv(It->second.Socket, Data, sizeof(Data));
        if(Received > 0)
        {
            It->second.Last_Data.assign(Data, static_cast<std::size_t>(Received));
            It->second.Buffer.append(It->second.Last_Data);
            std::cout << Trim_Line(It->second.Last_Data) << std::endl;
        }
        else
        {
            Close_Client(It->second);
            Clients.erase(It);
        }
    }
    else if(Ready < 0)
    {
        Log(std::string("Network receive failed: ") + SDLNet_GetError());
    }

    SDLNet_FreeSocketSet(Set);
}

extern "C" void Get_IP(std::string Domain)
{
    if(!Ensure_Network())
    {
        return;
    }

    IPaddress Address;
    if(SDLNet_ResolveHost(&Address, Domain.c_str(), 0) < 0)
    {
        Log(std::string("Network could not resolve ") + Domain + ": " + SDLNet_GetError());
        return;
    }

    const Uint32 Host = SDL_SwapBE32(Address.host);
    const std::string IP =
        std::to_string((Host >> 24) & 0xff) + "." +
        std::to_string((Host >> 16) & 0xff) + "." +
        std::to_string((Host >> 8) & 0xff) + "." +
        std::to_string(Host & 0xff);

    std::cout << IP << std::endl;
}

extern "C" void Run(std::string Script)
{
    if(!Ensure_Client("APPEAL"))
    {
        return;
    }
    Send("APPEAL", "Run " + Script);
}

extern "C" void Download(std::string Remote, std::string Local)
{
    if(!Ensure_Client("APPEAL"))
    {
        return;
    }
    Send("APPEAL", "Download " + Remote + " " + Local);
}
