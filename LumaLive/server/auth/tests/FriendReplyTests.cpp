#include "IAccountService.hpp"
#include "contracts/auth/AuthWire.hpp"
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {
using namespace luma::contracts::auth::wire;
using namespace luma::client::account;
using Clock=std::chrono::steady_clock;
using Fields=std::vector<std::string>;
void Require(bool ok,const char* detail){if(!ok)throw std::runtime_error(detail);}

#ifdef _WIN32
using Handle=SOCKET;
using Length=int;
struct Winsock {
    Winsock(){WSADATA data{};Require(::WSAStartup(MAKEWORD(2,2),&data)==0,"WSAStartup");}
    ~Winsock(){::WSACleanup();}
};
#else
using Handle=int;
using Length=socklen_t;
#endif

struct Socket {
    Handle fd;
    explicit Socket(Handle handle):fd(handle){Require(fd!=static_cast<Handle>(-1),"socket or accept failed");}
    Socket(const Socket&)=delete;
    Socket& operator=(const Socket&)=delete;
#ifdef _WIN32
    ~Socket(){::closesocket(fd);}
    void Nonblocking(){u_long on=1;Require(::ioctlsocket(fd,FIONBIO,&on)==0,"ioctlsocket");}
#else
    ~Socket(){::close(fd);}
    void Nonblocking(){
        const auto flags=::fcntl(fd,F_GETFL,0);
        Require(fd<FD_SETSIZE&&flags>=0&&::fcntl(fd,F_SETFL,flags|O_NONBLOCK)==0,"fcntl");
#ifdef SO_NOSIGPIPE
        const int on=1;
        Require(::setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&on,sizeof(on))==0,"SO_NOSIGPIPE");
#endif
    }
#endif
    void Wait(Clock::time_point deadline,bool write=false)const{
        const auto us=std::chrono::duration_cast<std::chrono::microseconds>(deadline-Clock::now()).count();
        Require(us>0,"peer deadline exceeded");
        timeval tv{};tv.tv_sec=static_cast<long>(us/1000000);tv.tv_usec=static_cast<long>(us%1000000);
        fd_set ready;FD_ZERO(&ready);FD_SET(fd,&ready);
#ifdef _WIN32
        constexpr int nfds=0;
#else
        const int nfds=fd+1;
#endif
        Require(::select(nfds,write?nullptr:&ready,write?&ready:nullptr,nullptr,&tv)>0,"peer select");
    }
    Packet Read(Clock::time_point deadline)const{
        std::string line;
        while(line.size()<4096){
            Wait(deadline);
            char c{};
            Require(::recv(fd,&c,1,0)==1,"peer receive");
            if(c=='\n')return decode_line(line);
            line+=c;
        }
        throw std::runtime_error("oversized request");
    }
    void Write(std::string_view bytes,Clock::time_point deadline)const{
#ifdef MSG_NOSIGNAL
        constexpr int flags=MSG_NOSIGNAL;
#else
        constexpr int flags=0;
#endif
        while(!bytes.empty()){
            Wait(deadline,true);
            const auto n=::send(fd,bytes.data(),static_cast<int>(bytes.size()),flags);
            Require(n>0,"peer send");bytes.remove_prefix(static_cast<std::size_t>(n));
        }
    }
};

constexpr auto Send=Type::SendFriendRequest,Inbox=Type::ListIncomingFriendRequests;
const char* currentCase="setup";

