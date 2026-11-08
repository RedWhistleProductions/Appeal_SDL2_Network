#pragma once
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
// Portable, nonblocking TLS listener. The existing Network thread owns all access.
class HTTPS_Server {
    using Clock=std::chrono::steady_clock;
    struct Connection {
        mbedtls_net_context Socket;mbedtls_ssl_context SSL;
        bool Handshake=false,Closing=false;std::string Request,Response;size_t Sent=0;
        Clock::time_point Activity=Clock::now(),Created=Clock::now();
        Connection(){mbedtls_net_init(&Socket);mbedtls_ssl_init(&SSL);}
        ~Connection(){mbedtls_ssl_free(&SSL);mbedtls_net_free(&Socket);}
        Connection(const Connection&)=delete;Connection&operator=(const Connection&)=delete;
    };
    mbedtls_net_context Listener;
    mbedtls_entropy_context Entropy;mbedtls_ctr_drbg_context Random;
    mbedtls_ssl_config Config;mbedtls_x509_crt Certificate;mbedtls_pk_context Key;
    std::vector<std::unique_ptr<Connection>> Connections;
    std::function<std::string(const std::string&)> Respond;
    std::function<void(const std::string&)> Log;
    bool Ready=false;
    static void Check(int result,const char *operation){if(result!=0)throw std::runtime_error(std::string(operation)+" (TLS error "+std::to_string(result)+")");}
    static std::string Read_PEM(const std::string &name){
        std::ifstream file(std::filesystem::u8path(name),std::ios::binary);
        if(!file)throw std::runtime_error("Could not open TLS certificate/private key file");
        std::string data;char block[4096];
        while(file.read(block,sizeof(block)) || file.gcount()){
            data.append(block,size_t(file.gcount()));
            if(data.size()>256*1024)throw std::runtime_error("TLS credential file exceeds 256 KiB");
        }
        if(file.bad())throw std::runtime_error("Could not read TLS credential file");
        data.push_back('\0');return data;
    }
    static bool Waiting(int result){return result==MBEDTLS_ERR_SSL_WANT_READ || result==MBEDTLS_ERR_SSL_WANT_WRITE || result==MBEDTLS_ERR_SSL_CRYPTO_IN_PROGRESS;}
    bool Poll_Connection(Connection &client){
        if(Clock::now()-client.Activity>std::chrono::seconds(10) || Clock::now()-client.Created>std::chrono::seconds(30))return false;
        if(!client.Handshake){
            const int result=mbedtls_ssl_handshake(&client.SSL);
            if(result!=0){if(Waiting(result))return true;if(Log)Log("HTTPS rejected a TLS handshake");return false;}
            client.Handshake=true;client.Activity=Clock::now();
        }
        if(client.Response.empty()){
            unsigned char buffer[4096];const int got=mbedtls_ssl_read(&client.SSL,buffer,sizeof(buffer));
            if(got<=0)return Waiting(got);
            client.Request.append(reinterpret_cast<char*>(buffer),size_t(got));client.Activity=Clock::now();
            if(client.Request.size()>65536){client.Response="HTTP/1.1 431 Request Header Fields Too Large\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";}
            else if(client.Request.find("\r\n\r\n")!=std::string::npos || client.Request.find("\n\n")!=std::string::npos){
                client.Response=Respond(client.Request);
                if(client.Response.empty() || client.Response.size()>32*1024*1024)client.Response="HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            }else return true;
        }
        if(client.Sent<client.Response.size()){
            const size_t count=std::min<size_t>(16384,client.Response.size()-client.Sent);
            const int sent=mbedtls_ssl_write(&client.SSL,reinterpret_cast<const unsigned char*>(client.Response.data()+client.Sent),count);
            if(sent<=0)return Waiting(sent);
            client.Sent+=size_t(sent);client.Activity=Clock::now();
            if(client.Sent<client.Response.size())return true;
        }
        const int closed=mbedtls_ssl_close_notify(&client.SSL);return Waiting(closed);
    }
public:
    HTTPS_Server(){mbedtls_net_init(&Listener);mbedtls_entropy_init(&Entropy);mbedtls_ctr_drbg_init(&Random);mbedtls_ssl_config_init(&Config);mbedtls_x509_crt_init(&Certificate);mbedtls_pk_init(&Key);}
    ~HTTPS_Server(){Connections.clear();mbedtls_net_free(&Listener);mbedtls_ssl_config_free(&Config);mbedtls_x509_crt_free(&Certificate);mbedtls_pk_free(&Key);mbedtls_ctr_drbg_free(&Random);mbedtls_entropy_free(&Entropy);}
    HTTPS_Server(const HTTPS_Server&)=delete;HTTPS_Server&operator=(const HTTPS_Server&)=delete;
    void Credentials(const std::string &certificate,const std::string &key){
        const unsigned char purpose[]="Appeal HTTPS server";
        Check(mbedtls_ctr_drbg_seed(&Random,mbedtls_entropy_func,&Entropy,purpose,sizeof(purpose)-1),"TLS random generator initialization failed");
        auto cert=Read_PEM(certificate);auto private_key=Read_PEM(key);
        struct Wipe {std::string &Value;~Wipe(){mbedtls_platform_zeroize(Value.data(),Value.size());}} wipe{private_key};
        Check(mbedtls_x509_crt_parse(&Certificate,reinterpret_cast<const unsigned char*>(cert.data()),cert.size()),"TLS certificate parsing failed");
        Check(mbedtls_pk_parse_key(&Key,reinterpret_cast<const unsigned char*>(private_key.data()),private_key.size(),nullptr,0,mbedtls_ctr_drbg_random,&Random),"TLS private key parsing failed");
        Check(mbedtls_pk_check_pair(&Certificate.pk,&Key,mbedtls_ctr_drbg_random,&Random),"TLS certificate and private key do not match");
        Check(mbedtls_ssl_config_defaults(&Config,MBEDTLS_SSL_IS_SERVER,MBEDTLS_SSL_TRANSPORT_STREAM,MBEDTLS_SSL_PRESET_DEFAULT),"TLS server configuration failed");
        mbedtls_ssl_conf_min_version(&Config,MBEDTLS_SSL_MAJOR_VERSION_3,MBEDTLS_SSL_MINOR_VERSION_3);
        mbedtls_ssl_conf_rng(&Config,mbedtls_ctr_drbg_random,&Random);
        Check(mbedtls_ssl_conf_own_cert(&Config,&Certificate,&Key),"TLS certificate setup failed");
        Ready=true;
    }
    void Start(const std::string &host,int port,std::function<std::string(const std::string&)> respond,std::function<void(const std::string&)> log){
        if(!Ready)throw std::runtime_error("Configure TLS certificate and private key before starting HTTPS");
        Respond=std::move(respond);Log=std::move(log);
        Check(mbedtls_net_bind(&Listener,host=="*"?nullptr:host.c_str(),std::to_string(port).c_str(),MBEDTLS_NET_PROTO_TCP),"HTTPS listener bind failed");
        Check(mbedtls_net_set_nonblock(&Listener),"Could not make HTTPS listener nonblocking");
    }
    void Poll(){
        for(int attempts=0;attempts<8 && Connections.size()<32;++attempts){
            auto client=std::make_unique<Connection>();
            const int accepted=mbedtls_net_accept(&Listener,&client->Socket,nullptr,0,nullptr);
            if(accepted!=0)break;
            if(mbedtls_net_set_nonblock(&client->Socket)!=0 || mbedtls_ssl_setup(&client->SSL,&Config)!=0)continue;
            mbedtls_ssl_set_bio(&client->SSL,&client->Socket,mbedtls_net_send,mbedtls_net_recv,nullptr);
            Connections.push_back(std::move(client));
        }
        Connections.erase(std::remove_if(Connections.begin(),Connections.end(),[&](auto &client){
            try{return !Poll_Connection(*client);}catch(...){if(Log)Log("HTTPS request processing failed");return true;}
        }),Connections.end());
    }
};
