#include "IAccountService.hpp"
#include "contracts/auth/AuthWire.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <iostream>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
using Socket=SOCKET;
constexpr Socket kInvalidSocket=INVALID_SOCKET;
void CloseSocket(Socket socket){::closesocket(socket);}
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>
using Socket=int;
constexpr Socket kInvalidSocket=-1;
void CloseSocket(Socket socket){::close(socket);}
#endif

namespace {
using luma::contracts::auth::wire::Packet;
using luma::contracts::auth::wire::Type;

Socket Listen(std::uint16_t& port,bool accepting=true){
    const Socket listener=::socket(AF_INET,SOCK_STREAM,0);
    assert(listener!=kInvalidSocket);
    sockaddr_in address{};
    address.sin_family=AF_INET;
    address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    address.sin_port=0;
    assert(::bind(listener,reinterpret_cast<sockaddr*>(&address),sizeof(address))==0);
    if(accepting)assert(::listen(listener,1)==0);
#ifdef _WIN32
    int address_length=sizeof(address);
#else
    socklen_t address_length=sizeof(address);
#endif
    assert(::getsockname(listener,reinterpret_cast<sockaddr*>(&address),&address_length)==0);
    port=ntohs(address.sin_port);
    return listener;
}

Packet Receive(Socket peer){
    std::string line;char c=0;
    while(true){assert(::recv(peer,&c,1,0)==1);if(c=='\n')break;line.push_back(c);assert(line.size()<4096);}
    return luma::contracts::auth::wire::decode_line(line);
}
int SendBytes(Socket peer,const char* bytes,int length){
#ifdef MSG_NOSIGNAL
    return static_cast<int>(::send(peer,bytes,length,MSG_NOSIGNAL));
#else
    return static_cast<int>(::send(peer,bytes,length,0));
#endif
}
void SendRaw(Socket peer,std::string_view bytes){
    std::size_t offset=0;
    while(offset<bytes.size()){
        const auto sent=SendBytes(peer,bytes.data()+offset,static_cast<int>(bytes.size()-offset));
        assert(sent>0);offset+=static_cast<std::size_t>(sent);
    }
}
void Send(Socket peer,const Packet& packet){SendRaw(peer,luma::contracts::auth::wire::encode(packet));}
Packet Challenge(Type type){
    if(type==Type::RegisterChallenge)return{type,{std::string(32,'a'),std::string(64,'b'),"600000"}};
    return{type,{std::string(32,'a'),std::string(64,'b'),type==Type::LoginChallenge?"0":std::string(32,'c'),"600000"}};
}
Packet LoggedIn(){
    const auto future=std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count()+3600;
    return{Type::LoginOk,{"fixture-access","fixture-refresh","fixture-session","fixture-device","Fixture",
        "fixture-user","fixture.user","fixture@example.com","Fixture",std::to_string(future),std::to_string(future)}};
}

bool IdentityResponseCase(Type operation,const std::string& identity,bool expected_success){
    std::uint16_t port=0;const auto listener=Listen(port);
    std::thread server([&]{
        const auto peer=::accept(listener,nullptr,nullptr);assert(peer!=kInvalidSocket);
        assert(Receive(peer).type==Type::LoginBegin);
        auto challenge=Challenge(Type::LoginChallenge);challenge.fields.back()="1";Send(peer,challenge);
        assert(Receive(peer).type==Type::LoginProof);Send(peer,LoggedIn());
        assert(Receive(peer).type==operation);
        if(operation==Type::LoginBegin){
            Send(peer,challenge);assert(Receive(peer).type==Type::LoginProof);
        }
        auto reply=LoggedIn();reply.fields[5]=identity;
        if(operation==Type::RefreshSession)reply.type=Type::RefreshSessionOk;
        if(operation==Type::ValidateSession)reply.fields[1].clear();
        if(operation==Type::GetProfile||operation==Type::UpdateProfile)
            reply={operation==Type::GetProfile?Type::ProfileOk:Type::UpdateProfileOk,
                {identity,"fixture.user","fixture@example.com","Loaded profile","",""}};
        Send(peer,reply);
        char next=0;assert(::recv(peer,&next,1,0)==0);CloseSocket(peer);
    });
    auto service=luma::client::account::CreateAccountService();
    assert(service->Connect("127.0.0.1",port).success);
    assert(service->Login("fixture.user","fixture password").success);
    assert(service->IsAuthenticated()&&service->Session().user.user_id=="fixture-user");
    luma::client::account::OperationResult result;
    bool threw=false;
    try{
        switch(operation){
        case Type::LoginBegin:result=service->Login("fixture.user","fixture password");break;
        case Type::PhoneLogin:result=service->LoginWithPhoneCode("fixture-challenge","123456");break;
        case Type::ValidateSession:result=service->ValidateSession();break;
        case Type::RefreshSession:result=service->RefreshSession();break;
        case Type::GetProfile:result=service->GetProfile();break;
        case Type::UpdateProfile:result=service->UpdateProfile("fixture.user","fixture@example.com","Loaded profile","");break;
        default:assert(false);
        }
    }catch(...){threw=true;}
    const auto snapshot=service->Session();
    const bool running=service->IsRunning(),authenticated=service->IsAuthenticated();
    const bool passed=!threw&&(expected_success
        ? result.success&&running&&authenticated&&snapshot.user.user_id==identity&&
            !snapshot.token.empty()&&!snapshot.refresh_token.empty()
        : !result.success&&!running&&!authenticated&&snapshot.token.empty()&&
            snapshot.refresh_token.empty()&&snapshot.user.user_id.empty()&&snapshot.user.username.empty()&&
            snapshot.user.display_name.empty()&&service->Sessions().empty()&&service->SecurityEvents().empty());
    std::cout<<"identity operation="<<static_cast<unsigned>(operation)<<" returned_id='"<<identity
        <<"' success="<<result.success<<" running="<<running<<" authenticated="<<authenticated
        <<" snapshot_id='"<<snapshot.user.user_id<<"' token_retained="<<!snapshot.token.empty()
        <<" threw="<<threw<<" "<<(passed?"PASS":"FAIL")<<'\n';
    assert(service->Stop().success);
    server.join();CloseSocket(listener);
    return passed;
}

bool IdentityResponseCases(){
    bool passed=true;
    for(const auto operation:{Type::LoginBegin,Type::PhoneLogin,Type::ValidateSession,
            Type::RefreshSession,Type::GetProfile,Type::UpdateProfile}){
        passed=IdentityResponseCase(operation,"fixture-user",true)&&passed;
        passed=IdentityResponseCase(operation,"",false)&&passed;
        // A fresh login may switch users; an existing session/profile cannot.
        const bool fresh_login=operation==Type::LoginBegin||operation==Type::PhoneLogin;
        passed=IdentityResponseCase(operation,"another-opaque-user",fresh_login)&&passed;
    }
    return passed;
}

using ExpiryClock=std::chrono::steady_clock;

// These peers use real loopback TCP, not TLS. No assertion is used for an expiry
// verdict: the old throwing parser must report every red case without a dialog.
bool ExpiryReady(Socket socket,bool writing,ExpiryClock::time_point deadline){
    const auto remaining=std::chrono::duration_cast<std::chrono::microseconds>(deadline-ExpiryClock::now());
    if(remaining.count()<=0)return false;
    timeval timeout{};timeout.tv_sec=static_cast<long>(remaining.count()/1000000);
    timeout.tv_usec=static_cast<long>(remaining.count()%1000000);
    fd_set ready;FD_ZERO(&ready);FD_SET(socket,&ready);
#ifdef _WIN32
    return ::select(0,writing?nullptr:&ready,writing?&ready:nullptr,nullptr,&timeout)>0;
#else
    return ::select(socket+1,writing?nullptr:&ready,writing?&ready:nullptr,nullptr,&timeout)>0;
#endif
}

void ExpiryRequire(bool condition){
    if(!condition)throw std::runtime_error("expiry fixture protocol failure");
}

Packet ExpiryReceive(Socket peer,ExpiryClock::time_point deadline){
    std::string line;char c=0;
    while(true){
        ExpiryRequire(ExpiryReady(peer,false,deadline));
        ExpiryRequire(::recv(peer,&c,1,0)==1);
        if(c=='\n')break;
        line.push_back(c);ExpiryRequire(line.size()<4096);
    }
    return luma::contracts::auth::wire::decode_line(line);
}

void ExpirySend(Socket peer,const Packet& packet,ExpiryClock::time_point deadline){
    const auto bytes=luma::contracts::auth::wire::encode(packet);
    std::size_t offset=0;
    while(offset<bytes.size()){
        ExpiryRequire(ExpiryReady(peer,true,deadline));
        const auto sent=SendBytes(peer,bytes.data()+offset,static_cast<int>(bytes.size()-offset));
        ExpiryRequire(sent>0);offset+=static_cast<std::size_t>(sent);
    }
}

const char* ExpiryOperationName(Type operation){
    switch(operation){
    case Type::LoginBegin:return "LoginBegin";
    case Type::PhoneLogin:return "PhoneLogin";
    case Type::ValidateSession:return "ValidateSession";
    case Type::RefreshSession:return "RefreshSession";
    case Type::RequestPhoneVerification:return "RequestPhoneVerification";
    case Type::RequestPhoneLoginCode:return "RequestPhoneLoginCode";
    default:return "unknown";
    }
}

std::string ExpiryHex(std::string_view value){
    constexpr char digits[]="0123456789abcdef";
    std::string hex;
    for(unsigned char c:value){hex.push_back(digits[c>>4]);hex.push_back(digits[c&15]);}
    return hex.empty()?"-":hex;
}

struct ExpiryInput {
    const char* name;
    std::string value;
    bool valid;
    std::int64_t parsed;
};

bool SameSession(const luma::contracts::auth::AuthSession& a,const luma::contracts::auth::AuthSession& b){
    return a.token==b.token&&a.refresh_token==b.refresh_token&&a.session_id==b.session_id&&
        a.device_id==b.device_id&&a.device_name==b.device_name&&a.user.user_id==b.user.user_id&&
        a.user.username==b.user.username&&a.user.email==b.user.email&&a.user.display_name==b.user.display_name&&
        a.user.avatar_url==b.user.avatar_url&&a.user.phone==b.user.phone&&
        a.expires_at_epoch_seconds==b.expires_at_epoch_seconds&&
        a.refresh_expires_at_epoch_seconds==b.refresh_expires_at_epoch_seconds;
}

bool ExpiryResponseCase(Type operation,std::size_t field,const ExpiryInput& input){
    constexpr std::int64_t future=4102444800LL;
    const bool phone_verification=operation==Type::RequestPhoneVerification;
    const bool phone_request=phone_verification||operation==Type::RequestPhoneLoginCode;
    const std::string old_phone="+15555550101",new_phone="+15555550102";
    std::uint16_t port=0;const auto listener=Listen(port);
    const bool fresh_login=operation==Type::LoginBegin||operation==Type::PhoneLogin;
    const std::string expected_id=fresh_login?"another-opaque-user":"fixture-user";
    bool server_ok=false;
    std::thread server([&]{
        Socket peer=kInvalidSocket;
        try{
            // The entire synthetic peer has a deadline, including accept and EOF.
            const auto deadline=ExpiryClock::now()+std::chrono::seconds(5);
            ExpiryRequire(ExpiryReady(listener,false,deadline));
            peer=::accept(listener,nullptr,nullptr);ExpiryRequire(peer!=kInvalidSocket);
#ifdef _WIN32
            u_long enabled=1;ExpiryRequire(::ioctlsocket(peer,FIONBIO,&enabled)==0);
#else
            const auto flags=::fcntl(peer,F_GETFL,0);
            ExpiryRequire(flags>=0&&::fcntl(peer,F_SETFL,flags|O_NONBLOCK)==0);
#endif
            auto challenge=Challenge(Type::LoginChallenge);challenge.fields.back()="1";
            ExpiryRequire(ExpiryReceive(peer,deadline).type==Type::LoginBegin);
            ExpirySend(peer,challenge,deadline);
            ExpiryRequire(ExpiryReceive(peer,deadline).type==Type::LoginProof);
            ExpirySend(peer,LoggedIn(),deadline);
            const auto request=ExpiryReceive(peer,deadline);
            ExpiryRequire(request.type==operation);
            if(phone_request){
                const auto issued=phone_verification?Type::PhoneVerificationIssued:Type::PhoneLoginCodeIssued;
                ExpiryRequire(!request.fields.empty()&&request.fields.back()==old_phone);
                ExpirySend(peer,{issued,{"old-phone-challenge","123456",std::to_string(future)}},deadline);
                const auto next=ExpiryReceive(peer,deadline);
                ExpiryRequire(next.type==operation&&!next.fields.empty()&&next.fields.back()==new_phone);
                ExpirySend(peer,{issued,{"new-phone-challenge","654321",input.value}},deadline);
                if(input.valid){
                    // This synthetic acceptance tests client flow, not server expiry policy.
                    const auto followup=ExpiryReceive(peer,deadline);
                    const auto offset=phone_verification?1u:0u;
                    ExpiryRequire(followup.type==(phone_verification?Type::VerifyPhone:Type::PhoneLogin)&&
                        followup.fields.size()>offset+1&&followup.fields[offset]=="new-phone-challenge"&&
                        followup.fields[offset+1]=="654321");
                    ExpirySend(peer,phone_verification?Packet{Type::PhoneVerified,{new_phone}}:LoggedIn(),deadline);
                }
            }else{
                if(operation==Type::LoginBegin){
                    ExpirySend(peer,challenge,deadline);
                    ExpiryRequire(ExpiryReceive(peer,deadline).type==Type::LoginProof);
                }
                auto reply=LoggedIn();
                reply.fields[0]="expiry-reply-access";
                reply.fields[1]=operation==Type::ValidateSession?"":"expiry-reply-refresh";
                reply.fields[5]=expected_id;
                reply.fields[9]=reply.fields[10]=std::to_string(future);
                reply.fields[field]=input.value;
                if(operation==Type::RefreshSession)reply.type=Type::RefreshSessionOk;
                ExpirySend(peer,reply,deadline);
            }
            char next=0;
            ExpiryRequire(ExpiryReady(peer,false,deadline));
            ExpiryRequire(::recv(peer,&next,1,0)==0);
            server_ok=true;
        }catch(...){server_ok=false;}
        if(peer!=kInvalidSocket)CloseSocket(peer);
    });
    auto service=luma::client::account::CreateAccountService();
    luma::client::account::OperationResult result;
    bool seeded=false,threw=false,challenge_seeded=false;
    luma::contracts::auth::AuthSession seed;
    try{
        seeded=service->Connect("127.0.0.1",port).success&&
            service->Login("fixture.user","fixture password").success&&service->IsAuthenticated();
        seed=service->Session();
        seeded=seeded&&seed.user.user_id=="fixture-user"&&seed.token=="fixture-access"&&
            seed.refresh_token=="fixture-refresh"&&seed.expires_at_epoch_seconds>0&&
            seed.refresh_expires_at_epoch_seconds>0;
        if(seeded&&phone_request){
            challenge_seeded=(phone_verification?service->RequestPhoneVerification(old_phone):
                service->RequestPhoneLoginCode(old_phone)).success;
            seeded=challenge_seeded&&SameSession(seed,service->Session());
        }
        if(seeded){
            switch(operation){
            case Type::LoginBegin:result=service->Login("fixture.user","fixture password");break;
            case Type::PhoneLogin:result=service->LoginWithPhoneCode("fixture-challenge","123456");break;
            case Type::ValidateSession:result=service->ValidateSession();break;
            case Type::RefreshSession:result=service->RefreshSession();break;
            case Type::RequestPhoneVerification:result=service->RequestPhoneVerification(new_phone);break;
            case Type::RequestPhoneLoginCode:result=service->RequestPhoneLoginCode(new_phone);break;
            default:ExpiryRequire(false);
            }
        }
    }catch(...){threw=true;}
    // Capture the observable result before Stop can mask partial writes or cleanup failures.
    const auto snapshot=service->Session();
    const auto security=service->Security();
    const bool running=service->IsRunning(),authenticated=service->IsAuthenticated();
    const bool user_empty=snapshot.user.user_id.empty()&&snapshot.user.username.empty()&&
        snapshot.user.email.empty()&&snapshot.user.display_name.empty()&&
        snapshot.user.avatar_url.empty()&&snapshot.user.phone.empty();
    const bool all_cleared=snapshot.token.empty()&&snapshot.refresh_token.empty()&&
        snapshot.session_id.empty()&&snapshot.device_id.empty()&&snapshot.device_name.empty()&&
        user_empty&&snapshot.expires_at_epoch_seconds==0&&snapshot.refresh_expires_at_epoch_seconds==0&&
        !security.email_verified&&!security.phone_verified&&!security.mfa_enabled&&
        security.failed_login_attempts==0&&security.active_session_count==0&&
        service->Sessions().empty()&&service->SecurityEvents().empty();
    const auto expected_expiry=phone_request?seed.expires_at_epoch_seconds:(field==9?input.parsed:future);
    const auto expected_refresh_expiry=phone_request?seed.refresh_expires_at_epoch_seconds:(field==10?input.parsed:future);
    const auto now=std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const bool expected_auth=input.valid&&expected_expiry>now;
    const bool session_unchanged=SameSession(seed,snapshot);
    const bool state_ok=input.valid
        ? result.success&&running&&authenticated==expected_auth&&snapshot.user.user_id==expected_id&&
            (phone_request?session_unchanged:(snapshot.token=="expiry-reply-access"&&
            snapshot.refresh_token==(operation==Type::ValidateSession?"fixture-refresh":"expiry-reply-refresh")))&&
            snapshot.expires_at_epoch_seconds==expected_expiry&&
            snapshot.refresh_expires_at_epoch_seconds==expected_refresh_expiry
        : !result.success&&result.code=="invalid_response"&&!running&&!authenticated&&all_cleared;
    // Follow-up behavior observes the public phone result, not private pending fields.
    bool followup_success=false,phone_matches=false,followup_threw=false;
    if(phone_request&&input.valid&&result.success&&!threw){
        try{
            followup_success=(phone_verification?service->VerifyPhone("new-phone-challenge","654321"):
                service->LoginWithPhoneCode("new-phone-challenge","654321")).success;
            phone_matches=service->Session().user.phone==new_phone;
            followup_success=followup_success&&service->IsRunning()&&service->IsAuthenticated()&&
                (!phone_verification||service->Security().phone_verified);
        }catch(...){followup_threw=true;}
    }
    bool stopped=false;
    try{stopped=service->Stop().success;}catch(...){stopped=false;}
    server.join();CloseSocket(listener);
    const bool passed=seeded&&!threw&&state_ok&&stopped&&server_ok&&!followup_threw&&
        (!phone_request||!input.valid||(followup_success&&phone_matches));
    std::cout<<(phone_request?"phone_expiry":"expiry")<<" operation="<<ExpiryOperationName(operation)
        <<" field="<<field<<" case="<<input.name
        <<" value_hex="<<ExpiryHex(input.value)<<" expected_success="<<input.valid
        <<" threw="<<threw<<" success="<<result.success<<" running="<<running<<" auth="<<authenticated
        <<" token="<<!snapshot.token.empty()<<" refresh_token="<<!snapshot.refresh_token.empty()
        <<" id_present="<<!snapshot.user.user_id.empty()<<" id_expected="<<(snapshot.user.user_id==expected_id)
        <<" snapshot_id="<<(snapshot.user.user_id.empty()?"-":snapshot.user.user_id)
        <<" user_empty="<<user_empty<<" expiry="<<snapshot.expires_at_epoch_seconds
        <<" refresh_expiry="<<snapshot.refresh_expires_at_epoch_seconds
        <<" expected_expiry="<<(input.valid?expected_expiry:0)
        <<" expected_refresh_expiry="<<(input.valid?expected_refresh_expiry:0)
        <<" expected_auth="<<expected_auth<<" all_cleared="<<all_cleared
        <<" error_code="<<(result.code.empty()?"-":result.code)
        <<" seeded="<<seeded<<" auxiliary_caches_seeded=0 server_ok="<<server_ok;
    if(phone_request)std::cout<<" challenge_seeded="<<challenge_seeded<<" session_unchanged="<<session_unchanged
        <<" seed_expiry="<<seed.expires_at_epoch_seconds<<" seed_refresh_expiry="<<seed.refresh_expires_at_epoch_seconds
        <<" followup_success="<<followup_success<<" followup_threw="<<followup_threw
        <<" phone_matches="<<phone_matches<<" pending_observable=0";
    std::cout<<" stopped="<<stopped<<" status="<<(passed?"PASS":"FAIL")<<std::endl;
    return passed;
}

const std::vector<ExpiryInput>& ExpiryInputs(){
    constexpr std::int64_t future=4102444800LL;
    static const std::vector<ExpiryInput> inputs{
        {"empty","",false,0}, {"alpha","abc",false,0},
        {"overflow","9223372036854775808",false,0},
        {"trailing_junk","4102444800x",false,0}, {"leading_space"," 4102444800",false,0},
        {"plus","+4102444800",false,0}, {"minus","-1",false,0},
        {"trailing_space","4102444800 ",false,0}, {"non_ascii","\xEF\xBC\x91",false,0},
        {"future","4102444800",true,future}, {"leading_zero","0004102444800",true,future},
        {"long_leading_zero",std::string(64,'0')+"4102444800",true,future},
        {"zero","0",true,0}, {"past","1",true,1},
        {"int64_max","9223372036854775807",true,(std::numeric_limits<std::int64_t>::max)()}
    };
    return inputs;
}

bool ExpiryResponseCases(){
    bool passed=true;std::size_t cases=0,failures=0;
    for(const auto operation:{Type::LoginBegin,Type::PhoneLogin,Type::ValidateSession,Type::RefreshSession}){
        for(const auto field:{9u,10u}){
            for(const auto& input:ExpiryInputs()){
                const bool result=ExpiryResponseCase(operation,field,input);
                ++cases;if(!result)++failures;
                passed=result&&passed;
            }
        }
    }
    std::cout<<"expiry_summary cases="<<cases<<" failures="<<failures
        <<" status="<<(passed?"PASS":"FAIL")<<std::endl;
    return passed;
}

bool PhoneExpiryResponseCases(){
    std::size_t cases=0,failures=0;
    for(const auto operation:{Type::RequestPhoneVerification,Type::RequestPhoneLoginCode}){
        for(const auto& input:ExpiryInputs()){
            if(!ExpiryResponseCase(operation,2,input))++failures;
            ++cases;
        }
    }
    std::cout<<"phone_expiry_summary cases="<<cases<<" failures="<<failures
        <<" status="<<(failures==0?"PASS":"FAIL")<<std::endl;
    return failures==0;
}

void RejectChallenge(Type operation,const Packet& malformed){
    std::uint16_t port=0;const auto listener=Listen(port);
    std::thread server([&]{
        const auto peer=::accept(listener,nullptr,nullptr);assert(peer!=kInvalidSocket);
        // Seed a session for every case, so rejection must clear a previously logged-in identity.
        assert(Receive(peer).type==Type::LoginBegin);
        auto login=Challenge(Type::LoginChallenge);login.fields.back()="1";Send(peer,login);
        assert(Receive(peer).type==Type::LoginProof);
        Send(peer,LoggedIn());
        const auto begin=Receive(peer).type;
        assert(begin==(operation==Type::RegisterChallenge?Type::RegisterBegin:
            operation==Type::LoginChallenge?Type::LoginBegin:Type::ChangePasswordBegin));
        Send(peer,malformed);
        char next=0;
        // Invalid parameters must close the connection without sending a proof or verifier.
        assert(::recv(peer,&next,1,0)==0);
        CloseSocket(peer);
    });
    auto service=luma::client::account::CreateAccountService();
    assert(service->Connect("127.0.0.1",port).success);
    assert(service->Login("fixture.user","fixture password").success);
    assert(service->IsAuthenticated());
    luma::client::account::OperationResult result;
    try{
        if(operation==Type::RegisterChallenge)result=service->Register("new.user","new@example.com","New User","fixture password");
        else if(operation==Type::LoginChallenge)result=service->Login("fixture.user","fixture password");
        else result=service->ChangePassword("fixture password","changed password");
    }catch(...){assert(false&&"malformed challenge escaped the account service");}
    assert(!result.success&&result.code=="invalid_challenge");
    assert(!service->IsRunning()&&!service->IsAuthenticated());
    assert(service->Session().token.empty()&&service->Session().refresh_token.empty()&&service->Session().user.user_id.empty());
    assert(service->Sessions().empty()&&service->SecurityEvents().empty());
    assert(service->Stop().success);
    server.join();CloseSocket(listener);
}

void ChallengeCases(){
    for(const auto type:{Type::RegisterChallenge,Type::LoginChallenge,Type::ChangePasswordChallenge}){
        for(const auto* iterations:{"","abc","0","-1","+1"," 1","1x","600001","4294967295","4294967296","999999999999999999999"}){
            auto packet=Challenge(type);packet.fields.back()=iterations;RejectChallenge(type,packet);
        }
        for(std::size_t field=0;field<(type==Type::ChangePasswordChallenge?3u:2u);++field){
            const auto length=field==1?64u:32u;
            for(const auto& value:std::vector<std::string>{"",std::string(length-2,'a'),std::string(length+2,'a'),
                std::string(length-1,'a'),std::string(length-1,'a')+"z"}){
                auto packet=Challenge(type);packet.fields[field]=value;RejectChallenge(type,packet);
            }
        }
        auto short_packet=Challenge(type);short_packet.fields.pop_back();RejectChallenge(type,short_packet);
        auto wrong_type=Challenge(type);wrong_type.type=Type::Pong;RejectChallenge(type,wrong_type);
    }
    for(const auto* flag:{"","2","false"}){auto packet=Challenge(Type::LoginChallenge);packet.fields[2]=flag;RejectChallenge(Type::LoginChallenge,packet);}
}

void ChallengeWatchdog(){
    // A regressed huge iteration count cannot be interrupted by closing its socket.
    // Bound malformed cases independently of the transport timeout regressions below.
#ifdef _WIN32
    wchar_t executable[32768]{};const auto length=GetModuleFileNameW(nullptr,executable,32768);
    assert(length>0&&length<32768);
    std::wstring command=L"\""+std::wstring(executable)+L"\" --challenge-worker";
    STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION child{};
    assert(CreateProcessW(executable,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child));
    CloseHandle(child.hThread);
    const auto waited=WaitForSingleObject(child.hProcess,10000);
    if(waited!=WAIT_OBJECT_0){TerminateProcess(child.hProcess,1);WaitForSingleObject(child.hProcess,1000);}
    DWORD code=1;GetExitCodeProcess(child.hProcess,&code);CloseHandle(child.hProcess);
    assert(waited==WAIT_OBJECT_0&&code==0);
#else
    const auto child=fork();assert(child>=0);
    if(child==0){ChallengeCases();_exit(0);}
    int status=0;bool finished=false;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(std::chrono::steady_clock::now()<deadline){
        if(waitpid(child,&status,WNOHANG)==child){finished=true;break;}
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if(!finished){kill(child,SIGKILL);waitpid(child,&status,0);}
    assert(finished&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
#endif
}

void FragmentedProtocolAndRefusedConnection(){
    std::uint16_t port=0,refused_port=0;
    const auto listener=Listen(port),reserved=Listen(refused_port,false);
    std::thread server([&]{
        const auto peer=::accept(listener,nullptr,nullptr);assert(peer!=kInvalidSocket);
        assert(Receive(peer).type==Type::LoginBegin);
        auto challenge=Challenge(Type::LoginChallenge);challenge.fields.back()="1";
        const auto bytes=luma::contracts::auth::wire::encode(challenge);
        for(std::size_t offset=0;offset<bytes.size();offset+=11){
            SendRaw(peer,std::string_view(bytes).substr(offset,11));
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        assert(Receive(peer).type==Type::LoginProof);
        const Packet profile{Type::ProfileOk,{"fixture-user","fixture.user","fixture@example.com","Loaded profile","",""}};
        // Two frames in one write must remain separate across successive Recv calls.
        SendRaw(peer,luma::contracts::auth::wire::encode(LoggedIn())+luma::contracts::auth::wire::encode(profile));
        assert(Receive(peer).type==Type::GetProfile);
        char c=0;assert(::recv(peer,&c,1,0)==0);CloseSocket(peer);
    });
    auto service=luma::client::account::CreateAccountService();
    assert(service->Connect("127.0.0.1",port).success);
    assert(service->Login("fixture.user","fixture password").success);
    assert(service->IsAuthenticated()&&service->GetProfile().success);
    assert(service->Session().user.display_name=="Loaded profile");
    const auto started=std::chrono::steady_clock::now();
    assert(!service->Connect("127.0.0.1",refused_port).success);
    assert(std::chrono::steady_clock::now()-started<std::chrono::seconds(7));
    assert(!service->IsRunning()&&!service->IsAuthenticated());
    assert(service->Session().token.empty()&&service->Session().user.user_id.empty());
    server.join();CloseSocket(listener);CloseSocket(reserved);
}

void SlowResponseDeadline(){
    std::uint16_t port=0;const auto listener=Listen(port);
    std::mutex mutex;std::condition_variable completed;bool release_peer=false;
    std::atomic<int> sent{0};
    std::thread server([&]{
        const auto peer=::accept(listener,nullptr,nullptr);assert(peer!=kInvalidSocket);
        assert(Receive(peer).type==Type::LoginBegin);
        auto challenge=Challenge(Type::LoginChallenge);challenge.fields.back()="1";Send(peer,challenge);
        assert(Receive(peer).type==Type::LoginProof);Send(peer,LoggedIn());
        assert(Receive(peer).type==Type::GetProfile);
        const auto bytes=luma::contracts::auth::wire::encode({Type::ProfileOk,
            {std::string(80,'a'),"fixture.user","fixture@example.com","Fixture","",""}});
        // Every byte arrives well within the old inactivity timeout. End at 8 seconds
        // even on the old implementation, so the regression fails without hanging.
        for(std::size_t i=0;i<40;++i){
            if(SendBytes(peer,bytes.data()+i,1)!=1)break;
            ++sent;
            std::unique_lock lock(mutex);
            if(completed.wait_for(lock,std::chrono::milliseconds(200),[&]{return release_peer;}))break;
        }
        CloseSocket(peer);
    });
    auto service=luma::client::account::CreateAccountService();
    assert(service->Connect("127.0.0.1",port).success);
    assert(service->Login("fixture.user","fixture password").success);
    const auto started=std::chrono::steady_clock::now();
    const auto result=service->GetProfile();
    const auto elapsed=std::chrono::steady_clock::now()-started;
    {std::lock_guard lock(mutex);release_peer=true;}
    completed.notify_one();server.join();CloseSocket(listener);
    assert(!result.success&&sent>=10);
    assert(elapsed>=std::chrono::milliseconds(4500)&&elapsed<std::chrono::seconds(7));
    assert(!service->IsRunning()&&!service->IsAuthenticated());
    assert(service->Session().token.empty()&&service->Session().refresh_token.empty()&&service->Session().user.user_id.empty());
    const auto stopped=std::chrono::steady_clock::now();
    assert(service->Stop().success);
    assert(std::chrono::steady_clock::now()-stopped<std::chrono::seconds(1));
}
}

int main(int argc,char** argv) {
#ifdef _WIN32
    _putenv_s("LUMALIVE_AUTH_ENV","test");
    _putenv_s("LUMALIVE_AUTH_TLS_CA_FILE","");
#else
    setenv("LUMALIVE_AUTH_ENV","test",1);
    unsetenv("LUMALIVE_AUTH_TLS_CA_FILE");
#endif
    using namespace luma::client::account;
    OperationResult result{false, ""};
    assert(!result.success);
#ifdef _WIN32
    WSADATA sockets{};
    assert(::WSAStartup(MAKEWORD(2,2),&sockets)==0);
#endif
    if(argc==2&&std::string(argv[1])=="--expiry-worker"){
        const bool passed=ExpiryResponseCases();
#ifdef _WIN32
        ::WSACleanup();
#endif
        return passed?0:1;
    }
    if(argc==2&&std::string(argv[1])=="--phone-expiry-worker"){
        const bool passed=PhoneExpiryResponseCases();
#ifdef _WIN32
        ::WSACleanup();
#endif
        return passed?0:1;
    }
    if(argc==2&&std::string(argv[1])=="--identity-worker"){
        const bool passed=IdentityResponseCases();
#ifdef _WIN32
        ::WSACleanup();
#endif
        return passed?0:1;
    }
    if(argc==2&&std::string(argv[1])=="--challenge-worker"){
        ChallengeCases();
#ifdef _WIN32
        ::WSACleanup();
#endif
        return 0;
    }
    assert(argc==1);
    const bool expiry_passed=ExpiryResponseCases();
    const bool phone_expiry_passed=PhoneExpiryResponseCases();
    assert(IdentityResponseCases());
    ChallengeWatchdog();
    FragmentedProtocolAndRefusedConnection();
    SlowResponseDeadline();
    std::uint16_t port=0;const auto listener=Listen(port);

    std::mutex mutex;
    std::condition_variable completed;
    bool release_peer=false;
    std::promise<void> accepted;
    auto accepted_future=accepted.get_future();
    std::thread stalled_peer([&]{
        const Socket peer=::accept(listener,nullptr,nullptr);
        assert(peer!=kInvalidSocket);
        accepted.set_value();
        // This peer accepts the connection but never replies to the login request.
        // The fallback deadline also lets a regressed client fail without hanging the suite.
        std::unique_lock lock(mutex);
        completed.wait_for(lock,std::chrono::seconds(8),[&]{return release_peer;});
        CloseSocket(peer);
    });

    auto service=CreateAccountService();
    assert(service->Connect("127.0.0.1",port).success);
    accepted_future.wait();
    const auto started=std::chrono::steady_clock::now();
    const auto login=service->Login("timeout.user","correct horse");
    const auto elapsed=std::chrono::steady_clock::now()-started;
    {
        std::lock_guard lock(mutex);
        release_peer=true;
    }
    completed.notify_one();
    stalled_peer.join();
    CloseSocket(listener);

    assert(!login.success);
    assert(elapsed<std::chrono::seconds(7));
    assert(!service->IsRunning());
    assert(!service->IsAuthenticated());
    assert(service->Session().token.empty());
    const auto stop_started=std::chrono::steady_clock::now();
    assert(service->Stop().success);
    assert(std::chrono::steady_clock::now()-stop_started<std::chrono::seconds(1));
#ifdef _WIN32
    ::WSACleanup();
#endif
    return expiry_passed&&phone_expiry_passed?0:1;
}