template<class Check>
void Exercise(const char* name,Type operation,std::string response,Check check){
    currentCase=name;
    Socket listener(::socket(AF_INET,SOCK_STREAM,0));
    listener.Nonblocking();
    sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    auto* addr=reinterpret_cast<sockaddr*>(&address);
    Length length=sizeof(address);
    Require(::bind(listener.fd,addr,length)==0&&::listen(listener.fd,1)==0,"listen");
    Require(::getsockname(listener.fd,addr,&length)==0&&address.sin_port!=0,"getsockname");

    auto peer=std::async(std::launch::async,[&listener,operation,&response]{
        const auto deadline=Clock::now()+std::chrono::seconds(5);
        listener.Wait(deadline);
        Socket socket(::accept(listener.fd,nullptr,nullptr));socket.Nonblocking();
        Require(socket.Read(deadline).type==Type::PhoneLogin,"expected synthetic login");
        socket.Write(encode({Type::LoginOk,{"test-access","test-refresh","sid","device","Test",
            "me","fixture","fixture@example.invalid","Me","4102444800","4102444800"}}),deadline);
        auto request=socket.Read(deadline);
        if(operation==Type::ListManagedContacts&&request.type==Type::ListCallContacts){
            Require(request.fields==Fields{"test-access",""},"unexpected call contacts cursor");
            socket.Write(encode({Type::Error,{"unsupported","old server"}}),deadline);
            request=socket.Read(deadline);
        }
        if(operation==Type::ListContactPage&&request.type==Type::ListManagedContacts){
            Require(request.fields==Fields{"test-access","cursor"},"managed fallback lost cursor");
            socket.Write(encode({Type::Error,{"unsupported","old server"}}),deadline);
            request=socket.Read(deadline);
        }
        if(operation==Type::ListContacts){
            Require(request.type==Type::ListContactPage&&request.fields==Fields{"test-access",""},
                "expected initial page before legacy fallback");
            socket.Write(encode({Type::Error,{"unsupported","old server"}}),deadline);
            request=socket.Read(deadline);
        }
        const Fields expected=operation==Send?Fields{"test-access","target"}:
            (operation==Type::OpenContactCall||operation==Type::RemoveContact)?Fields{"test-access","target","7"}:
            (operation==Type::ListCallContacts||operation==Type::ListManagedContacts)?Fields{"test-access",""}:
            operation==Type::ListContactPage?Fields{"test-access","cursor"}:
            operation==Type::DecideFriendRequest?Fields{"test-access","target","7","accept"}:Fields{"test-access"};
        Require(request.type==operation&&request.fields==expected,"unexpected request fields");
        socket.Write(response+"\n",deadline);
        socket.Wait(deadline);
        char c{};
        Require(::recv(socket.fd,&c,1,0)==0,"expected client EOF");
    });

    auto client=CreateAccountService();
    Require(client->Connect("127.0.0.1",ntohs(address.sin_port)).success,"connect");
    Require(client->LoginWithPhoneCode("synthetic","000000").success&&client->IsAuthenticated(),"login");
    check(*client);
    peer.get(); // For rejected frames EOF must precede client destruction or an explicit Stop.
    std::cout<<"friend reply case="<<name<<" PASS\n";
}

void Reject(const char* name,Type operation,const std::string& response){
    Exercise(name,operation,response,[&](IAccountService& client){
        OperationResult result;
        if(operation==Send){
            const auto sent=client.SendFriendRequest("target");
            Require(sent.status.empty(),"returned an untrusted status");result=sent.result;
        }else if(operation==Type::DecideFriendRequest){
            result=client.DecideFriendRequest("target",7,true);
        }else if(operation==Type::OpenContactCall){
            const auto call=client.OpenContactCall("target",7);
            Require(call.room.empty()&&call.own_alias.empty()&&call.other_alias.empty(),"partial invitation");
            result=call.result;
        }else if(operation==Type::ListCallContacts){
            const auto page=client.ListCallContacts();
            Require(page.contacts.empty()&&page.relationship_ids.empty()&&page.call_directions.empty(),"partial call list");
            result=page.result;
        }else if(operation==Type::RemoveContact){
            result=client.RemoveContact("target",7);
        }else if(operation==Type::ListManagedContacts){
            const auto list=client.ListManagedContacts();
            Require(list.contacts.empty()&&list.relationship_ids.empty(),"partial relationship list");
            result=list.result;
        }else if(operation==Type::ListContacts||operation==Type::ListContactPage){
            const auto list=client.ListContacts(operation==Type::ListContactPage?"cursor":"");
            Require(list.contacts.empty()&&!list.has_more&&!list.legacy_limit,"returned partial contacts");result=list.result;
        }else{
            const auto inbox=operation==Inbox?client.ListIncomingFriendRequests():client.ListPendingFriendRequests();
            Require(inbox.requests.empty(),"returned partial inbox");result=inbox.result;
        }
        Require(!result.success&&result.code=="invalid_response","expected invalid_response");
        const auto session=client.Session();
        Require(result.message.find("private@example.invalid")==std::string::npos,"leaked private field");
        Require(!client.IsRunning()&&!client.IsAuthenticated()&&session.token.empty()&&
            session.refresh_token.empty()&&session.user.user_id.empty(),"session retained");
    });
}

