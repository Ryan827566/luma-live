#include "IAccountService.hpp"
#include "contracts/auth/AuthCrypto.hpp"
#include "contracts/auth/AuthWire.hpp"
#include "common/AuthTls.hpp"
#include <atomic>
#include <charconv>
#include <chrono>
#include <limits>
#include <mutex>
#include <unordered_set>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib,"ws2_32.lib")
using Socket=SOCKET; constexpr Socket kInvalidSocket=INVALID_SOCKET;
inline void close_socket(Socket s){::closesocket(s);}
inline bool init_sockets(){static bool once=[](){WSADATA d{};return WSAStartup(MAKEWORD(2,2),&d)==0;}();return once;}
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using Socket=int; constexpr Socket kInvalidSocket=-1;
inline void close_socket(Socket s){::close(s);}
inline bool init_sockets(){return true;}
#endif

namespace luma::client::account {
using luma::contracts::auth::crypto::from_hex;
using luma::contracts::auth::crypto::hex;
using luma::contracts::auth::crypto::hmac_sha256;
using luma::contracts::auth::crypto::pbkdf2_hmac_sha256;
using luma::contracts::auth::crypto::sha256;
using luma::contracts::auth::wire::Packet;
using luma::contracts::auth::wire::Type;

namespace {
using IoClock=std::chrono::steady_clock;
constexpr auto kIoTimeout=std::chrono::seconds(5);

int SocketError(){
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}
bool Interrupted(int error){
#ifdef _WIN32
    return error==WSAEINTR;
#else
    return error==EINTR;
#endif
}
bool WouldBlock(int error){
#ifdef _WIN32
    return error==WSAEWOULDBLOCK;
#else
    return error==EAGAIN||error==EWOULDBLOCK;
#endif
}
bool SetNonBlocking(Socket socket){
#ifdef _WIN32
    u_long enabled=1;
    return ::ioctlsocket(socket,FIONBIO,&enabled)==0;
#else
    if(socket>=FD_SETSIZE)return false;
    const auto flags=::fcntl(socket,F_GETFL,0);
    if(flags<0||::fcntl(socket,F_SETFL,flags|O_NONBLOCK)!=0)return false;
#ifdef SO_NOSIGPIPE
    const int enabled=1;
    if(::setsockopt(socket,SOL_SOCKET,SO_NOSIGPIPE,&enabled,sizeof(enabled))!=0)return false;
#endif
    return true;
#endif
}
bool WaitReady(Socket socket,bool writing,IoClock::time_point deadline){
    while(true){
        const auto now=IoClock::now();
        if(now>=deadline)return false;
        const auto remaining=std::chrono::duration_cast<std::chrono::microseconds>(deadline-now);
        timeval timeout{};timeout.tv_sec=static_cast<long>(remaining.count()/1000000);
        timeout.tv_usec=static_cast<long>(remaining.count()%1000000);
        fd_set ready,errors;FD_ZERO(&ready);FD_ZERO(&errors);FD_SET(socket,&ready);FD_SET(socket,&errors);
#ifdef _WIN32
        const auto result=::select(0,writing?nullptr:&ready,writing?&ready:nullptr,&errors,&timeout);
#else
        const auto result=::select(socket+1,writing?nullptr:&ready,writing?&ready:nullptr,&errors,&timeout);
#endif
        if(result>0)return IoClock::now()<deadline;
        if(result<0&&!Interrupted(SocketError()))return false;
        // Interrupted waits and sub-microsecond timeouts retain the original deadline.
    }
}
bool ConnectSocket(Socket socket,const sockaddr_in& address){
    const auto deadline=IoClock::now()+kIoTimeout;
    if(::connect(socket,reinterpret_cast<const sockaddr*>(&address),sizeof(address))==0)return IoClock::now()<deadline;
    const auto error=SocketError();
#ifdef _WIN32
    const bool pending=WouldBlock(error)||error==WSAEINPROGRESS||error==WSAEALREADY||Interrupted(error);
#else
    const bool pending=WouldBlock(error)||error==EINPROGRESS||error==EALREADY||Interrupted(error);
#endif
    if(!pending||!WaitReady(socket,true,deadline))return false;
    int completion_error=0;
#ifdef _WIN32
    int length=sizeof(completion_error);
#else
    socklen_t length=sizeof(completion_error);
#endif
    return ::getsockopt(socket,SOL_SOCKET,SO_ERROR,reinterpret_cast<char*>(&completion_error),&length)==0&&
        completion_error==0&&IoClock::now()<deadline;
}
}


class AccountService final:public IAccountService{
public:
    ~AccountService()override{Stop();}

    OperationResult Start()override{return Connect(host_,port_);}

    OperationResult Connect(std::string host,std::uint16_t port)override{
        Stop();
        if(host.empty()||!port||!init_sockets())return{false,"invalid account server address"};
        host_=std::move(host);port_=port;
#ifdef _WIN32
        std::shared_ptr<luma::auth::tls::Context> context;
        auto ca=std::filesystem::path(luma::auth::tls::Environment(L"LUMALIVE_AUTH_TLS_CA_FILE"));
        if(ca.empty()&&!luma::auth::tls::DevelopmentMode()){
            const auto adjacent=luma::auth::tls::ExecutableDirectory()/L"lumalive-auth-ca.pem";
            std::error_code error;
            const bool exists=std::filesystem::exists(adjacent,error);
            if(error)return{false,"unable to inspect account TLS trust configuration","tls_configuration"};
            if(exists)ca=adjacent;
        }
        if(!ca.empty()){
            context=luma::auth::tls::Context::Create(false,ca);
            if(!context)return{false,"unable to load account TLS trust configuration","tls_configuration"};
        }else if(!luma::auth::tls::DevelopmentMode())return{false,"account TLS CA file is required","tls_configuration"};
#else
        if(!luma::auth::tls::DevelopmentMode())return{false,"account TLS transport is unavailable on this platform","tls_configuration"};
#endif
        Socket s=::socket(AF_INET,SOCK_STREAM,0);
        if(s==kInvalidSocket)return{false,"socket creation failed"};
        if(!SetNonBlocking(s)){close_socket(s);return{false,"unable to configure account connection"};}
        sockaddr_in a{};a.sin_family=AF_INET;a.sin_port=htons(port_);
#ifdef _WIN32
        if(::InetPtonA(AF_INET,host_.c_str(),&a.sin_addr)!=1){close_socket(s);return{false,"host must be an IPv4 address"};}
#else
        if(::inet_pton(AF_INET,host_.c_str(),&a.sin_addr)!=1){close_socket(s);return{false,"host must be an IPv4 address"};}
#endif
        if(!ConnectSocket(s,a)){close_socket(s);return{false,"unable to connect to auth server"};}
#ifdef _WIN32
        if(context){
            auto channel=std::make_unique<luma::auth::tls::Channel>();
            if(!channel->Open(std::move(context),s,false,host_)){
                ::shutdown(s,SD_BOTH);channel.reset();close_socket(s);
                return{false,"account TLS connection or certificate verification failed","tls_failed"};
            }
            tls_=std::move(channel);
        }
#endif
        socket_=s;running_=true;return{true,"connected"};
    }

