#include "IAuthService.hpp"
#include "IAuthStore.hpp"
#include "IAccountService.hpp"
#include "contracts/auth/AuthCrypto.hpp"
#include "contracts/auth/AuthWire.hpp"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
using Socket=SOCKET;
constexpr Socket InvalidSocket=INVALID_SOCKET;
void Close(Socket socket){::closesocket(socket);}
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
using Socket=int;
constexpr Socket InvalidSocket=-1;
void Close(Socket socket){::close(socket);}
#endif

namespace {
using luma::contracts::auth::wire::Packet;
using luma::contracts::auth::wire::Type;
using Clock=std::chrono::steady_clock;
using Client=luma::client::account::IAccountService;
unsigned checks=0;
void Require(bool ok,const char* detail){if(!ok)throw std::runtime_error(detail);}
void Pass(const char* name){++checks;std::cout<<"lookup case="<<name<<" status=PASS"<<std::endl;}
struct TestSockets {
    TestSockets(){
#ifdef _WIN32
        WSADATA data{};Require(::WSAStartup(MAKEWORD(2,2),&data)==0,"test socket startup failed");
#endif
    }
    ~TestSockets(){
#ifdef _WIN32
        ::WSACleanup();
#endif
    }
};
std::uint16_t AvailablePort(){
    const auto socket=::socket(AF_INET,SOCK_STREAM,0);
    Require(socket!=InvalidSocket,"port reservation socket failed");
    try{
        sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        Require(::bind(socket,reinterpret_cast<sockaddr*>(&address),sizeof(address))==0,"random port reservation failed");
#ifdef _WIN32
        int length=sizeof(address);
#else
        socklen_t length=sizeof(address);
#endif
        Require(::getsockname(socket,reinterpret_cast<sockaddr*>(&address),&length)==0,"random port query failed");
        const auto port=ntohs(address.sin_port);Require(port!=0,"OS selected invalid port");
        Close(socket);return port;
    }catch(...){Close(socket);throw;}
}
void Env(const char* name,const char* value){
#ifdef _WIN32
    _putenv_s(name,value);
#else
    setenv(name,value,1);
#endif
}
void Ready(Socket socket,bool writing,Clock::time_point deadline){
    const auto us=std::chrono::duration_cast<std::chrono::microseconds>(deadline-Clock::now()).count();
    Require(us>0,"raw TCP deadline exceeded");
    timeval tv{};tv.tv_sec=static_cast<long>(us/1000000);tv.tv_usec=static_cast<long>(us%1000000);
    fd_set fds;FD_ZERO(&fds);FD_SET(socket,&fds);
#ifdef _WIN32
    const auto ready=::select(0,writing?nullptr:&fds,writing?&fds:nullptr,nullptr,&tv);
#else
    const auto ready=::select(socket+1,writing?nullptr:&fds,writing?&fds:nullptr,nullptr,&tv);
#endif
    Require(ready>0,"raw TCP wait failed");
}
struct RawClient {
    Socket socket=InvalidSocket;
    std::string token;
    explicit RawClient(std::uint16_t port){
        socket=::socket(AF_INET,SOCK_STREAM,0);Require(socket!=InvalidSocket,"raw socket creation failed");
        try{
#ifdef _WIN32
            u_long nonblocking=1;Require(::ioctlsocket(socket,FIONBIO,&nonblocking)==0,"raw nonblocking setup failed");
#else
            const auto flags=::fcntl(socket,F_GETFL,0);
            Require(flags>=0&&::fcntl(socket,F_SETFL,flags|O_NONBLOCK)==0,"raw nonblocking setup failed");
#endif
            sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
            address.sin_port=htons(port);
            if(::connect(socket,reinterpret_cast<sockaddr*>(&address),sizeof(address))!=0){
                Ready(socket,true,Clock::now()+std::chrono::seconds(5));
                int error=0;
#ifdef _WIN32
                int length=sizeof(error);
#else
                socklen_t length=sizeof(error);
#endif
                Require(::getsockopt(socket,SOL_SOCKET,SO_ERROR,reinterpret_cast<char*>(&error),&length)==0&&error==0,"raw connect failed");
            }
        }catch(...){Close(socket);socket=InvalidSocket;throw;}
    }
    ~RawClient(){if(socket!=InvalidSocket)Close(socket);}
    RawClient(const RawClient&)=delete;
    RawClient& operator=(const RawClient&)=delete;
    Packet Exchange(const Packet& request){
        const auto deadline=Clock::now()+std::chrono::seconds(5);
        const auto bytes=luma::contracts::auth::wire::encode(request);
        std::size_t off=0;
        while(off<bytes.size()){
            Ready(socket,true,deadline);
#ifdef MSG_NOSIGNAL
            constexpr int flags=MSG_NOSIGNAL;
#else
            constexpr int flags=0;
#endif
            const auto n=::send(socket,bytes.data()+off,static_cast<int>(bytes.size()-off),flags);
            Require(n>0,"raw send failed");off+=static_cast<std::size_t>(n);
        }
        std::string line;char c=0;
        while(true){
            Ready(socket,false,deadline);Require(::recv(socket,&c,1,0)==1,"raw receive failed");
            if(c=='\n')break;
            line.push_back(c);Require(line.size()<65536,"raw response oversized");
        }
        return luma::contracts::auth::wire::decode_line(line);
    }
    void Login(const std::string& username){
        const auto challenge=Exchange({Type::LoginBegin,{username,"lookup-raw-device","Lookup raw"}});
        Require(challenge.type==Type::LoginChallenge&&challenge.fields.size()==4,"raw login challenge invalid");
        using namespace luma::contracts::auth::crypto;
        const auto verifier=pbkdf2_hmac_sha256("lookup fixture password",from_hex(challenge.fields[0]),
            static_cast<std::uint32_t>(std::stoul(challenge.fields[3])));
        const auto reply=Exchange({Type::LoginProof,{hex(hmac_sha256(verifier,from_hex(challenge.fields[1]))),""}});
        Require(reply.type==Type::LoginOk&&reply.fields.size()==11&&!reply.fields[0].empty(),"raw login failed");
        token=reply.fields[0];
    }
    Packet Lookup(const std::string& target){return Exchange({Type::FindUserById,{token,target}});}
};
void RawError(const Packet& reply,const char* code){
    Require(reply.type==Type::Error&&reply.fields.size()==2&&reply.fields[0]==code,"unexpected raw lookup error");
}
void RawFound(const Packet& reply,const std::string& id,const std::string& name){
    Require(reply.type==Type::UserFound&&reply.fields.size()==2&&reply.fields[0]==id&&reply.fields[1]==name,
        "public raw response must contain exactly ID and display name");
}
void Found(Client& client,const std::string& id,const std::string& name){
    const auto before=client.Session();
    const auto result=client.FindUserById(id);
    Require(result.result.success&&result.profile.user_id==id&&result.profile.display_name==name,"client lookup result mismatch");
    const auto after=client.Session();
    Require(after.token==before.token&&after.user.user_id==before.user.user_id&&
        after.user.display_name==before.user.display_name&&after.user.email==before.user.email&&
        after.user.phone==before.user.phone,"lookup overwrote actor private session profile");
}
void Error(Client& client,const std::string& id,const char* code){
    const auto result=client.FindUserById(id);
    Require(!result.result.success&&result.result.code==code&&result.profile.user_id.empty()&&result.profile.display_name.empty(),
        "failed client lookup leaked stale public data or wrong code");
}
std::unique_ptr<Client> Account(std::uint16_t port,const std::string& name,const std::string& display){
    auto client=luma::client::account::CreateAccountService();
    Require(client->Connect("127.0.0.1",port).success,"account connect failed");
    Require(client->Register(name,name+"@example.invalid",display,"lookup fixture password").success,"account registration failed");
    Require(client->Login(name,"lookup fixture password").success&&client->IsAuthenticated(),"account login failed");
    return client;
}
}