void Controls(){
    for(const auto* status:{"created","already_pending","incoming_pending"}){
        Exercise(status,Send,std::string("59|target|")+status,[&](IAccountService& client){
            const auto sent=client.SendFriendRequest("target");
            Require(sent.result.success&&sent.status==status&&client.IsAuthenticated(),"valid status");
            client.Stop();
        });
    }
    std::string full;
    for(int i=100;i<200;++i)full+="|peer-"+std::to_string(i)+"|Name";
    Exercise("legacy-read-only",Type::ListContactPage,"69|1|0|target|Name",[](IAccountService& client){
        const auto list=client.ListManagedContacts("cursor");
        Require(list.result.success&&list.contacts.size()==1&&list.relationship_ids.empty(),
            "old page must be read-only");
        client.Stop();
    });
    Exercise("legacy-full-list",Type::ListContacts,"67|100"+full,[](IAccountService& client){
        const auto list=client.ListContacts();
        Require(list.result.success&&list.contacts.size()==100&&!list.has_more&&list.legacy_limit,
            "old server truncation warning missing");
        client.Stop();
    });
    Exercise("full-page",Type::ListContactPage,"69|100|1"+full,[](IAccountService& client){
        const auto list=client.ListContacts("cursor");
        Require(list.result.success&&list.has_more&&!list.legacy_limit&&list.contacts.size()==100,"full page");
        client.Stop();
    });
    Exercise("never-restart-continuation",Type::ListContactPage,"12|unsupported|old server",[](IAccountService& client){
        const auto list=client.ListContacts("cursor");
        Require(!list.result.success&&list.result.code=="unsupported"&&list.contacts.empty()&&client.IsAuthenticated(),
            "legacy continuation fallback");
        client.Stop();
    });
    Exercise("empty",Inbox,"61|0",[](IAccountService& client){
        const auto inbox=client.ListIncomingFriendRequests();
        Require(inbox.result.success&&inbox.requests.empty()&&client.IsAuthenticated(),"empty inbox");
        client.Stop();
    });
    Exercise("ordered",Inbox,"61|3|b|Bee|42|c|Cee|42|a|Aye|10",[](IAccountService& client){
        const auto inbox=client.ListIncomingFriendRequests();
        const auto& rows=inbox.requests;
        Require(inbox.result.success&&client.IsAuthenticated()&&rows.size()==3&&
            rows[0].sender.user_id=="b"&&rows[0].sender.display_name=="Bee"&&rows[0].created_at_epoch_seconds==42&&
            rows[1].sender.user_id=="c"&&rows[1].sender.display_name=="Cee"&&rows[1].created_at_epoch_seconds==42&&
            rows[2].sender.user_id=="a"&&rows[2].sender.display_name=="Aye"&&rows[2].created_at_epoch_seconds==10,
            "ordered inbox");
        client.Stop();
    });
}
}