    OperationResult Stop()override{
        std::lock_guard lock(mutex_);
        DisconnectLocked();
        return{true,"stopped"};
    }

    bool IsRunning() const override{return running_.load();}

    OperationResult Register(std::string u,std::string e,std::string d,std::string p)override{
        if(!valid_register(u,e,d,p))return{false,"invalid registration data"};
        std::lock_guard lock(mutex_);
        if(!running_)return{false,"account service is not connected"};
        if(!Send({Type::RegisterBegin,{u,e,d}}))return{false,"send failed"};
        Packet q;
        if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        std::uint32_t iterations=0;
        if(!ValidPasswordChallenge(q,Type::RegisterChallenge,iterations))return InvalidChallengeLocked();
        const auto verifier=pbkdf2_hmac_sha256(p,from_hex(q.fields[0]),iterations);
        if(!Send({Type::RegisterFinish,{hex(verifier)} }))return{false,"send failed"};
        if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::RegisterOk||q.fields.size()!=4)return{false,"invalid registration response"};
        return{true,"registered user_id="+q.fields[0]};
    }

    OperationResult Login(
        std::string id,std::string p,std::string device_id,std::string device_name,std::string mfa_code)override{
        if(id.empty()||id.size()>254||p.size()<8||p.size()>128)return{false,"invalid login data"};
        std::lock_guard lock(mutex_);
        if(!running_)return{false,"account service is not connected"};
        if(device_id.empty())device_id="default-device";
        if(device_name.empty())device_name="LumaLive Client";
        if(!valid_text(device_id,128)||!valid_text(device_name,128))return{false,"invalid device information"};

        if(!Send({Type::LoginBegin,{id,device_id,device_name}}))return{false,"send failed"};
        Packet q;
        if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        std::uint32_t iterations=0;
        if(!ValidPasswordChallenge(q,Type::LoginChallenge,iterations))return InvalidChallengeLocked();
        const auto verifier=pbkdf2_hmac_sha256(p,from_hex(q.fields[0]),iterations);
        const auto proof=hmac_sha256(verifier,from_hex(q.fields[1]));
        const bool mfa_required=q.fields[2]=="1";
        if(mfa_required&&mfa_code.empty())return{false,"two-step code required","mfa_required"};

        if(!Send({Type::LoginProof,{hex(proof),mfa_code}}))return{false,"send failed"};
        if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::LoginOk||q.fields.size()!=11)return{false,"invalid login response"};
        if(q.fields[5].empty())return InvalidIdentityResponseLocked();
        std::int64_t expires_at=0,refresh_expires_at=0;
        if(!ParseSessionExpiry(q.fields[9],expires_at)||!ParseSessionExpiry(q.fields[10],refresh_expires_at))
            return InvalidSessionExpiryLocked();

