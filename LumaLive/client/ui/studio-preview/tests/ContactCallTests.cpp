#include "PreviewCall.hpp"
#include "TcpSignalingServer.hpp"
#include "IAccountService.hpp"
#include "IAuthService.hpp"
#include "IAuthStore.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>
#include <windows.h>
#include <objbase.h>

using namespace luma::client::ui::preview;
using namespace std::chrono_literals;
namespace {
void Check(bool ok,const char* message) {
    if(!ok)throw std::runtime_error(message);
}
template<class Start> unsigned short LocalPort(Start start) {
    std::uniform_int_distribution<int> port(20000,49000);
    std::mt19937 rng(std::random_device{}());
    for(int i=0;i<16;++i){
        auto value=static_cast<unsigned short>(port(rng));
        if(start(value))return value;
    }
    throw std::runtime_error("local test server did not start");
}
void Run() {
    using namespace luma::server::auth;
    auto auth=CreateAuthService(CreateInMemoryAuthStore());
    const auto authPort=LocalPort([&](auto port){return auth->StartOnPort(port).IsOk();});
    auto login=[&](std::string name){
        auto client=luma::client::account::CreateAccountService();
        Check(client->Connect("127.0.0.1",authPort).success,"connect");
        Check(client->Register(name,name+"@example.invalid","Same Name","local fixture password").success,"register");
        Check(client->Login(name,"local fixture password").success,"login");
        return client;
    };
    auto first=login("contact.first"),second=login("contact.second");
    const auto aid=first->Session().user.user_id,bid=second->Session().user.user_id;
    Check(first->SendFriendRequest(bid).result.success,"send");
    const auto inbox=second->ListPendingFriendRequests();
    Check(inbox.result.success&&inbox.requests.size()==1,"inbox");
    const auto key=inbox.requests.front().request_id;
    Check(second->DecideFriendRequest(aid,key,true).success,"accept friendship");
    auto x=first->OpenContactCall(bid,key);
    Check(x.result.success,"open");
    const auto page=second->ListCallContacts();
    Check(page.result.success&&page.call_directions==std::vector<std::string>{"incoming"},"incoming marker");
    auto y=second->OpenContactCall(aid,key);
    Check(y.result.success&&x.room==y.room&&x.own_alias==y.other_alias&&y.own_alias==x.other_alias,"pairing");
    luma::server::signaling::TcpSignalingServer server;
    const auto port=LocalPort([&](auto p){return server.Start(p);});
    PreviewCall a,b,other;
    auto until=[&](auto predicate){
        const auto deadline=std::chrono::steady_clock::now()+4s;
        while(std::chrono::steady_clock::now()<deadline){
            a.Poll();b.Poll();other.Poll();
            if(predicate())return;
            std::this_thread::sleep_for(10ms);
        }
        throw std::runtime_error("local signaling timeout");
    };
    Check(a.StartForContact("127.0.0.1",port,x.room,x.own_alias,x.other_alias,{},{}),"A join");
    Check(b.StartForContact("127.0.0.1",port,y.room,y.own_alias,y.other_alias,{},{}),"B join");
    Check(other.Start("127.0.0.1",port,x.room,"observer",{},{}),"third participant");
    until([&]{return a.State()==CallState::Ready&&b.State()==CallState::Ready&&
        a.Participants().size()==1&&b.Participants().size()==1&&other.Participants().size()==2;});
    Check(!a.Call("observer")&&other.Call(x.own_alias),"unexpected target selectable");
    Check(b.Call(y.other_alias),"contact dial");
    until([&]{return a.State()==CallState::Incoming;});
    Check(a.Remote()==x.other_alias&&a.Reject(),"incoming call from wrong participant");
    until([&]{return b.State()==CallState::Ready;});
    Check(a.Participants().size()==1&&b.Participants().size()==1,"unexpected participant");
    a.Stop();b.Stop();other.Stop();server.Stop();
    first->Stop();second->Stop();
    Check(auth->Stop().IsOk(),"account stop");
}
}
int main() {
    _putenv_s("LUMALIVE_AUTH_ENV","test");
    _putenv_s("LUMALIVE_AUTH_TLS_CA_FILE","");
    _putenv_s("LUMALIVE_AUTH_TLS_CERT_FILE","");
    _putenv_s("LUMALIVE_AUTH_TLS_KEY_FILE","");
    _putenv_s("LUMALIVE_EMAIL_PROVIDER","development");
    _putenv_s("LUMALIVE_SMS_PROVIDER","development");
    if(FAILED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)))return 1;
    int result=0;
    try {Run();std::cout<<"PASS: same-name contacts, reciprocal room, target filtering, dial and reject\n";}
    catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';result=1;}
    CoUninitialize();
    return result;
}
