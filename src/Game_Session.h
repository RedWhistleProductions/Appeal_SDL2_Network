#pragma once
// Appeal multiplayer transport. All callbacks are polled on the interpreter thread;
// no incoming packet can run a command or select a local file.
#include "LAN_Utilities.h"
#include <limits>
#include <cctype>
#include <utility>
#include <map>

namespace LAN {
class GameSession {
    static constexpr size_t FrameMax=65536, QueueMax=262144, EventMax=512, PeerMax=32;
    struct Peer {
        Socket socket=Invalid;
        int id=0; // Assigned by the server, never supplied by an input packet.
        std::string input, output;
        Clock::time_point since=Clock::now();
    };
    struct Event { std::string kind, payload, name; int id=0; };
    Socket listener=Invalid;
    std::vector<Peer> peers;
    Peer remote;
    std::deque<Event> events;
    Event current;
    int nextId=1, localId=0, listenPort=0;
    std::string role="None", state="Stopped", error, code, pending;
    std::map<std::string,std::string> published;
    std::atomic<bool> cancel{false};

    bool Fail(std::string reason) { error=std::move(reason); return false; }
    static bool Key(const std::string &s) {
        return !s.empty() && s.size()<=64 && std::all_of(s.begin(),s.end(),[](unsigned char c){
            return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.';
        });
    }
    static bool Text(const std::string &s) { return s.find('\0')==std::string::npos; }
    static bool Code(const std::string &s) { return s.size()>=4&&s.size()<=128&&Text(s); }
    bool Push(std::string kind,int id,std::string payload={},std::string name={}) {
        if(events.size()>=EventMax)return false;
        events.push_back({std::move(kind),std::move(payload),std::move(name),id});return true;
    }
    bool Queue(Peer &p,char type,const std::string &data) {
        if(p.socket==Invalid || data.size()+1>FrameMax || p.output.size()+data.size()+5>QueueMax)
            return Fail("Peer unavailable, payload too large, or send queue full");
        uint32_t n=uint32_t(data.size()+1);
        p.output.push_back(char(n>>24));p.output.push_back(char(n>>16));
        p.output.push_back(char(n>>8));p.output.push_back(char(n));
        p.output.push_back(type);p.output+=data;return true;
    }
    static void ClosePeer(Peer &p) { LAN::Close(p.socket);p.socket=Invalid;p.input.clear();p.output.clear(); }
    bool Write(Peer &p) {
        if(p.output.empty())return true;
        int length=int(std::min<size_t>(p.output.size(),32768));
#ifdef _WIN32
        int n=send(p.socket,p.output.data(),length,0);
#else
        int n=int(send(p.socket,p.output.data(),size_t(length),MSG_NOSIGNAL));
#endif
        if(n>0){p.output.erase(0,size_t(n));return true;}
        return n<0&&Again();
    }
    bool Read(Peer &p) {
        char data[8192];
        // Backpressure: no unbounded buffering when the script stops consuming events.
        if(p.input.size()>=FrameMax+4)return true;
        int capacity=int(std::min<size_t>(sizeof(data),FrameMax+4-p.input.size()));
        int n=int(recv(p.socket,data,capacity,0));
        if(n>0){p.input.append(data,size_t(n));return true;}
        return n<0&&Again();
    }
    bool HostFrame(Peer &p,char type,const std::string &data) {
        if(p.id==0) {
            if(type!='H'||data.rfind("APR-GAME-1:",0)!=0||!Equal(data.substr(11),code))return false;
            if(nextId==std::numeric_limits<int>::max())return false;
            p.id=nextId++;
            if(!Queue(p,'W',std::to_string(p.id)))return false;
            return Push("Join",p.id);
        }
        if(type=='I'&&Text(data))return Push("Input",p.id,data);
        if(type=='Q'&&Key(data)) {
            auto it=published.find(data);
            if(it==published.end())return Queue(p,'N',data);
            return Queue(p,'S',data+std::string(1,'\0')+it->second);
        }
        return false; // Clients cannot forge an update, script, or another client's ID.
    }
    bool ClientFrame(char type,const std::string &data) {
        if(state=="Connecting") {
            if(type!='W'||data.empty()||data.size()>10||!std::all_of(data.begin(),data.end(),[](unsigned char c){return c>='0'&&c<='9';}))return false;
            try { localId=std::stoi(data); } catch(...) {return false;}
            if(localId<=0)return false;
            state="Connected";return Push("Connected",localId);
        }
        if(type=='U'&&Text(data))return Push("Update",localId,data);
        if(type=='N'&&!pending.empty()&&data==pending){
            pending.clear();return Push("ScriptMissing",localId,{},data);
        }
        if(type=='S'&&!pending.empty()){
            auto sep=data.find('\0');if(sep==std::string::npos||data.substr(0,sep)!=pending||!Text(data.substr(sep+1)))return false;
            auto name=std::move(pending);pending.clear();
            return Push("Script",localId,data.substr(sep+1),name);
        }
        return false;
    }
    bool Parse(Peer &p,bool host) {
        // Reserve space for disconnects from every peer. Bound work per poll.
        for(int i=0;i<8&&events.size()<EventMax-PeerMax-2;++i){
            if(p.input.size()<4)return true;
            auto b=reinterpret_cast<const unsigned char*>(p.input.data());
            uint32_t n=(uint32_t(b[0])<<24)|(uint32_t(b[1])<<16)|(uint32_t(b[2])<<8)|b[3];
            if(n<1||n>FrameMax)return false;
            if(p.input.size()<size_t(n)+4)return true;
            char type=p.input[4];std::string body=p.input.substr(5,n-1);
            p.input.erase(0,n+4);
            if(!(host?HostFrame(p,type,body):ClientFrame(type,body)))return false;
        }
        return true;
    }
    void HostPump() {
        for(int i=0;i<8;++i) {
            Socket s=accept(listener,nullptr,nullptr);
            if(s==Invalid)break;
            if(peers.size()>=PeerMax){LAN::Close(s);continue;}
            try { Nonblock(s);peers.push_back({s,0,"","",Clock::now()}); }
            catch(...) { LAN::Close(s); }
        }
        for(auto &p:peers) {
            if(p.socket==Invalid)continue;
            bool ok=true;
            if(!p.id&&Clock::now()-p.since>std::chrono::seconds(5))ok=false;
            if(ok&&events.size()<EventMax-PeerMax-2)ok=Parse(p,true)&&Read(p)&&Parse(p,true);
            if(ok)ok=Write(p);
            if(!ok){if(p.id)Push("Leave",p.id);ClosePeer(p);}
        }
        peers.erase(std::remove_if(peers.begin(),peers.end(),[](const Peer &p){return p.socket==Invalid;}),peers.end());
    }
    void ClientPump() {
        bool ok=true;
        if(state=="Connecting"&&Clock::now()-remote.since>std::chrono::seconds(5))ok=false;
        if(ok&&events.size()<EventMax-PeerMax-2)ok=Parse(remote,false)&&Read(remote)&&Parse(remote,false);
        if(ok)ok=Write(remote);
        if(!ok){
            ClosePeer(remote);pending.clear();state="Disconnected";
            error="Server closed connection, join code rejected, or invalid protocol";
            Push("Disconnected",localId,error);
        }
    }
public:
    ~GameSession(){Close();}
    void Close(){
        cancel=true;LAN::Close(listener);listener=Invalid;
        for(auto &p:peers)ClosePeer(p);
        peers.clear();ClosePeer(remote);events.clear();current={};published.clear();pending.clear();code.clear();
        role="None";state="Stopped";error.clear();localId=0;nextId=1;listenPort=0;cancel=false;
    }
    bool Host(int port,const std::string &secret){
        Close();if(!Code(secret))return Fail("Join code must be 4 to 128 bytes");
        try {listener=Listen(port);listenPort=port;code=secret;role="Server";state="Listening";return true;}
        catch(const std::exception &e){return Fail(e.what());}
    }
    bool Join(const std::string &ip,int port,const std::string &secret){
        Close();if(!Code(secret))return Fail("Join code must be 4 to 128 bytes");
        try {remote.socket=Dial(ip,port,cancel);remote.since=Clock::now();role="Client";state="Connecting";
            if(!Queue(remote,'H',"APR-GAME-1:"+secret)||!Write(remote)){Close();return Fail("Could not send game handshake");}
            return true;
        } catch(const std::exception &e){Close();return Fail(e.what());}
    }
    bool Poll(){
        current={};
        if(role=="Server"&&listener!=Invalid)HostPump();
        if(role=="Client"&&remote.socket!=Invalid)ClientPump();
        if(events.empty())return false;
        current=std::move(events.front());events.pop_front();return true;
    }
    bool Wait(int milliseconds){
        if(milliseconds<0||milliseconds>1000)return Fail("Wait must be 0 to 1000 milliseconds");
        auto end=Clock::now()+std::chrono::milliseconds(milliseconds);
        do {
            if(Poll())return true;
            if(Clock::now()>=end)return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }while(true);
    }
    bool Input(const std::string &payload){
        if(role!="Client"||state!="Connected"||!Text(payload))return Fail("Input requires a connected client and text payload");
        return Queue(remote,'I',payload);
    }
    bool Update(int id,const std::string &payload) {
        if(role!="Server"||id<1||!Text(payload))return Fail("Update requires server role and a valid client ID");
        for(auto &p:peers)if(p.id==id)return Queue(p,'U',payload);
        return Fail("Client is not connected");
    }
    int Broadcast(const std::string &payload){
        if(role!="Server"||!Text(payload)||payload.size()+1>FrameMax){Fail("Broadcast requires server role and valid text");return 0;}
        int count=0;for(auto &p:peers)if(p.id&&Queue(p,'U',payload))++count;return count;
    }
    bool Kick(int id){
        if(role!="Server"||id<1)return Fail("Kick requires server role and valid client ID");
        for(auto &p:peers)if(p.id==id&&p.socket!=Invalid){Push("Leave",id);ClosePeer(p);p.id=0;return true;}
        return Fail("Client is not connected");
    }
    bool Publish(const std::string &name,const std::string &path){
        if(role!="Server"||!Key(name))return Fail("Publish requires server role and a plain script name");
        if(published.size()>=16&&!published.count(name))return Fail("Too many published scripts");
        try {
            auto file=fs::u8path(path);
            auto ext=file.extension().u8string();
            std::transform(ext.begin(),ext.end(),ext.begin(),[](unsigned char c){return char(std::tolower(c));});
            if(ext!=".appeal"||!fs::is_regular_file(file))return Fail("Choose an existing .Appeal script");
            std::ifstream in(file,std::ios::binary);
            if(!in)return Fail("Cannot read the published script");
            std::string source(FrameMax,'\0');in.read(&source[0],std::streamsize(source.size()));source.resize(size_t(in.gcount()));
            if(in.bad()||source.size()+name.size()+2>FrameMax||!Text(source))return Fail("Script exceeds the frame limit or contains binary data");
            published[name]=std::move(source);return true;
        }catch(const std::exception &e){return Fail(e.what());}
    }
    bool Request(const std::string &name){
        if(role!="Client"||state!="Connected"||!Key(name)||!pending.empty())return Fail("Connect first; request one published script by name at a time");
        if(!Queue(remote,'Q',name))return false;
        pending=name;return true;
    }
    bool Save(const std::string &path){
        if(role!="Client"||current.kind!="Script")return Fail("Save requires the currently received Script event");
        try{
            auto target=fs::absolute(fs::u8path(path));
            auto ext=target.extension().u8string();
            std::transform(ext.begin(),ext.end(),ext.begin(),[](unsigned char c){return char(std::tolower(c));});
            if(ext!=".appeal")return Fail("Choose a new local .Appeal file");
            Output file(target);file.Write(current.payload.data(),current.payload.size());file.Commit();return true;
        }catch(const std::exception &e){return Fail(e.what());}
    }
    std::string Value(const std::string &field)const{
        if(field=="Role")return role;
        if(field=="State")return state;
        if(field=="Error")return error;
        if(field=="Local_ID")return std::to_string(localId);
        if(field=="Server_Port")return listenPort ? std::to_string(listenPort) : "";
        if(field=="Clients")return std::to_string(std::count_if(peers.begin(),peers.end(),[](const Peer &p){return p.id&&p.socket!=Invalid;}));
        if(field=="Kind")return current.kind;
        if(field=="Client")return std::to_string(current.id);
        if(field=="Payload")return current.payload;
        if(field=="Name")return current.name;
        return "";
    }
};
static GameSession game;
} // namespace LAN
