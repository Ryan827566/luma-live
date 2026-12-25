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
std::string ContactCalls(Client& a,Client& b,Client& c,RawClient& raw,
                         std::int64_t current,std::int64_t stale,std::atomic<std::int64_t>& epoch){
    const auto aid=a.Session().user.user_id,bid=b.Session().user.user_id,cid=c.Session().user.user_id;
    const auto key=std::to_string(current);
    const auto checkPage=[&](const char* direction){
        const auto page=raw.Exchange({Type::ListCallContacts,{raw.token,""}});
        Require(page.type==Type::CallContacts&&page.fields==std::vector<std::string>{
            "1","0",bid,"Bob Renamed",key,direction},"call page leaked data or gave wrong direction");
    };
    epoch.fetch_add(60);
    RawError(raw.Exchange({Type::OpenContactCall,{b.Session().token,aid,key}}),"invalid_session");
    RawError(raw.Exchange({Type::ListCallContacts,{b.Session().token,""}}),"invalid_session");
    RawError(raw.Exchange({Type::ListCallContacts,{raw.token}}),"invalid_request");
    RawError(raw.Exchange({Type::ListCallContacts,{raw.token,"bad id"}}),"invalid_request");
    RawError(raw.Exchange({Type::OpenContactCall,{raw.token,bid}}),"invalid_request");
    RawError(raw.Exchange({Type::OpenContactCall,{raw.token,bid,key,aid}}),"invalid_request");
    RawError(raw.Exchange({Type::OpenContactCall,{raw.token,aid,key}}),"invalid_request");
    RawError(raw.Exchange({Type::OpenContactCall,{raw.token,"bad id",key}}),"invalid_request");
    for(const auto& bad:std::vector<std::string>{"","0","-1","1x","9223372036854775808","0"+key})
        RawError(raw.Exchange({Type::OpenContactCall,{raw.token,bid,bad}}),"invalid_request");
    Require(a.OpenContactCall(bid,current).result.code=="rate_limited","call budget bypassed on second connection");
    checkPage("none");
    Pass("call_validates_actor_pair_key_and_separate_budget");

    epoch.fetch_add(60);
    RawError(raw.Exchange({Type::OpenContactCall,{raw.token,cid,key}}),"contact_not_found");
    Require(a.OpenContactCall(bid,stale).result.code=="contact_not_found","stale call key accepted");
    const auto third=c.OpenContactCall(bid,current);
    Require(third.result.code=="contact_not_found"&&third.room.empty()&&third.own_alias.empty()&&third.other_alias.empty(),
            "unrelated user got call credentials");
    checkPage("none");
    Pass("call_rejects_stale_key_and_non_contacts");

    const auto first=raw.Exchange({Type::OpenContactCall,{raw.token,bid,key}});
    const auto valid=[](const std::string& value){
        return value.size()==32&&value.find_first_not_of("0123456789abcdef")==std::string::npos;
    };
    const auto& f=first.fields;
    Require(first.type==Type::ContactCall&&f.size()==5&&f[0]==bid&&f[1]==key&&valid(f[2])&&valid(f[3])&&valid(f[4])&&
            f[2]!=f[3]&&f[3]!=f[4]&&f[2]!=f[4],"wrong room or alias fields");
    checkPage("outgoing");
    const auto incoming=b.ListCallContacts(),outside=c.ListCallContacts(),end=a.ListCallContacts(bid);
    Require(incoming.result.success&&incoming.relationship_ids==std::vector<std::int64_t>{current}&&
            incoming.call_directions==std::vector<std::string>{"incoming"}&&outside.result.success&&
            outside.contacts.empty()&&outside.call_directions.empty()&&end.result.success&&
            end.contacts.empty()&&end.call_directions.empty()&&!end.has_more,"incorrect call page scope or cursor");
    const auto legacy=raw.Exchange({Type::ListManagedContacts,{raw.token,""}});
    Require(legacy.type==Type::ManagedContacts&&legacy.fields==std::vector<std::string>{"1","0",bid,"Bob Renamed",key},
            "legacy managed page changed during call");
    Pass("call_directions_private_and_legacy_unchanged");

    epoch.fetch_add(599);
    for(int i=0;i<29;++i)Require(a.ListManagedContacts().result.success,"read budget exhausted early");
    checkPage("outgoing");
    Require(a.ListCallContacts().result.code=="rate_limited","call page bypassed contacts limit");
    const auto retry=a.OpenContactCall(bid,current),answer=b.OpenContactCall(aid,current);
    Require(retry.result.success&&retry.room==f[2]&&retry.own_alias==f[3]&&retry.other_alias==f[4]&&
            answer.result.success&&answer.room==f[2]&&answer.own_alias==f[4]&&answer.other_alias==f[3],
            "repeat or reverse call did not converge");
    Require(b.ListCallContacts().call_directions==std::vector<std::string>{"incoming"},"answer changed direction");
    Pass("call_shared_read_budget_and_reciprocal_aliases");

    epoch.fetch_add(1);
    Require(b.ListCallContacts().call_directions==std::vector<std::string>{"none"},"retry extended invitation");
    const auto fresh=b.OpenContactCall(aid,current);
    Require(fresh.result.success&&fresh.room!=answer.room&&fresh.own_alias!=answer.own_alias&&
            fresh.other_alias!=answer.other_alias,"expired credentials reused");
    epoch.fetch_add(60);
    checkPage("incoming");
    Pass("call_expires_exactly_at_ten_minutes_and_rotates");
    return fresh.room;
}