int main(){
    try{
#ifdef _WIN32
        Require(_putenv_s("LUMALIVE_AUTH_ENV","test")==0&&_putenv_s("LUMALIVE_AUTH_TLS_CA_FILE","")==0,"test mode");
        Winsock sockets;
#else
        Require(setenv("LUMALIVE_AUTH_ENV","test",1)==0&&unsetenv("LUMALIVE_AUTH_TLS_CA_FILE")==0,"test mode");
#endif
        Controls();
        Exercise("call-list-fallback",Type::ListManagedContacts,"71|1|0|target|Contact|7",[](IAccountService& client){
            const auto page=client.ListCallContacts();
            Require(page.result.success&&page.contacts.size()==1&&page.call_directions.empty()&&
                page.relationship_ids.front()==7,"older service should provide contacts without calls");
            client.Stop();
        });
        const std::string room(32,'a'),left(32,'b'),right(32,'c');
        const auto suffix="|"+room+"|"+left+"|"+right;
        Reject("call-wrong-target",Type::OpenContactCall,"75|someone|7"+suffix);
        Reject("call-wrong-key",Type::OpenContactCall,"75|target|9"+suffix);
        Reject("call-equal-peers",Type::OpenContactCall,"75|target|7|"+room+"|"+left+"|"+left);
        Reject("call-bad-room",Type::OpenContactCall,"75|target|7|bad|"+left+"|"+right);
        Reject("call-extra-field",Type::OpenContactCall,"75|target|7"+suffix+"|extra");
        Reject("call-bad-direction",Type::ListCallContacts,"77|1|0|target|Contact|7|unknown");
        Reject("call-list-no-direction",Type::ListCallContacts,"77|1|0|target|Contact|7");
        Reject("missing-relationship",Type::ListManagedContacts,"71|1|0|a|Name");
        Reject("duplicate-relationship",Type::ListManagedContacts,"71|2|0|a|A|7|b|B|7");
        Reject("zero-relationship",Type::ListManagedContacts,"71|1|0|a|A|0");
        Reject("padded-relationship",Type::ListManagedContacts,"71|1|0|a|A|07");
        Reject("unrequested-read-only",Type::ListManagedContacts,"69|0|0");
        Reject("remove-wrong-id",Type::RemoveContact,"73|other|7");
        Reject("remove-wrong-key",Type::RemoveContact,"73|target|8");
        Reject("remove-extra",Type::RemoveContact,"73|target|7|extra");
        Reject("remove-unexpected-ack",Type::RemoveContact,"65|target|7|accepted");
        Reject("missing-key",Type::ListPendingFriendRequests,"63|1|a|A|33");
        Reject("zero-key",Type::ListPendingFriendRequests,"63|1|a|A|33|0");
        Reject("duplicate-key",Type::ListPendingFriendRequests,"63|2|a|A|33|1|b|B|32|1");
        Reject("overflow-key",Type::ListPendingFriendRequests,"63|1|a|A|33|9223372036854775808");
        Reject("unsolicited-inbox-downgrade",Type::ListPendingFriendRequests,"61|0");
        Reject("wrong-decision",Type::DecideFriendRequest,"65|target|7|rejected");
        Reject("wrong-key",Type::DecideFriendRequest,"65|target|8|accepted");
        Reject("wrong-peer",Type::DecideFriendRequest,"65|other|7|accepted");
        Reject("contacts-private",Type::ListContacts,"67|1|id|Name|private@example.invalid");
        Reject("contacts-self",Type::ListContacts,"67|1|me|Me");
        Reject("contacts-duplicate",Type::ListContacts,"67|2|a|A|a|A");
        Reject("contacts-unordered",Type::ListContacts,"67|2|b|B|a|A");
        Reject("contacts-limit",Type::ListContacts,"67|101");
        Reject("page-before-cursor",Type::ListContactPage,"69|1|0|aa|Name");
        Reject("page-repeated-cursor",Type::ListContactPage,"69|1|0|cursor|Name");
        Reject("page-missing-flag",Type::ListContactPage,"69|0");
        Reject("page-bad-flag",Type::ListContactPage,"69|0|01");
        Reject("page-short-more",Type::ListContactPage,"69|1|1|peer|Name");
        Reject("page-reversed",Type::ListContactPage,"69|2|0|y|Name|x|Name");
        Reject("page-duplicate",Type::ListContactPage,"69|2|0|x|Name|x|Copy");
        Reject("page-too-many",Type::ListContactPage,"69|101|0");
        Reject("page-extra-fields",Type::ListContactPage,"69|1|0|id|Name|private@example.invalid");
        Reject("page-unrequested-downgrade",Type::ListContactPage,"67|0");
        Reject("wrong-target",Send,"59|other|created");
        Reject("unknown-status",Send,"59|target|accepted");
        Reject("missing-status",Send,"59|target");
        Reject("extra-status-field",Send,"59|target|created|private@example.invalid");
        Reject("wrong-type",Send,"61|target|created");
        Reject("invalid-error",Send,"12|invalid_session");
        Reject("invalid-send-type",Send,"59junk|target|created");
        Reject("invalid-list-type",Inbox,"61junk|0");
        Reject("wrapped-type",Inbox,"317|0");
        Reject("error-extra-field",Inbox,"12|server_error|retry|private@example.invalid");
        Reject("count-suffix",Inbox,"61|1x|a|A|42");
        Reject("count-padding",Inbox,"61|01|a|A|42");
        Reject("count-mismatch",Inbox,"61|2|a|A|42");
        Reject("extra-private-field",Inbox,"61|1|a|A|42|private@example.invalid");
        std::string oversized="61|101";
        for(int i=0;i<101;++i)oversized+="|u"+std::to_string(i)+"|A|"+std::to_string(101-i);
        Reject("over-100",Inbox,oversized);
        Reject("bad-sender",Inbox,"61|1|bad id|A|42");
        Reject("control-in-name",Inbox,"61|1|a|A\tB|42");
        Reject("self",Inbox,"61|2|a|A|42|me|Me|41");
        Reject("duplicate",Inbox,"61|2|a|A|42|a|Other|41");
        Reject("newer-second",Inbox,"61|2|a|A|42|b|B|43");
        Reject("reversed-tie",Inbox,"61|2|b|B|42|a|A|42");
        for(const auto* stamp:{"0","-1","01","1x","9223372036854775808"})
            Reject(stamp,Inbox,std::string("61|1|b|B|")+stamp);
        return 0;
    }catch(const std::exception& e){
        std::cerr<<"friend reply case="<<currentCase<<" FAIL "<<e.what()<<'\n';
        return 1;
    }
}