        ClearSessionLocked();
        session_.token=q.fields[0];
        session_.refresh_token=q.fields[1];
        session_.session_id=q.fields[2];
        session_.device_id=q.fields[3];
        session_.device_name=q.fields[4];
        session_.user.user_id=q.fields[5];
        session_.user.username=q.fields[6];
        session_.user.email=q.fields[7];
        session_.user.display_name=q.fields[8];
        session_.user.avatar_url.clear();
        session_.expires_at_epoch_seconds=expires_at;
        session_.refresh_expires_at_epoch_seconds=refresh_expires_at;
        return{true,"login successful"};
    }

    OperationResult Logout()override{
        std::lock_guard lock(mutex_);
        if(!running_)return{false,"account service is not connected"};
        if(session_.token.empty())return{true,"already logged out"};
        if(!Send({Type::Logout,{session_.token}}))return{false,"send failed"};
        Packet q;
        if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::LogoutOk)return{false,"invalid logout response"};
        ClearSessionLocked();
        return{true,"logout successful"};
    }

    OperationResult ValidateSession()override{
        std::lock_guard lock(mutex_);
        if(!running_||session_.token.empty())return{false,"not authenticated"};
        if(!Send({Type::ValidateSession,{session_.token}}))return{false,"send failed"};
        Packet q;
        if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::LoginOk||q.fields.size()!=11)return{false,"invalid session response"};
        if(q.fields[5].empty()||q.fields[5]!=session_.user.user_id)return InvalidIdentityResponseLocked();
        std::int64_t expires_at=0,refresh_expires_at=0;
        if(!ParseSessionExpiry(q.fields[9],expires_at)||!ParseSessionExpiry(q.fields[10],refresh_expires_at))
            return InvalidSessionExpiryLocked();
        session_.token=q.fields[0];
        if(!q.fields[1].empty())session_.refresh_token=q.fields[1];
        session_.session_id=q.fields[2];
        session_.device_id=q.fields[3];
        session_.device_name=q.fields[4];
        session_.user.user_id=q.fields[5];
        session_.user.username=q.fields[6];
        session_.user.email=q.fields[7];
        session_.user.display_name=q.fields[8];
        session_.expires_at_epoch_seconds=expires_at;
        session_.refresh_expires_at_epoch_seconds=refresh_expires_at;
        return{true,"session valid"};
    }

    OperationResult RefreshSession()override{
        std::lock_guard lock(mutex_);
        if(!running_||session_.token.empty()||session_.refresh_token.empty())
            return{false,"refresh token is not available"};
        if(!Send({Type::RefreshSession,{session_.token,session_.refresh_token}}))
            return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::RefreshSessionOk||q.fields.size()!=11)
            return{false,"invalid refresh response"};
        if(q.fields[5].empty()||q.fields[5]!=session_.user.user_id)return InvalidIdentityResponseLocked();
        std::int64_t expires_at=0,refresh_expires_at=0;
        if(!ParseSessionExpiry(q.fields[9],expires_at)||!ParseSessionExpiry(q.fields[10],refresh_expires_at))
            return InvalidSessionExpiryLocked();
        session_.token=q.fields[0];
        session_.refresh_token=q.fields[1];
        session_.session_id=q.fields[2];
        session_.device_id=q.fields[3];
        session_.device_name=q.fields[4];
        session_.user.user_id=q.fields[5];
        session_.user.username=q.fields[6];
        session_.user.email=q.fields[7];
        session_.user.display_name=q.fields[8];
        session_.expires_at_epoch_seconds=expires_at;
        session_.refresh_expires_at_epoch_seconds=refresh_expires_at;
        return{true,"session refreshed"};
    }

    UserLookupResult FindUserById(std::string user_id)override{
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{{false,"not authenticated","invalid_session"},{}};
        if(!contracts::auth::wire::valid_lookup_user_id(user_id))
            return{{false,"invalid user ID","invalid_user_id"},{}};
        if(!Send({Type::FindUserById,{session_.token,user_id}}))
            return{{false,"send failed"},{}};
        Packet q;
        if(!Recv(q))return{{false,"receive failed"},{}};
        if(q.type==Type::Error)return{Error(q),{}};
        if(q.type!=Type::UserFound||q.fields.size()!=2||q.fields[0]!=user_id||
           !contracts::auth::wire::valid_lookup_display_name(q.fields[1])){
            DisconnectLocked();
            return{{false,"invalid user lookup response","invalid_response"},{}};
        }
        return{{true,"user found"},{q.fields[0],q.fields[1]}};
    }

    FriendRequestResult SendFriendRequest(std::string user_id)override{
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{{false,"not authenticated","invalid_session"},{}};
        if(!contracts::auth::wire::valid_lookup_user_id(user_id))
            return{{false,"invalid user ID","invalid_user_id"},{}};
        if(user_id==session_.user.user_id)
            return{{false,"cannot send a friend request to yourself","self_request"},{}};
        if(!Send({Type::SendFriendRequest,{session_.token,user_id}}))
            return{{false,"send failed"},{}};
        Packet reply;
        auto result=ReceiveFriendReplyLocked(reply,Type::FriendRequestSent);
        if(!result.success)return{std::move(result),{}};
        if(reply.fields.size()!=2||reply.fields[0]!=user_id)
            return{InvalidFriendResponseLocked(),{}};
        const auto& status=reply.fields[1];
        if(status!="created"&&status!="already_pending"&&status!="incoming_pending")
            return{InvalidFriendResponseLocked(),{}};
        return{{true,"friend request processed"},status};
    }

    IncomingFriendRequestsResult ListIncomingFriendRequests()override{
        std::lock_guard lock(mutex_);
        return ReadInboxLocked(false);
    }

    IncomingFriendRequestsResult ListPendingFriendRequests()override{
        std::lock_guard lock(mutex_);
        auto result=ReadInboxLocked(true);
        // The previous server knows only the read-only inbox. Never infer
        // a request ID from a timestamp or retry an action without one.
        if(!result.result.success&&result.result.code=="unsupported")return ReadInboxLocked(false);
        return result;
    }

    OperationResult DecideFriendRequest(std::string sender_id,std::int64_t request_id,bool accept)override{
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated","invalid_session"};
        if(!contracts::auth::wire::valid_lookup_user_id(sender_id)||
           sender_id==session_.user.user_id||request_id<=0)
            return{false,"invalid friend request","invalid_request"};
        const auto key=std::to_string(request_id);
        if(!Send({Type::DecideFriendRequest,{session_.token,sender_id,key,accept?"accept":"reject"}}))
            return{false,"send failed"};
        Packet reply;
        auto result=ReceiveFriendReplyLocked(reply,Type::FriendRequestDecided);
        if(!result.success)return result;
        if(reply.fields.size()!=3||reply.fields[0]!=sender_id||reply.fields[1]!=key||
           reply.fields[2]!=(accept?"accepted":"rejected"))return InvalidFriendResponseLocked();
        return{true,"friend request processed"};
    }

    OperationResult RemoveContact(std::string peer_id,std::int64_t relationship_id)override{
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated","invalid_session"};
        if(!contracts::auth::wire::valid_lookup_user_id(peer_id)||peer_id==session_.user.user_id||relationship_id<=0)
            return{false,"invalid contact","invalid_request"};
        const auto key=std::to_string(relationship_id);
        if(!Send({Type::RemoveContact,{session_.token,peer_id,key}}))return{false,"send failed"};
        Packet reply;
        auto result=ReceiveFriendReplyLocked(reply,Type::ContactRemoved);
        if(!result.success)return result;
        if(reply.fields.size()!=2||reply.fields[0]!=peer_id||reply.fields[1]!=key)
            return InvalidFriendResponseLocked();
        return{true,"contact removed"};
    }

    ContactsResult ListContacts(std::string_view after)override{
        std::lock_guard lock(mutex_);
        return ReadContactsLocked(after,false);
    }

    ContactsResult ListManagedContacts(std::string_view after)override{
        std::lock_guard lock(mutex_);
        auto page=ReadContactsLocked(after,true);
        // No relationship IDs on older servers. Never synthesize one or retry a removal.
        if(!page.result.success&&page.result.code=="unsupported")return ReadContactsLocked(after,false);
        return page;
    }

    ContactsResult ListCallContacts(std::string_view after)override{
        std::lock_guard lock(mutex_);
        auto page=ReadContactsLocked(after,true,true);
        if(!page.result.success&&page.result.code=="unsupported")page=ReadContactsLocked(after,true);
        if(!page.result.success&&page.result.code=="unsupported")page=ReadContactsLocked(after,false);
        return page;
    }

    ContactCallResult OpenContactCall(std::string peer_id,std::int64_t relationship_id)override{
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{{false,"not authenticated","invalid_session"}};
        if(!contracts::auth::wire::valid_lookup_user_id(peer_id)||peer_id==session_.user.user_id||relationship_id<=0)
            return{{false,"invalid contact","invalid_request"}};
        const auto key=std::to_string(relationship_id);
        if(!Send({Type::OpenContactCall,{session_.token,peer_id,key}}))return{{false,"send failed"}};
        Packet reply;
        auto result=ReceiveFriendReplyLocked(reply,Type::ContactCall);
        if(!result.success)return{std::move(result)};
        const auto& f=reply.fields;
        auto valid=[](std::string_view id){
            return id.size()==32&&id.find_first_not_of("0123456789abcdef")==std::string_view::npos;
        };
        if(f.size()!=5||f[0]!=peer_id||f[1]!=key||!valid(f[2])||!valid(f[3])||!valid(f[4])||
           f[2]==f[3]||f[2]==f[4]||f[3]==f[4])return{InvalidFriendResponseLocked()};
        return{{true,"contact room ready"},f[2],f[3],f[4]};
    }

