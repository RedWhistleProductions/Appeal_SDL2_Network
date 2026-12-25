#include "LAN_Utilities.h"
#include "Game_Session.h"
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
#include "HTTPS_Server.h"
#include <functional>
#include <memory>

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
std::string TLS_Certificate,TLS_Private_Key,Network_Error;
std::unique_ptr<HTTPS_Server> HTTPS;


std::mutex Network_Mutex;
std::mutex Config_Mutex;
void Network_Failure(const std::string &error){std::lock_guard<std::mutex> lock(Config_Mutex);Network_Error=error;}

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
    HTTPS.reset();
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

std::string HTTPS_Response(const std::string &request);
bool Open_Server_Listeners()
{
    std::map<std::string, Endpoint> Configured;
    {
        std::lock_guard<std::mutex> Lock(Config_Mutex);
        Configured = Endpoints;
    }

    std::set<int> Opened_Ports;
    auto secure=Configured.find("HTTPS");
    if(secure!=Configured.end()){
        std::string certificate,key;
        {std::lock_guard<std::mutex> lock(Config_Mutex);certificate=TLS_Certificate;key=TLS_Private_Key;}
        if(certificate.empty() || key.empty()){Network_Failure("Configure TLS certificate and private key before enabling HTTPS");return false;}
        try {
            HTTPS=std::make_unique<HTTPS_Server>();HTTPS->Credentials(certificate,key);
            HTTPS->Start(secure->second.Host,secure->second.Port,HTTPS_Response,Log);
            Opened_Ports.insert(secure->second.Port);
        }catch(const std::exception &error){Network_Failure(error.what());HTTPS.reset();return false;}
    }
    for(const auto &Item : Configured)
    {
        const std::string &Type = Item.first;
        const int Port = Item.second.Port;
        if(Type=="HTTPS")continue;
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
    return !Server_Listeners.empty() || HTTPS!=nullptr;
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

bool Process_HTTP(Server_Connection &Connection,const std::function<void(const std::string&)> &reply)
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
            reply(
                "Port " + Requested_Type + " " + std::to_string(Target.Port) + "\n");
        }
        else
        {
            reply( "Error Unknown_Type\n");
        }
        return false;
    }

    const bool Is_GET = First_Line.rfind("GET ", 0) == 0;
    const bool Is_POST = First_Line.rfind("POST ", 0) == 0;
    if(!Is_GET && !Is_POST)
    {
        reply(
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
        reply(
            "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return false;
    }
    if(!Page.Read_All(Body))
    {
        reply(
            "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return false;
    }

    const std::string Response =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Content-Length: " + std::to_string(Body.size()) + "\r\n"
        "Connection: close\r\n\r\n" + Body;
    reply( Response);
    return false;
}

std::string HTTPS_Response(const std::string &request)
{
    Server_Connection connection{nullptr,"HTTPS",request};std::string response;
    Process_HTTP(connection,[&](const std::string &value){response=value;});return response;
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
        return Process_HTTP(Connection,[&](const std::string &response){Send_All(Connection.Socket,response);});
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
        if(HTTPS)HTTPS->Poll();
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
    LAN::game.Close();
    LAN::Stop();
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

extern "C" bool Configure_TLS(std::string certificate,std::string private_key)
{
    if(Server_Running.load()){Network_Failure("Stop the server before changing TLS credentials");return false;}
    try {
        HTTPS_Server check;check.Credentials(certificate,private_key);
        std::lock_guard<std::mutex> lock(Config_Mutex);TLS_Certificate=std::move(certificate);TLS_Private_Key=std::move(private_key);Network_Error.clear();return true;
    }catch(const std::exception &error){std::lock_guard<std::mutex> lock(Config_Mutex);TLS_Certificate.clear();TLS_Private_Key.clear();Network_Error=error.what();return false;}
}
extern "C" void Disable(std::string type)
{
    std::lock_guard<std::mutex> lock(Config_Mutex);Endpoints.erase(Upper(type));
}
extern "C" std::string Last_Error(){std::lock_guard<std::mutex> lock(Config_Mutex);return Network_Error;}
extern "C" bool Is_Server_Running(){return Server_Running.load();}

extern "C" void Server()
{
    if(!Ensure_Network())
    {
        return;
    }

    Stop_Generic_Server();
    Network_Failure("");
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

// Responsive utility APIs. Every operation owns its worker and can be cancelled.
extern "C" int Utilities_Version(){return 1;}
extern "C" bool Share_Start(std::string folder,int port,std::string code){return Ensure_Network()&&LAN::share.Start(folder,port,code);}
extern "C" void Share_Stop(){LAN::share.Stop();}
extern "C" std::string Share_Value(std::string field){if(field=="Folder")return LAN::share.job.busy.load()?LAN::share.root.generic_u8string():std::string();return LAN::share.job.Value(field);}
extern "C" bool Remote_List(std::string host,int port,std::string code,std::string path){return Ensure_Network()&&LAN::remote.List(host,port,code,path);}
extern "C" bool Remote_Download(std::string host,int port,std::string code,std::string path,std::string destination){return Ensure_Network()&&LAN::remote.Download(host,port,code,path,destination);}
extern "C" void Remote_Cancel(){LAN::remote.job.Stop();LAN::remote.job.Set("CANCELLED","Operation cancelled");}
extern "C" std::string Remote_Value(std::string field){return LAN::remote.job.Value(field);}
extern "C" std::string Remote_Items(){return LAN::remote.Items();}
extern "C" std::string Remote_Entry(int index,std::string field){return LAN::remote.EntryValue(index,field);}
extern "C" std::string Remote_Directory(){return LAN::remote.Directory(false);}
extern "C" std::string Remote_Parent(){return LAN::remote.Directory(true);}
extern "C" void Chat_Close(){LAN::chat.Close();LAN::room.Stop();}
extern "C" bool Chat_Host(int port,std::string user){
 Chat_Close();if(!Ensure_Network())return false;
 if(!LAN::room.Start(port)){LAN::chat.job.Set("ERROR",LAN::room.job.Value("Status"));return false;}
 if(!LAN::chat.Join("127.0.0.1",port,user)){LAN::room.Stop();return false;}return true;
}
extern "C" bool Chat_Join(std::string host,int port,std::string user){Chat_Close();return Ensure_Network()&&LAN::chat.Join(host,port,user);}
extern "C" bool Chat_Send(std::string text){return LAN::chat.Send(text);}
extern "C" std::string Chat_Value(std::string field){return LAN::chat.job.Value(field);}
extern "C" std::string Chat_Log(){return LAN::chat.Log();}

// Game transport is independent of legacy HTTP/echo/chat/file sharing.
extern "C" int Game_Version(){return 1;}
extern "C" bool Game_Host(int port,std::string code){return Ensure_Network()&&LAN::game.Host(port,code);}
extern "C" bool Game_Join(std::string host,int port,std::string code){return Ensure_Network()&&LAN::game.Join(host,port,code);}
extern "C" bool Game_Poll(){return LAN::game.Poll();}
extern "C" bool Game_Wait(int ms){return LAN::game.Wait(ms);}
// Discover local interface addresses without making any external requests.
// A UDP connect only selects the local default-route interface; no data is sent.
// The list also includes other usable IPv4s, since a machine may have multiple LANs.
static std::vector<std::string> Game_Local_IPv4(){
    std::vector<std::string> addresses;
    auto format=[](in_addr addr){
        uint32_t h=ntohl(addr.s_addr);
        unsigned first=h>>24, second=(h>>16)&255;
        if(first==0||first==127||first>=224||(first==169&&second==254))return std::string{};
        char text[INET_ADDRSTRLEN]{};
        return inet_ntop(AF_INET,&addr,text,sizeof(text)) ? std::string(text) : std::string{};
    };
    auto add=[&](std::string ip){
        if(!ip.empty()&&std::find(addresses.begin(),addresses.end(),ip)==addresses.end())addresses.push_back(std::move(ip));
    };
    if(!Ensure_Network())return {"127.0.0.1"};
    // RFC 5737 documentation address: no packets are sent by this route lookup.
    LAN::Socket probe=::socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    if(probe!=LAN::Invalid){
        sockaddr_in destination{};destination.sin_family=AF_INET;destination.sin_port=htons(9);
        inet_pton(AF_INET,"192.0.2.1",&destination.sin_addr);
        if(connect(probe,reinterpret_cast<sockaddr*>(&destination),sizeof(destination))==0){
            sockaddr_in local{};
#ifdef _WIN32
            int size=sizeof(local);
#else
            socklen_t size=sizeof(local);
#endif
            if(getsockname(probe,reinterpret_cast<sockaddr*>(&local),&size)==0)add(format(local.sin_addr));
        }
        LAN::Close(probe);
    }
    IPaddress interfaces[128]{};
    int count=SDLNet_GetLocalAddresses(interfaces,128);
    for(int i=0;i<std::min(count,128);++i){
        in_addr address{};address.s_addr=interfaces[i].host;add(format(address));
    }
    if(addresses.empty())addresses.push_back("127.0.0.1");
    return addresses;
}
extern "C" std::string Game_Value(std::string field){
    if(field=="Local_IP"||field=="Local_IPs"||field=="Server_Endpoint"||field=="Server_Endpoints"){
        const auto ips=Game_Local_IPv4();
        const bool endpoint=field=="Server_Endpoint"||field=="Server_Endpoints";
        const std::string port=endpoint?LAN::game.Value("Server_Port"):"";
        if(endpoint&&port.empty())return "";
        if(field=="Local_IP"||field=="Server_Endpoint")return ips.front()+(endpoint?":"+port:"");
        std::string result;
        for(const auto &ip:ips){if(!result.empty())result+=", ";result+=ip+(endpoint?":"+port:"");}
        return result;
    }
    return LAN::game.Value(field);
}
extern "C" bool Game_Send_Input(std::string payload){return LAN::game.Input(payload);}
extern "C" bool Game_Send_Update(int id,std::string payload){return LAN::game.Update(id,payload);}
extern "C" int Game_Broadcast(std::string payload){return LAN::game.Broadcast(payload);}
extern "C" bool Game_Kick(int id){return LAN::game.Kick(id);}
extern "C" void Game_Close(){LAN::game.Close();}
extern "C" bool Game_Publish_Script(std::string name,std::string path){return LAN::game.Publish(name,path);}
extern "C" bool Game_Request_Script(std::string name){return LAN::game.Request(name);}
extern "C" bool Game_Save_Script(std::string path){return LAN::game.Save(path);}
