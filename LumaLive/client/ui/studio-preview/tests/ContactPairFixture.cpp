// Test-only loopback servers for two standalone clients. The parent owns the pipes.
#include "TcpSignalingServer.hpp"
#include "IAccountService.hpp"
#include "IAuthService.hpp"
#include "IAuthStore.hpp"
#include "IEmailProvider.hpp"
#include "ISmsProvider.hpp"
#include <windows.h>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {
using namespace luma::server::auth;
using luma::client::account::IAccountService;

bool Configure() {
    return _putenv_s("LUMALIVE_AUTH_ENV","test")==0 &&
           _putenv_s("LUMALIVE_AUTH_BIND_ADDRESS","127.0.0.1")==0 &&
           _putenv_s("LUMALIVE_AUTH_DATABASE_URL","")==0 &&
           _putenv_s("LUMALIVE_AUTH_TLS_CA_FILE","")==0 &&
           _putenv_s("LUMALIVE_AUTH_TLS_CERT_FILE","")==0 &&
           _putenv_s("LUMALIVE_AUTH_TLS_KEY_FILE","")==0;
}

bool ReadPassword(std::string& password) {
    if(GetFileType(GetStdHandle(STD_INPUT_HANDLE))!=FILE_TYPE_PIPE)return false;
    password.reserve(64);
    for(char ch;std::cin.get(ch);){
        if(ch=='\n')return password.size()>=32;
        if(password.size()==64 || !((ch>='A'&&ch<='Z') || (ch>='a'&&ch<='z') ||
                                     (ch>='0'&&ch<='9')))return false;
        password.push_back(ch);
    }
    return false;
}

bool StartAuth(IAuthService& auth) {
    // StartOnPort rejects zero. Ask Winsock for an unused loopback port, then
    // retry if another listener takes it before the account service starts.
    for(int attempt=0;attempt<16;++attempt){
        const SOCKET probe=::socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        if(probe==INVALID_SOCKET)return false;
        sockaddr_in address{};
        address.sin_family=AF_INET;
        address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        int length=sizeof(address);
        const bool assigned=::bind(probe,reinterpret_cast<sockaddr*>(&address),sizeof(address))==0 &&
            ::getsockname(probe,reinterpret_cast<sockaddr*>(&address),&length)==0;
        ::closesocket(probe);
        if(assigned && address.sin_port && auth.StartOnPort(ntohs(address.sin_port)).IsOk())return true;
    }
    return false;
}

bool CreatePair(std::uint16_t port,const std::string& password) {
    auto login=[&](IAccountService& account,const std::string& name,const std::string& display){
        return account.Connect("127.0.0.1",port).success &&
               account.Register(name,name+"@example.invalid",display,password).success &&
               account.Login(name,password).success;
    };
    auto alice=luma::client::account::CreateAccountService();
    auto bob=luma::client::account::CreateAccountService();
    if(!login(*alice,"pair.alice","Alice") || !login(*bob,"pair.bob","Bob"))return false;
    const auto aliceId=alice->Session().user.user_id,bobId=bob->Session().user.user_id;
    if(!alice->SendFriendRequest(bobId).result.success)return false;
    const auto inbox=bob->ListPendingFriendRequests();
    if(!inbox.result.success || inbox.requests.size()!=1 || inbox.requests.front().sender.user_id!=aliceId)
        return false;
    const auto key=inbox.requests.front().request_id;
    if(!bob->DecideFriendRequest(aliceId,key,true).success)return false;
    auto hasPeer=[key](IAccountService& account,const std::string& peer,const std::string& display){
        const auto page=account.ListCallContacts();
        return page.result.success && page.contacts.size()==1 && page.contacts.front().user_id==peer &&
               page.contacts.front().display_name==display && page.relationship_ids.size()==1 &&
               page.relationship_ids.front()==key;
    };
    const bool paired=hasPeer(*alice,bobId,"Bob") && hasPeer(*bob,aliceId,"Alice");
    const bool aliceOut=alice->Logout().success;
    const bool bobOut=bob->Logout().success;
    const bool aliceStopped=alice->Stop().success;
    const bool bobStopped=bob->Stop().success;
    return paired && aliceOut && bobOut && aliceStopped && bobStopped;
}

int Run() {
    std::string password;
    if(!ReadPassword(password) || !Configure())return 1;
    auto auth=CreateAuthService(CreateInMemoryAuthStore(),CreateDevelopmentEmailProvider(),
                                CreateDevelopmentSmsProvider());
    luma::server::signaling::TcpSignalingServer signaling;
    const auto signalPort=signaling.StartLoopback();
    if(!signalPort || !StartAuth(*auth) || !CreatePair(auth->Port(),password))return 1;
    SecureZeroMemory(password.data(),password.size());
    std::cout<<"READY "<<auth->Port()<<' '<<signalPort<<std::endl;
    if(!std::cout)return 1;
    for(std::string command;std::getline(std::cin,command);){
        if(command=="STOP")break;
    }
    signaling.Stop();
    return auth->Stop().IsOk() && !std::cin.bad() ? 0 : 1;
}
}

int main() {
    try { return Run(); }
    catch(...) { return 1; }
}