private:
    ContactsResult ReadContactsLocked(std::string_view after,bool managed,bool with_calls=false){
        if(!AuthenticatedLocked())return{{false,"not authenticated","invalid_session"},{}};
        if(!after.empty()&&!contracts::auth::wire::valid_lookup_user_id(after))
            return{{false,"invalid contact cursor","invalid_request"},{}};
        if(!Send({with_calls?Type::ListCallContacts:managed?Type::ListManagedContacts:Type::ListContactPage,{session_.token,std::string(after)}}))return{{false,"send failed"},{}};
        Packet reply;
        auto result=ReceiveFriendReplyLocked(reply,with_calls?Type::CallContacts:managed?Type::ManagedContacts:Type::ContactPage);
        // A legacy list is only meaningful on the first page. Never silently restart a continuation.
        const bool legacy=!managed&&after.empty()&&!result.success&&result.code=="unsupported";
        if(legacy){
            if(!Send({Type::ListContacts,{session_.token}}))return{{false,"send failed"},{}};
            result=ReceiveFriendReplyLocked(reply,Type::Contacts);
        }
        if(!result.success)return{std::move(result),{}};
        const auto& fields=reply.fields;
        const std::size_t header=legacy?1:2, width=with_calls?4:managed?3:2;
        std::size_t count{};
        if(fields.size()<header||!ParseFriendNumber(fields[0],count)||count>100||fields.size()!=header+width*count)
            return{InvalidFriendResponseLocked(),{}};
        if(!legacy&&fields[1]!="0"&&(fields[1]!="1"||count!=100))
            return{InvalidFriendResponseLocked(),{}};
        std::vector<contracts::auth::PublicUserProfile> contacts;
        contacts.reserve(count);
        std::vector<std::string> directions;
        std::vector<std::int64_t> keys;
        std::unordered_set<std::int64_t> seen;
        for(std::size_t i=0;i<count;++i){
            const auto base=header+width*i;
            const auto& id=fields[base];
            const auto& name=fields[base+1];
            if(managed){
                std::int64_t key{};
                if(!ParseFriendNumber(fields[base+2],key)||key<=0||!seen.insert(key).second)
                    return{InvalidFriendResponseLocked(),{}};
                keys.push_back(key);
            }
            if(with_calls){
                const auto& direction=fields[base+3];
                if(direction!="none"&&direction!="incoming"&&direction!="outgoing")
                    return{InvalidFriendResponseLocked(),{}};
                directions.push_back(direction);
            }
            if(!contracts::auth::wire::valid_lookup_user_id(id)||id==session_.user.user_id||id<=after||
               !contracts::auth::wire::valid_lookup_display_name(name)||
               (!contacts.empty()&&contacts.back().user_id>=id))
                return{InvalidFriendResponseLocked(),{}};
            contacts.push_back({id,name});
        }
        return{{true,"contacts loaded"},std::move(contacts),!legacy&&fields[1]=="1",legacy&&count==100,std::move(keys),std::move(directions)};
    }

    IncomingFriendRequestsResult ReadInboxLocked(bool with_request_ids){
        if(!AuthenticatedLocked())return{{false,"not authenticated","invalid_session"},{}};
        if(!Send({with_request_ids?Type::ListPendingFriendRequests:Type::ListIncomingFriendRequests,{session_.token}}))
            return{{false,"send failed"},{}};
        Packet reply;
        auto result=ReceiveFriendReplyLocked(reply,with_request_ids?Type::PendingFriendRequests:Type::IncomingFriendRequests);
        if(!result.success)return{std::move(result),{}};
        const auto& fields=reply.fields;
        std::size_t count{};
        const std::size_t width=with_request_ids?4:3;
        if(fields.empty()||!ParseFriendNumber(fields[0],count)||count>100||fields.size()!=1+width*count)
            return{InvalidFriendResponseLocked(),{}};

        // Validate the entire snapshot before exposing any rows to the caller.
        std::vector<IncomingFriendRequest> requests;
        requests.reserve(count);
        std::unordered_set<std::string_view> senders;
        std::unordered_set<std::int64_t> request_ids;
        for(std::size_t i=0;i<count;++i){
            const auto base=1+width*i;
            const auto& id=fields[base];
            const auto& name=fields[base+1];
            std::int64_t created{};
            if(!contracts::auth::wire::valid_lookup_user_id(id)||id==session_.user.user_id||
               !senders.insert(id).second||!contracts::auth::wire::valid_lookup_display_name(name)||
               !ParseFriendNumber(fields[base+2],created)||created<=0)
                return{InvalidFriendResponseLocked(),{}};
            if(!requests.empty()){
                const auto& previous=requests.back();
                if(created>previous.created_at_epoch_seconds||
                   (created==previous.created_at_epoch_seconds&&id<=previous.sender.user_id))
                    return{InvalidFriendResponseLocked(),{}};
            }
            std::int64_t key{};
            if(with_request_ids&&(!ParseFriendNumber(fields[base+3],key)||key<=0||!request_ids.insert(key).second))
                return{InvalidFriendResponseLocked(),{}};
            requests.push_back({{id,name},created,key});
        }
        return{{true,"incoming friend requests loaded"},std::move(requests)};
    }