// Reuse the three authenticated users, second connection and injected clock.
// No external account, clock changes on the host, or extra service processes.
void FriendRequests(Client& a,Client& b,Client& c,RawClient& raw,std::atomic<std::int64_t>& epoch){
    const auto aid=a.Session().user.user_id,bid=b.Session().user.user_id,cid=c.Session().user.user_id;
    const auto sent=[](Client& actor,const std::string& id,const char* expected){
        const auto result=actor.SendFriendRequest(id);
        Require(result.result.success&&result.status==expected,"wrong friend request outcome");
    };
    const auto denied=[](Client& actor,const std::string& id,const char* code){
        const auto result=actor.SendFriendRequest(id);
        Require(!result.result.success&&result.result.code==code&&result.status.empty(),"wrong friend request error");
    };
    const auto inbox=[](Client& actor){
        auto result=actor.ListIncomingFriendRequests();
        Require(result.result.success,"friend inbox failed");
        return result.requests;
    };
    for(const auto frame:{"59junk|id|created", " 61|0", "+61|0", "256|0", "|0"}){
        bool rejected=false;
        try{(void)luma::contracts::auth::wire::decode_line(frame);}
        catch(const std::invalid_argument&){rejected=true;}
        Require(rejected,"malformed packet type accepted");
    }
    Require(luma::contracts::auth::wire::decode_line("61|0\r\n").type==Type::IncomingFriendRequests,"CRLF rejected");
    RawError(raw.Exchange({Type::SendFriendRequest,{raw.token,"bad\rid"}}),"invalid_user_id");
    RawError(raw.Exchange({Type::SendFriendRequest,{raw.token,bid,cid}}),"invalid_request");
    RawError(raw.Exchange({Type::ListIncomingFriendRequests,{raw.token,bid}}),"invalid_request");
    Pass("friend_frame_and_actor_fields");
    denied(a,aid,"self_request");
    denied(a,bid+"|extra","invalid_user_id");
    denied(a,"missing-friend-id","user_not_found");
    RawError(raw.Exchange({Type::SendFriendRequest,{b.Session().token,cid}}),"invalid_session");
    RawError(raw.Exchange({Type::ListIncomingFriendRequests,{b.Session().token}}),"invalid_session");
    Require(inbox(a).empty()&&inbox(b).empty()&&inbox(c).empty(),"invalid request wrote data");
    Pass("friend_invalid_targets_and_cross_connection");

    const auto first=epoch.load();
    sent(a,bid,"created");
    epoch.fetch_add(1);
    sent(a,bid,"already_pending");
    sent(b,aid,"incoming_pending");
    sent(c,bid,"created");
    const auto rows=inbox(b);
    Require(rows.size()==2&&rows[0].sender.user_id==cid&&rows[0].sender.display_name=="Carol Lookup"&&
            rows[0].created_at_epoch_seconds==first+1&&rows[1].sender.user_id==aid&&
            rows[1].sender.display_name=="Alice Lookup"&&rows[1].created_at_epoch_seconds==first,
            "inbox order, sender, or timestamp mismatch");
    Require(inbox(a).empty()&&inbox(c).empty(),"sender received an outgoing request");
    Pass("friend_first_direction_and_inbox_ownership");

    sent(c,aid,"created");
    const auto reply=raw.Exchange({Type::ListIncomingFriendRequests,{raw.token}});
    Require(reply.type==Type::IncomingFriendRequests&&reply.fields==std::vector<std::string>{
        "1",cid,"Carol Lookup",std::to_string(first+1)},"inbox exposed unexpected fields");
    Require(a.Session().user.user_id==aid&&b.Session().user.user_id==bid,"friend request changed session");
    Pass("friend_public_fields_only");
    Require(c.UpdateProfile("lookup.carol","lookup.carol@example.invalid","Carol\x1f Hidden","").success,
            "legacy sender rename failed");
    const auto safe=inbox(b);
    Require(safe.size()==2&&safe[0].sender.user_id==cid&&safe[0].sender.display_name.empty()&&
            safe[1].sender.display_name=="Alice Lookup","unavailable name disrupted the inbox");
    Require(c.UpdateProfile("lookup.carol","lookup.carol@example.invalid","Carol Lookup","").success,
            "sender name restore failed");
    Pass("friend_legacy_sender_does_not_block_inbox");

    epoch.fetch_add(60);
    for(int i=0;i<10;++i){
        if(i%2)sent(a,bid,"already_pending");
        else RawError(raw.Exchange({Type::SendFriendRequest,{raw.token,"invalid id"}}),"invalid_user_id");
    }
    denied(a,bid,"rate_limited");
    RawError(raw.Exchange({Type::SendFriendRequest,{raw.token,cid}}),"rate_limited");
    Require(inbox(b).size()==2,"limited sender changed inbox");
    for(int i=0;i<30;++i)Require(inbox(a).size()==1,"wrong inbox under budget");
    RawError(raw.Exchange({Type::ListIncomingFriendRequests,{raw.token}}),"rate_limited");
    const auto limited=a.ListIncomingFriendRequests();
    Require(!limited.result.success&&limited.result.code=="rate_limited"&&limited.requests.empty(),
            "rate-limited inbox leaked records");
    Require(inbox(c).empty(),"friend rate limits crossed actors");
    Found(a,bid,"Bob Renamed");
    epoch.fetch_add(59);
    denied(a,bid,"rate_limited");
    epoch.fetch_add(1);
    sent(a,bid,"already_pending");
    Require(inbox(a).size()==1,"inbox rate window did not reset");
    Pass("friend_budgets_per_actor_per_operation");

    // Same server second for both sends: the action key must not be a timestamp.
    epoch.fetch_add(60);
    const auto pending=b.ListPendingFriendRequests();
    Require(pending.result.success&&pending.requests.size()==2,"pending request count");
    const auto old=pending.requests[1].request_id;
    Require(old>0&&pending.requests[1].sender.user_id==aid&&
        old!=pending.requests[0].request_id&&inbox(b)[1].request_id==0,"legacy and actionable inbox mismatch");
    const auto oldKey=std::to_string(old);
    const auto pendingReply=raw.Exchange({Type::ListPendingFriendRequests,{raw.token}});
    Require(pendingReply.type==Type::PendingFriendRequests&&pendingReply.fields.size()==5&&
        pendingReply.fields[0]=="1"&&pendingReply.fields[1]==cid&&pendingReply.fields[2]=="Carol Lookup",
        "unexpected pending fields");
    Pass("decision_versioned_inbox");
    RawError(raw.Exchange({Type::DecideFriendRequest,{b.Session().token,aid,oldKey,"accept"}}),"invalid_session");
    RawError(raw.Exchange({Type::DecideFriendRequest,{raw.token,bid,oldKey,"accept"}}),"request_not_found");
    RawError(raw.Exchange({Type::DecideFriendRequest,{raw.token,cid,"0"+oldKey,"accept"}}),"invalid_request");
    RawError(raw.Exchange({Type::DecideFriendRequest,{raw.token,cid,oldKey,"approve"}}),"invalid_request");
    RawError(raw.Exchange({Type::ListContacts,{raw.token,bid}}),"invalid_request");
    RawError(raw.Exchange({Type::ListContacts,{b.Session().token}}),"invalid_session");
    Require(c.DecideFriendRequest(aid,old,true).code=="request_not_found"&&inbox(b).size()==2,
            "unrelated actor could decide");
    Pass("decision_rejects_wrong_actor_and_bad_fields");

    const auto contacts=[](Client& client){
        auto result=client.ListContacts();
        Require(result.result.success,"contacts failed");
        return result.contacts;
    };
    Require(b.DecideFriendRequest(aid,old,false).success&&inbox(b).size()==1&&
        contacts(a).empty()&&contacts(b).empty(),"rejection made contacts");
    sent(a,bid,"created");
    const auto findA=[&](){
        const auto list=b.ListPendingFriendRequests();
        Require(list.result.success&&list.requests.size()==2,"missing reapplication");
        for(const auto& r:list.requests)if(r.sender.user_id==aid)return r.request_id;
        throw std::runtime_error("wrong sender after retry");
    };
    const auto retry=findA();
    Require(b.DecideFriendRequest(aid,retry,false).success,"reject retry");
    sent(a,bid,"created");
    const auto current=findA();
    Require(current!=retry&&current!=old&&b.DecideFriendRequest(aid,retry,true).code=="request_not_found"&&
        findA()==current,"stale same-second action accepted");
    Pass("decision_reject_and_same_second_retry");

    Require(a.OpenContactCall(bid,current).result.code=="contact_not_found","pending call allowed");
    Pass("call_pending_rejected");
    Require(b.DecideFriendRequest(aid,current,true).success,"accept failed");
    Require(b.DecideFriendRequest(aid,current,false).code=="request_not_found","accepted twice");
    const auto left=contacts(a),right=contacts(b);
    Require(left.size()==1&&left[0].user_id==bid&&left[0].display_name=="Bob Renamed"&&
            right.size()==1&&right[0].user_id==aid&&right[0].display_name=="Alice Lookup"&&
            contacts(c).empty()&&inbox(b).size()==1,"not mutual or isolated");
    const auto contactReply=raw.Exchange({Type::ListContacts,{raw.token}});
    Require(contactReply.type==Type::Contacts&&contactReply.fields==std::vector<std::string>{"1",bid,"Bob Renamed"},
        "unexpected contact fields");
    const auto firstPage=raw.Exchange({Type::ListContactPage,{raw.token,""}});
    Require(firstPage.type==Type::ContactPage&&firstPage.fields==std::vector<std::string>{"1","0",bid,"Bob Renamed"},
        "unexpected paged fields");
    const auto end=a.ListContacts(bid);
    Require(end.result.success&&end.contacts.empty()&&!end.has_more&&!end.legacy_limit,"cursor was not exclusive");
    Pass("contact_page_legacy_and_exclusive");
    RawError(raw.Exchange({Type::ListContactPage,{b.Session().token,""}}),"invalid_session");
    RawError(raw.Exchange({Type::ListContactPage,{raw.token}}),"invalid_request");
    RawError(raw.Exchange({Type::ListContactPage,{raw.token,"bad id"}}),"invalid_request");
    RawError(raw.Exchange({Type::ListContactPage,{raw.token,bid,aid}}),"invalid_request");
    Require(a.ListContacts("bad|id").result.code=="invalid_request"&&a.IsAuthenticated(),
        "bad cursor must not be sent");
    Pass("contact_page_invalid_session_and_cursor");
    denied(a,bid,"already_friends");
    denied(b,aid,"already_friends");
    Pass("decision_mutual_contacts_no_duplicate");

    const auto otherId=pendingReply.fields[4];
    const auto decision=raw.Exchange({Type::DecideFriendRequest,{raw.token,cid,otherId,"reject"}});
    Require(decision.type==Type::FriendRequestDecided&&
        decision.fields==std::vector<std::string>{cid,otherId,"rejected"}&&inbox(a).empty(),
        "unexpected decision fields");
    RawError(raw.Exchange({Type::DecideFriendRequest,{raw.token,cid,otherId,"accept"}}),"request_not_found");
    Pass("decision_ack_and_replay");

    const auto managed=a.ListManagedContacts();
    const auto reverse=b.ListManagedContacts();
    Require(managed.result.success&&reverse.result.success&&managed.contacts.size()==1&&
        managed.contacts[0].user_id==bid&&managed.relationship_ids==std::vector<std::int64_t>{current}&&
        reverse.relationship_ids==managed.relationship_ids&&a.ListContacts().relationship_ids.empty(),
        "managed and read-only contacts diverged");
    Pass("managed_contact_mutual_keys");
    const auto room=ContactCalls(a,b,c,raw,current,old,epoch);
    const auto activeKey=std::to_string(current);
    RawError(raw.Exchange({Type::RemoveContact,{b.Session().token,aid,activeKey}}),"invalid_session");
    RawError(raw.Exchange({Type::RemoveContact,{raw.token,bid,"0"+activeKey}}),"invalid_request");
    RawError(raw.Exchange({Type::RemoveContact,{raw.token,bid,activeKey,cid}}),"invalid_request");
    Require(c.RemoveContact(bid,current).code=="contact_not_found"&&
            a.RemoveContact(aid,current).code=="invalid_request"&&
            a.RemoveContact(bid,0).code=="invalid_request"&&contacts(a).size()==1,
            "unrelated actor or bad key removed contact");
    Pass("contact_removal_session_and_pair");
    Require(b.RemoveContact(aid,current).success&&contacts(a).empty()&&contacts(b).empty()&&
        a.RemoveContact(bid,current).code=="contact_not_found","removal not symmetric or replayed");
    Pass("contact_removed_and_repeat_rejected");
    Require(a.OpenContactCall(bid,current).result.code=="contact_not_found"&&
            b.OpenContactCall(aid,current).result.code=="contact_not_found","removed peers reopened call");
    sent(a,bid,"created");
    const auto rebuilt=findA();
    Require(rebuilt!=current&&a.RemoveContact(bid,rebuilt).code=="contact_not_found"&&findA()==rebuilt,
        "pending request removed");
    Require(b.DecideFriendRequest(aid,rebuilt,true).success&&
        a.RemoveContact(bid,current).code=="contact_not_found"&&contacts(a).size()==1&&
        b.ListManagedContacts().relationship_ids==std::vector<std::int64_t>{rebuilt},
        "stale removal affected new friendship");
    Pass("contact_removal_protects_pending_and_readded");
    Require(a.OpenContactCall(bid,current).result.code=="contact_not_found"&&
            a.ListCallContacts().call_directions==std::vector<std::string>{"none"},"readded peer inherited call");
    const auto newCall=a.OpenContactCall(bid,rebuilt);
    Require(newCall.result.success&&newCall.room!=room,"readded peer reused room");
    Pass("call_revoked_on_removal_and_readdition");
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
        FriendRequests(*a,*b,*c,raw,epoch);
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
        const auto active=a->ListCallContacts();
        Require(active.result.success&&active.relationship_ids.size()==1,"missing relationship before deletion");
        Require(b->DeleteAccount().success,"target deletion failed");
        Require(a->OpenContactCall(bid,active.relationship_ids.front()).result.code=="contact_not_found",
                "deleted account still callable");
        Pass("call_deleted_peer_rejected");
        const auto afterDelete=a->ListContacts();
        Require(afterDelete.result.success&&afterDelete.contacts.empty(),"deleted contact remained");
        Pass("contacts_deleted_peer_cleared");
        Error(*a,bid,"user_not_found");RawError(raw.Lookup(bid),"user_not_found");Pass("deleted_target_missing");
        const auto deleted=a->SendFriendRequest(bid);
        Require(!deleted.result.success&&deleted.result.code=="user_not_found","deleted friend target accepted");
        Require(a->RevokeOtherSessions().success,"session revocation failed");
        RawError(raw.Lookup(cid),"invalid_session");Pass("revoked_connection_rejected");
        RawError(raw.Exchange({Type::SendFriendRequest,{raw.token,cid}}),"invalid_session");
        RawError(raw.Exchange({Type::ListIncomingFriendRequests,{raw.token}}),"invalid_session");
        Pass("friend_revoked_session");
        RawError(raw.Exchange({Type::ListPendingFriendRequests,{raw.token}}),"invalid_session");
        RawError(raw.Exchange({Type::ListContacts,{raw.token}}),"invalid_session");
        RawError(raw.Exchange({Type::DecideFriendRequest,{raw.token,cid,"1","accept"}}),"invalid_session");
        Pass("decision_revoked_session");
        RawError(raw.Exchange({Type::OpenContactCall,{raw.token,cid,"1"}}),"invalid_session");
        RawError(raw.Exchange({Type::ListCallContacts,{raw.token,""}}),"invalid_session");
        Pass("call_revoked_session");
        Found(*a,cid,"Carol Lookup");Pass("revoking_connection_stays_valid");
        Require(a->Logout().success,"actor logout failed");
        const auto signed_out=a->FindUserById(cid);
        Require(!signed_out.result.success&&signed_out.profile.user_id.empty()&&signed_out.profile.display_name.empty(),"signed-out lookup retained result");
        Pass("signed_out_client_rejected");
        const auto noInbox=a->ListIncomingFriendRequests();
        Require(!noInbox.result.success&&noInbox.requests.empty()&&!a->SendFriendRequest(cid).result.success,
                "signed-out friend actions accepted");
        Pass("friend_signed_out");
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