int main(){
    try{
        Env("LUMALIVE_AUTH_ENV","test");Env("LUMALIVE_AUTH_TLS_CA_FILE","");
        Env("LUMALIVE_AUTH_TLS_CERT_FILE","");Env("LUMALIVE_AUTH_TLS_KEY_FILE","");
        Env("LUMALIVE_EMAIL_PROVIDER","development");Env("LUMALIVE_SMS_PROVIDER","development");
        TestSockets sockets;
        std::atomic<std::int64_t> epoch{std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count()};
        auto server=luma::server::auth::CreateAuthService(luma::server::auth::CreateInMemoryAuthStore(),[&]{return epoch.load();});
        const auto selected_port=AvailablePort();
        Require(server->StartOnPort(selected_port).IsOk()&&server->Port()==selected_port,"isolated random-port server failed");
        const auto port=server->Port();
        auto a=Account(port,"lookup.alice","Alice Lookup");
        auto b=Account(port,"lookup.bob","Bob Lookup");
        auto c=Account(port,"lookup.carol","Carol Lookup");
        const auto aid=a->Session().user.user_id,bid=b->Session().user.user_id,cid=c->Session().user.user_id;
        Require(!aid.empty()&&!bid.empty()&&!cid.empty()&&aid!=bid&&bid!=cid&&aid!=cid,"fixture identities invalid");
        Pass("three_real_accounts");
        Found(*a,aid,"Alice Lookup");Pass("client_self");
        Found(*a,bid,"Bob Lookup");Pass("client_other");
        Found(*b,cid,"Carol Lookup");Pass("third_account");
        RawClient raw(port);raw.Login("lookup.alice");
        RawFound(raw.Lookup(bid),bid,"Bob Lookup");Pass("wire_two_public_fields");
        Error(*a,"missing-exact-id","user_not_found");Pass("missing_clears_result");
        Error(*a," "+bid,"invalid_user_id");Error(*a,bid+" ","invalid_user_id");Pass("no_trim");
        for(const auto& id:std::vector<std::string>{"",std::string(129,'x'),"with space","a|b",std::string(1,'\t'),std::string(1,'\x7f'),"\xEF\xBC\x91"})
            Error(*a,id,"invalid_user_id");
        Pass("client_id_boundaries");
        // Raw frames bypass client validation; the pipe creates an extra field and must be rejected.
        for(const auto& id:std::vector<std::string>{"",std::string(129,'x'),"with space","a|b",std::string(1,'\t'),std::string(1,'\x7f'),"\xEF\xBC\x91"})
            RawError(raw.Lookup(id),"invalid_user_id");
        Pass("server_id_boundaries");
        // Stripping an embedded CR would incorrectly resolve this to Bob's real ID.
        auto malformed_id=bid;
        malformed_id.insert(malformed_id.size()/2,1,'\r');
        Error(*a,malformed_id,"invalid_user_id");
        RawError(raw.Lookup(malformed_id),"invalid_user_id");
        using luma::contracts::auth::wire::decode_line;
        const auto exact=decode_line("56|session|"+bid+"\r\n");
        Require(exact.type==Type::FindUserById&&exact.fields.size()==2&&exact.fields[1]==bid,"CRLF changed ID");
        const auto malformed_reply=decode_line("57|"+malformed_id+"|Bob\r\n");
        Require(malformed_reply.fields.size()==2&&malformed_reply.fields[0]==malformed_id,"embedded CR was normalized");
        bool broken_frame_rejected=false;
        try{(void)decode_line("13|one\rtwo\n");}catch(const std::invalid_argument&){broken_frame_rejected=true;}
        Require(broken_frame_rejected,"unexpected embedded line break accepted");
        Pass("embedded_cr_id_rejected");
        RawError(raw.Lookup(std::string(128,'~')),"user_not_found");RawError(raw.Lookup("!"),"user_not_found");
        Pass("printable_and_128byte_allowed");
        {
            // Older profiles can contain control bytes prohibited in a public lookup response.
            const std::string legacy_name="Bob\x1f Legacy";
            Require(b->UpdateProfile("lookup.bob","lookup.bob@example.invalid",legacy_name,"").success,"legacy profile setup failed");
            const auto actor_token=a->Session().token;
            const auto reply=raw.Lookup(bid);
            RawError(reply,"profile_unavailable");
            Require(reply.fields[1]=="public profile is unavailable","legacy lookup leaked profile data");
            Error(*a,bid,"profile_unavailable");
            Require(a->IsAuthenticated()&&a->Session().token==actor_token,"legacy lookup invalidated caller session");
            Require(b->GetProfile().success&&b->Session().user.display_name==legacy_name,"legacy lookup altered target profile");
            Found(*a,cid,"Carol Lookup");
            RawFound(raw.Lookup(cid),cid,"Carol Lookup");
            Found(*b,aid,"Alice Lookup");
            Pass("legacy_display_name_session_preserved");
        }
        Require(b->UpdateProfile("lookup.bob","lookup.bob@example.invalid","Bob Renamed","https://example.invalid/private-avatar").success,"target update failed");
        Found(*a,bid,"Bob Renamed");RawFound(raw.Lookup(bid),bid,"Bob Renamed");Pass("display_name_updated");
        {
            RawClient anonymous(port);
            RawError(anonymous.Lookup(bid),"invalid_session");Pass("anonymous_rejected");
            RawError(anonymous.Exchange({Type::FindUserById,{b->Session().token,bid}}),"invalid_session");Pass("borrowed_token_rejected");
        }
        RawError(raw.Exchange({Type::FindUserById,{b->Session().token,bid}}),"invalid_session");
        RawFound(raw.Lookup(bid),bid,"Bob Renamed");Pass("authenticated_cross_connection_token_rejected");
        epoch.fetch_add(60);
        // One principal has one allowance across connections and valid/invalid/missing targets.
        for(unsigned i=0;i<30;++i){
            const auto reply=raw.Lookup(i%3==0?bid:i%3==1?"missing-budget-target":"");
            if(i%3==0)RawFound(reply,bid,"Bob Renamed");
            else RawError(reply,i%3==1?"user_not_found":"invalid_user_id");
        }
        Pass("thirty_mixed_attempts_allowed");
        RawError(raw.Lookup(bid),"rate_limited");Pass("thirty_first_rejected");
        Error(*a,bid,"rate_limited");Pass("rate_shared_by_actor_connections");
        Found(*c,bid,"Bob Renamed");Pass("actor_rate_isolation");
        epoch.fetch_add(59);RawError(raw.Lookup(bid),"rate_limited");Pass("window_59_seconds");
        epoch.fetch_add(1);RawFound(raw.Lookup(bid),bid,"Bob Renamed");Pass("window_60_seconds_resets");
        Require(b->DeleteAccount().success,"target deletion failed");
        Error(*a,bid,"user_not_found");RawError(raw.Lookup(bid),"user_not_found");Pass("deleted_target_missing");
        Require(a->RevokeOtherSessions().success,"session revocation failed");
        RawError(raw.Lookup(cid),"invalid_session");Pass("revoked_connection_rejected");
        Found(*a,cid,"Carol Lookup");Pass("revoking_connection_stays_valid");
        Require(a->Logout().success,"actor logout failed");
        const auto signed_out=a->FindUserById(cid);
        Require(!signed_out.result.success&&signed_out.profile.user_id.empty()&&signed_out.profile.display_name.empty(),"signed-out lookup retained result");
        Pass("signed_out_client_rejected");
        Require(a->Stop().success&&b->Stop().success&&c->Stop().success,"client stop failed");
        Require(server->Stop().IsOk()&&!server->IsRunning(),"isolated server stop failed");Pass("cleanup");
        std::cout<<"lookup_summary cases="<<checks<<" failures=0 status=PASS"<<std::endl;
        return 0;
    }catch(const std::exception& error){
        std::cerr<<"lookup failure: "<<error.what()<<std::endl;
        std::cout<<"lookup_summary cases="<<checks<<" failures=1 status=FAIL"<<std::endl;
        return 1;
    }
}
