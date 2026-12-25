#include "Game_Session.h"
#include <dlfcn.h>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <chrono>
template<class T> T sym(void* h,const char* name){auto p=dlsym(h,name);if(!p)throw std::runtime_error(dlerror());return reinterpret_cast<T>(p);}
static void need(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
int main(int argc,char** argv)try{
    need(argc>=3,"usage: smoke <plugin absolute path> <writable unique directory>");
    void* h=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);need(h!=nullptr,dlerror());
    auto construct=sym<void(*)()>(h,"Constructor");auto destruct=sym<void(*)()>(h,"Destructor");construct();
    need(sym<int(*)()>(h,"Game_Version")()==1,"native protocol version");
    auto host=sym<bool(*)(int,std::string)>(h,"Game_Host");
    auto poll=sym<bool(*)()>(h,"Game_Poll");auto value=sym<std::string(*)(std::string)>(h,"Game_Value");
    auto update=sym<bool(*)(int,std::string)>(h,"Game_Send_Update");
    auto broadcast=sym<int(*)(std::string)>(h,"Game_Broadcast");
    auto publish=sym<bool(*)(std::string,std::string)>(h,"Game_Publish_Script");
    auto close=sym<void(*)()>(h,"Game_Close");
    int port=39781;for(;port<39820&&!host(port,"android-smoke-join");port++){}
    need(port<39820,"temporary test host");
    LAN::GameSession c;need(c.Join("127.0.0.1",port,"android-smoke-join"),"loopback join");
    int id=0;
    auto step=[&](){if(poll()&&value("Kind")=="Join")id=std::stoi(value("Client"));c.Poll();std::this_thread::sleep_for(std::chrono::milliseconds(3));};
    for(int k=0;k<500&&(id==0||c.Value("State")!="Connected");k++)step();
    need(id>0&&c.Value("Local_ID")==std::to_string(id),"server-assigned player ID");
    need(c.Input("test-input"),"queue input");
    bool got=false;
    for(int k=0;k<500&&!got;k++){c.Poll();if(poll()&&value("Kind")=="Input"){need(value("Client")==std::to_string(id)&&value("Payload")=="test-input","input identification");got=true;}std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    need(got,"input round-trip");need(update(id,"test-update"),"server private update");
    got=false;for(int k=0;k<500&&!got;k++){poll();if(c.Poll()&&c.Value("Kind")=="Update"){need(c.Value("Payload")=="test-update","private payload");got=true;}std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    need(got,"private update round-trip");need(broadcast("all")==1,"one broadcast recipient");
    got=false;for(int k=0;k<500&&!got;k++){poll();if(c.Poll()&&c.Value("Kind")=="Update"){need(c.Value("Payload")=="all","broadcast payload");got=true;}std::this_thread::sleep_for(std::chrono::milliseconds(3));}need(got,"broadcast round-trip");
    std::string base=argv[2],f=base+"/smoke_source.Appeal",saved=base+"/smoke_saved.Appeal";
    {std::ofstream s(f);s<<"# generated test script, never executed\n";}
    need(publish("smoke",f),"publish locally generated script");need(c.Request("smoke"),"explicit script request");
    got=false;for(int k=0;k<500&&!got;k++){poll();if(c.Poll()&&c.Value("Kind")=="Script"){need(c.Value("Name")=="smoke","received published script name");need(c.Save(saved),"explicit script save");got=true;}std::this_thread::sleep_for(std::chrono::milliseconds(3));}
    need(got,"script request/save");need(!c.Save(saved),"never overwrite existing downloaded file");
    c.Close();close();destruct();dlclose(h);
    std::puts("APPEAL_ANDROID_NETWORK_NATIVE_SMOKE_PASS");return 0;
}catch(const std::exception& e){std::fprintf(stderr,"NETWORK_SMOKE_FAIL: %s\n",e.what());return 1;}