public:
    OperationResult GetProfile()override{
        std::lock_guard lock(mutex_);
        if(!running_||session_.token.empty())return{false,"not authenticated"};
        if(!Send({Type::GetProfile,{session_.token}}))return{false,"send failed"};
        Packet q;
        if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::ProfileOk||q.fields.size()!=6)return{false,"invalid profile response"};
        if(q.fields[0].empty()||q.fields[0]!=session_.user.user_id)return InvalidIdentityResponseLocked();
        session_.user.user_id=q.fields[0];
        session_.user.username=q.fields[1];
        session_.user.email=q.fields[2];
        session_.user.display_name=q.fields[3];
        session_.user.avatar_url=q.fields[4];
        session_.user.phone=q.fields[5];
        return{true,"profile loaded"};
    }

    OperationResult UpdateProfile(std::string username,std::string email,std::string display_name,std::string avatar_url)override{
        if(!valid_profile(username,email,display_name,avatar_url))return{false,"invalid profile data"};
        std::lock_guard lock(mutex_);
        if(!running_||session_.token.empty())return{false,"not authenticated"};
        if(!Send({Type::UpdateProfile,{session_.token,username,email,display_name,avatar_url}}))return{false,"send failed"};
        Packet q;
        if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::UpdateProfileOk||q.fields.size()!=6)return{false,"invalid profile update response"};
        if(q.fields[0].empty()||q.fields[0]!=session_.user.user_id)return InvalidIdentityResponseLocked();
        session_.user.user_id=q.fields[0];
        session_.user.username=q.fields[1];
        session_.user.email=q.fields[2];
        session_.user.display_name=q.fields[3];
        session_.user.avatar_url=q.fields[4];
        session_.user.phone=q.fields[5];
        return{true,"profile updated"};
    }

    OperationResult DeleteAccount()override{
        std::lock_guard lock(mutex_);
        if(!running_||session_.token.empty())return{false,"not authenticated"};
        if(!Send({Type::DeleteAccount,{session_.token}}))return{false,"send failed"};
        Packet q;
        if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::DeleteAccountOk)return{false,"invalid account deletion response"};
        session_={};security_={};sessions_.clear();events_.clear();
        pending_phone_verification_={};
        pending_phone_login_={};
        pending_phone_login_number_.clear();
        return{true,"account deleted"};
    }

    OperationResult RequestEmailVerification()override{
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated"};
        if(!Send({Type::RequestEmailVerification,{session_.token}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::EmailVerificationIssued||q.fields.size()!=2)return{false,"invalid email verification response"};
        return{true,"email verification token="+q.fields[0]+" expires="+q.fields[1]};
    }

    OperationResult VerifyEmail(std::string verification_token)override{
        if(verification_token.empty())return{false,"verification token is empty"};
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated"};
        if(!Send({Type::VerifyEmail,{session_.token,verification_token}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::EmailVerified)return{false,"invalid email verification response"};
        return{true,"email verified"};
    }

    OperationResult RequestPhoneVerification(std::string phone)override{
        if(phone.empty()||phone.size()>32)return{false,"invalid phone number"};
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated"};
        if(!Send({Type::RequestPhoneVerification,{session_.token,phone}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::PhoneVerificationIssued||q.fields.size()!=3)
            return{false,"invalid phone verification response"};
        std::int64_t expires_at=0;
        if(!ParseSessionExpiry(q.fields[2],expires_at))return InvalidPhoneChallengeExpiryLocked();
        pending_phone_verification_=PendingPhoneChallenge{q.fields[0],expires_at};
        return{true,"SMS verification code="+q.fields[1]+" challenge="+q.fields[0]+" expires="+q.fields[2]};
    }

    OperationResult VerifyPhone(std::string challenge_id,std::string code)override{
        if(challenge_id.empty()||code.empty())return{false,"invalid phone verification challenge"};
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated"};
        if(!Send({Type::VerifyPhone,{session_.token,challenge_id,code}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::PhoneVerified||q.fields.size()!=1)
            return{false,"invalid phone verification response"};
        pending_phone_verification_={};
        session_.user.phone=q.fields[0];
        security_.phone_verified=true;
        return{true,"phone verified"};
    }

    OperationResult RequestPhoneLoginCode(std::string phone)override{
        if(phone.empty()||phone.size()>32)return{false,"invalid phone number"};
        std::lock_guard lock(mutex_);
        if(!running_)return{false,"account service is not connected"};
        if(!Send({Type::RequestPhoneLoginCode,{phone}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::PhoneLoginCodeIssued||q.fields.size()!=3)
            return{false,"invalid SMS login response"};
        std::int64_t expires_at=0;
        if(!ParseSessionExpiry(q.fields[2],expires_at))return InvalidPhoneChallengeExpiryLocked();
        pending_phone_login_=PendingPhoneChallenge{q.fields[0],expires_at};
        pending_phone_login_number_=phone;
        return{true,"SMS login code="+q.fields[1]+" challenge="+q.fields[0]+" expires="+q.fields[2]};
    }

    OperationResult LoginWithPhoneCode(
        std::string challenge_id,
        std::string code,
        std::string device_id,
        std::string device_name,
        std::string mfa_code)override{
        if(challenge_id.empty()||code.empty())return{false,"invalid SMS login challenge"};
        std::lock_guard lock(mutex_);
        if(!running_)return{false,"account service is not connected"};
        if(device_id.empty())device_id="default-device";
        if(device_name.empty())device_name="LumaLive Client";
        if(!valid_text(device_id,128)||!valid_text(device_name,128))
            return{false,"invalid device information"};

        std::vector<std::string> fields{challenge_id,code,device_id,device_name};
        if(!mfa_code.empty())fields.push_back(mfa_code);
        if(!Send({Type::PhoneLogin,std::move(fields)}))return{false,"send failed"};

        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::LoginOk||q.fields.size()!=11)
            return{false,"invalid phone login response"};
        if(q.fields[5].empty())return InvalidIdentityResponseLocked();
        std::int64_t expires_at=0,refresh_expires_at=0;
        if(!ParseSessionExpiry(q.fields[9],expires_at)||!ParseSessionExpiry(q.fields[10],refresh_expires_at))
            return InvalidSessionExpiryLocked();

        const auto phone=pending_phone_login_number_;
        ClearSessionLocked();
        session_.token=q.fields[0];
        session_.refresh_token=q.fields[1];
        session_.session_id=q.fields[2];
        session_.device_id=q.fields[3];
        session_.device_name=q.fields[4];
        session_.user.user_id=q.fields[5];
        session_.user.username=q.fields[6];
        session_.user.email=q.fields[7];
        session_.user.display_name=q.fields[8];
        session_.user.avatar_url.clear();
        session_.user.phone=phone;
        session_.expires_at_epoch_seconds=expires_at;
        session_.refresh_expires_at_epoch_seconds=refresh_expires_at;
        pending_phone_login_={};
        return{true,"phone SMS login successful"};
    }

    OperationResult ChangePassword(std::string current_password,std::string new_password)override{
        if(current_password.size()<8||current_password.size()>128||new_password.size()<8||new_password.size()>128)
            return{false,"invalid password data"};
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated"};
        if(!Send({Type::ChangePasswordBegin,{session_.token}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        std::uint32_t current_iterations=0;
        if(!ValidPasswordChallenge(q,Type::ChangePasswordChallenge,current_iterations))return InvalidChallengeLocked();
        const auto current_verifier=pbkdf2_hmac_sha256(current_password,from_hex(q.fields[0]),current_iterations);
        const auto current_proof=hmac_sha256(current_verifier,from_hex(q.fields[1]));
        const auto new_verifier=pbkdf2_hmac_sha256(
            new_password,from_hex(q.fields[2]),luma::contracts::auth::crypto::kPasswordPbkdf2Iterations);
        if(!Send({Type::ChangePasswordFinish,{session_.token,hex(current_proof),hex(new_verifier)}}))return{false,"send failed"};
        if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::PasswordChanged)return{false,"invalid password change response"};
        session_={};security_={};sessions_.clear();events_.clear();
        pending_phone_verification_={};
        pending_phone_login_={};
        pending_phone_login_number_.clear();
        return{true,"password changed; all sessions signed out"};
    }

    OperationResult RequestPasswordReset(std::string identifier)override{
        if(identifier.empty()||identifier.size()>254)return{false,"invalid reset identifier"};
        std::lock_guard lock(mutex_);
        if(!running_)return{false,"account service is not connected"};
        if(!Send({Type::RequestPasswordReset,{identifier}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::PasswordResetIssued||q.fields.size()!=4)return{false,"invalid password reset response"};
        if(q.fields[0].empty()){
            return{true,"if the account exists, a reset message will be available through the configured delivery channel"};
        }
        return{true,"password reset token="+q.fields[0]+" expires="+q.fields[2]};
    }

    OperationResult ResetPassword(std::string reset_token,std::string new_password)override{
        if(reset_token.empty()||new_password.size()<8||new_password.size()>128)return{false,"invalid password reset data"};
        std::lock_guard lock(mutex_);
        if(!running_)return{false,"account service is not connected"};

        // The token may arrive by email or be entered after restarting the client.
        // Its validity belongs to the server; a fresh client salt needs no local challenge cache.
        const auto salt=luma::contracts::auth::crypto::random_bytes(16);
        const auto new_verifier=pbkdf2_hmac_sha256(
            new_password,salt,luma::contracts::auth::crypto::kPasswordPbkdf2Iterations);
        if(!Send({Type::ResetPassword,{reset_token,hex(salt),hex(new_verifier)}}))return{false,"send failed"};

        Packet q;
        if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::PasswordResetOk)return{false,"invalid password reset response"};

        session_={};
        security_={};
        sessions_.clear();
        events_.clear();
        pending_phone_verification_={};
        pending_phone_login_={};
        pending_phone_login_number_.clear();
        return{true,"password reset successful; all sessions signed out"};
    }

    OperationResult GetSecuritySummary()override{
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated"};
        if(!Send({Type::GetSecuritySummary,{session_.token}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::SecuritySummaryOk||q.fields.size()!=5)return{false,"invalid security summary"};
        security_.email_verified=q.fields[0]=="1";
        security_.phone_verified=q.fields[1]=="1";
        security_.mfa_enabled=q.fields[2]=="1";
        security_.failed_login_attempts=static_cast<std::uint32_t>(std::stoul(q.fields[3]));
        security_.active_session_count=static_cast<std::uint32_t>(std::stoul(q.fields[4]));
        return{true,"security summary loaded"};
    }

    contracts::auth::SecuritySummary Security()const override{
        std::lock_guard lock(mutex_);return security_;
    }

    OperationResult EnableMfa()override{
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated"};
        if(!Send({Type::EnableMfa,{session_.token}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::MfaEnabled||q.fields.size()!=3)return{false,"invalid MFA enable response"};
        security_.mfa_enabled=true;
        return{true,"MFA enabled; recovery codes="+q.fields[0]+"; TOTP secret="+q.fields[1]+"; otpauth="+q.fields[2]};
    }

    OperationResult DisableMfa(std::string recovery_code)override{
        if(recovery_code.empty())return{false,"recovery code is empty"};
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated"};
        if(!Send({Type::DisableMfa,{session_.token,recovery_code}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::MfaDisabled)return{false,"invalid MFA disable response"};
        security_.mfa_enabled=false;
        return{true,"MFA disabled"};
    }

    OperationResult GetSessions()override{
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated"};
        if(!Send({Type::GetSessions,{session_.token}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::SessionsOk||q.fields.empty())return{false,"invalid session list"};
        const auto count=static_cast<std::size_t>(std::stoul(q.fields[0]));
        if(q.fields.size()!=1+count*7)return{false,"invalid session list size"};
        sessions_.clear();
        for(std::size_t i=0;i<count;++i){
            const auto base=1+i*7;
            contracts::auth::DeviceSession s;
            s.session_id=q.fields[base];
            s.device_id=q.fields[base+1];
            s.device_name=q.fields[base+2];
            s.remote_address=q.fields[base+3];
            s.created_at_epoch_seconds=std::stoll(q.fields[base+4]);
            s.last_seen_epoch_seconds=std::stoll(q.fields[base+5]);
            s.current=q.fields[base+6]=="1";
            sessions_.push_back(std::move(s));
        }
        return{true,"sessions loaded"};
    }

    const std::vector<contracts::auth::DeviceSession>& Sessions()const override{return sessions_;}

    OperationResult RevokeSession(std::string session_id)override{
        if(session_id.empty())return{false,"session id is empty"};
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated"};
        if(!Send({Type::RevokeSession,{session_.token,session_id}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::SessionRevoked)return{false,"invalid session revoke response"};
        if(session_id==session_.session_id)ClearSessionLocked();
        return{true,"session revoked"};
    }

    OperationResult RevokeOtherSessions()override{
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated"};
        if(!Send({Type::RevokeOtherSessions,{session_.token}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::SessionsRevoked)return{false,"invalid session revoke response"};
        sessions_.clear();
        return{true,"other sessions revoked"};
    }

    OperationResult GetSecurityEvents()override{
        std::lock_guard lock(mutex_);
        if(!AuthenticatedLocked())return{false,"not authenticated"};
        if(!Send({Type::GetSecurityEvents,{session_.token}}))return{false,"send failed"};
        Packet q;if(!Recv(q))return{false,"receive failed"};
        if(q.type==Type::Error)return Error(q);
        if(q.type!=Type::SecurityEventsOk||q.fields.empty())return{false,"invalid security event list"};
        const auto count=static_cast<std::size_t>(std::stoul(q.fields[0]));
        if(q.fields.size()!=1+count*4)return{false,"invalid security event list size"};
        events_.clear();
        for(std::size_t i=0;i<count;++i){
            const auto base=1+i*4;
            contracts::auth::SecurityEvent e;
            e.event_id=q.fields[base];
            e.type=q.fields[base+1];
            e.detail=q.fields[base+2];
            e.created_at_epoch_seconds=std::stoll(q.fields[base+3]);
            events_.push_back(std::move(e));
        }
        return{true,"security events loaded"};
    }

    const std::vector<contracts::auth::SecurityEvent>& SecurityEvents()const override{return events_;}

    bool IsAuthenticated()const override{
        std::lock_guard lock(mutex_);
        return AuthenticatedLocked();
    }

    contracts::auth::AuthSession Session()const override{
        std::lock_guard lock(mutex_);return session_;
    }

    OperationResult Execute(std::string_view operation)override{
        if(operation.empty())return{false,"operation is empty"};
        return{true,std::string(operation)};
    }

private:
    static bool ParseSessionExpiry(std::string_view text,std::int64_t& result)noexcept{
        if(text.empty())return false;
        constexpr auto maximum=(std::numeric_limits<std::int64_t>::max)();
        std::int64_t value=0;
        for(char c:text){
            if(c<'0'||c>'9')return false;
            const auto digit=static_cast<std::int64_t>(c-'0');
            if(value>(maximum-digit)/10)return false;
            value=value*10+digit;
        }
        result=value;
        return true;
    }

    // Validate the complete challenge before any password work, including fields
    // consumed only after the first derivation. Keep generic crypto primitives unchanged.
    static bool ValidPasswordChallenge(const Packet& packet,Type expected,std::uint32_t& iterations){
        if(packet.type!=expected||packet.fields.size()!=(expected==Type::RegisterChallenge?3u:4u))return false;
        const auto valid_hex=[](std::string_view text,std::size_t bytes){
            if(text.size()!=bytes*2)return false;
            for(char c:text)if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')||(c>='A'&&c<='F')))return false;
            return true;
        };
        if(!valid_hex(packet.fields[0],16)||!valid_hex(packet.fields[1],32))return false;
        if(expected==Type::ChangePasswordChallenge&&!valid_hex(packet.fields[2],16))return false;
        if(expected==Type::LoginChallenge&&packet.fields[2]!="0"&&packet.fields[2]!="1")return false;
        const auto& text=packet.fields.back();
        if(text.empty()||text.size()>10)return false;
        constexpr auto maximum=luma::contracts::auth::crypto::kPasswordPbkdf2Iterations;
        iterations=0;
        for(char c:text){
            if(c<'0'||c>'9')return false;
            const auto digit=static_cast<std::uint32_t>(c-'0');
            if(iterations>(maximum-digit)/10)return false;
            iterations=iterations*10+digit;
        }
        return iterations!=0;
    }

    template<class Integer>
    static bool ParseFriendNumber(std::string_view text,Integer& value)noexcept{
        if(text.empty()||text.front()<'0'||text.front()>'9'||(text.size()>1&&text.front()=='0'))return false;
        const auto end=text.data()+text.size();
        const auto parsed=std::from_chars(text.data(),end,value);
        return parsed.ec==std::errc{}&&parsed.ptr==end;
    }

    OperationResult InvalidFriendResponseLocked(){
        DisconnectLocked();
        return{false,"invalid friend request response","invalid_response"};
    }

    OperationResult ReceiveFriendReplyLocked(Packet& reply,Type expected){
        bool malformed=false;
        if(!Recv(reply,&malformed)){
            if(malformed)return{false,"invalid friend request response","invalid_response"};
            return{false,"receive failed"};
        }
        if(reply.type==Type::Error){
            if(reply.fields.size()!=2||reply.fields[0].empty()||
               reply.fields[0].find('\0')!=std::string::npos||reply.fields[1].find('\0')!=std::string::npos)
                return InvalidFriendResponseLocked();
            return Error(reply);
        }
        if(reply.type!=expected)return InvalidFriendResponseLocked();
        return{true,{}};
    }

    OperationResult InvalidChallengeLocked(){
        DisconnectLocked();
        return{false,"invalid authentication challenge","invalid_challenge"};
    }

    OperationResult InvalidIdentityResponseLocked(){
        DisconnectLocked();
        return{false,"invalid account identity response","invalid_response"};
    }

    OperationResult InvalidSessionExpiryLocked(){
        DisconnectLocked();
        return{false,"invalid session expiry response","invalid_response"};
    }

    OperationResult InvalidPhoneChallengeExpiryLocked(){
        DisconnectLocked();
        return{false,"invalid phone challenge expiry response","invalid_response"};
    }

    void ClearSessionLocked(){
        session_={};
        security_={};
        sessions_.clear();
        events_.clear();
        pending_phone_verification_={};
        pending_phone_login_={};
        pending_phone_login_number_.clear();
    }

    bool DisconnectLocked(){
        if(socket_!=kInvalidSocket){
#ifdef _WIN32
            ::shutdown(socket_,SD_BOTH);tls_.reset();
#else
            ::shutdown(socket_,SHUT_RDWR);
#endif
            close_socket(socket_);socket_=kInvalidSocket;
        }
        running_=false;
        ClearSessionLocked();
        return false;
    }

    static bool valid_text(const std::string& value,std::size_t max){
        if(value.empty()||value.size()>max)return false;
        return luma::contracts::auth::wire::valid_field(value);
    }

    static bool valid_email(const std::string& value){
        if(value.size()<3||value.size()>254||!valid_text(value,254))return false;
        const auto at=value.find('@');
        return at!=std::string::npos&&at>0&&at+1<value.size()&&value.find('@',at+1)==std::string::npos;
    }

    static bool valid_username(const std::string& value){
        if(value.size()<3||value.size()>32||!valid_text(value,32))return false;
        for(char c:value)if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-'))return false;
        return true;
    }

    static bool valid_profile(const std::string& u,const std::string& e,const std::string& d,const std::string& a){
        return valid_username(u)&&valid_email(e)&&valid_text(d,64)&&a.size()<=2048&&luma::contracts::auth::wire::valid_field(a);
    }

    static bool valid_register(const std::string&u,const std::string&e,const std::string&d,const std::string&p){
        return valid_username(u)&&valid_email(e)&&valid_text(d,64)&&p.size()>=8&&p.size()<=128;
    }

    bool AuthenticatedLocked()const{
        return running_.load()&&!session_.token.empty()&&session_.expires_at_epoch_seconds>
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    bool Send(const Packet&p){
        const auto deadline=IoClock::now()+kIoTimeout;
        auto msg=luma::contracts::auth::wire::encode(p);
        std::size_t off=0;
        while(off<msg.size()){
            if(IoClock::now()>=deadline)return DisconnectLocked();
#ifdef MSG_NOSIGNAL
            constexpr int flags=MSG_NOSIGNAL;
#else
            constexpr int flags=0;
#endif
#ifdef _WIN32
            const int n=tls_?tls_->Write(msg.data()+off,static_cast<int>(msg.size()-off),deadline):
                ::send(socket_,msg.data()+off,static_cast<int>(msg.size()-off),flags);
            if(tls_&&n<=0)return DisconnectLocked();
#else
            const int n=::send(socket_,msg.data()+off,static_cast<int>(msg.size()-off),flags);
#endif
            if(n<0){
                const auto error=SocketError();
                if(Interrupted(error))continue;
                if(WouldBlock(error)&&WaitReady(socket_,true,deadline))continue;
                return DisconnectLocked();
            }
            if(n==0)return DisconnectLocked();
            off+=static_cast<std::size_t>(n);
        }
        return true;
    }

    bool Recv(Packet&out,bool* malformed=nullptr){
        const auto invalid_frame=[&]{
            if(malformed)*malformed=true;
            return DisconnectLocked();
        };
        const auto deadline=IoClock::now()+kIoTimeout;
        std::string line;char c=0;
        while(true){
            if(IoClock::now()>=deadline)return DisconnectLocked();
#ifdef _WIN32
            const int n=tls_?tls_->Read(&c,1,deadline) : ::recv(socket_,&c,1,0);
            if(tls_&&n<=0)return DisconnectLocked();
#else
            const int n=::recv(socket_,&c,1,0);
#endif
            if(n<0){
                const auto error=SocketError();
                if(Interrupted(error))continue;
                if(WouldBlock(error)&&WaitReady(socket_,false,deadline))continue;
                return DisconnectLocked();
            }
            if(n==0)return DisconnectLocked();
            if(c=='\n')break;
            line.push_back(c);
            if(line.size()>64*1024)return invalid_frame();
        }
        try{out=luma::contracts::auth::wire::decode_line(line);return true;}catch(...){return invalid_frame();}
    }

    OperationResult Error(const Packet&p){
        if(!p.fields.empty()){
            if(p.fields[0]=="invalid_session"||p.fields[0]=="invalid_refresh_token")ClearSessionLocked();
            else if(p.fields[0]=="access_token_expired")session_.expires_at_epoch_seconds=0;
        }
        return p.fields.size()>=2?OperationResult{false,p.fields[1],p.fields[0]}:OperationResult{false,"authentication server error"};
    }

    std::string host_{"127.0.0.1"};
    std::uint16_t port_{9100};
    std::atomic<bool>running_{false};
    Socket socket_{kInvalidSocket};
#ifdef _WIN32
    std::unique_ptr<luma::auth::tls::Channel> tls_;
#endif
    mutable std::mutex mutex_;
    contracts::auth::AuthSession session_;
    contracts::auth::SecuritySummary security_;
    struct PendingPhoneChallenge{
        std::string challenge_id;
        std::int64_t expires_at{0};
    };
    std::vector<contracts::auth::DeviceSession> sessions_;
    std::vector<contracts::auth::SecurityEvent> events_;
    PendingPhoneChallenge pending_phone_verification_;
    PendingPhoneChallenge pending_phone_login_;
    std::string pending_phone_login_number_;
};

std::unique_ptr<IAccountService>CreateAccountService(){return std::make_unique<AccountService>();}

}
