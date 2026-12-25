#include "IAuthStore.hpp"
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace luma::server::auth {

namespace {

std::string EnvironmentValue(const char* name) {
#ifdef _WIN32
    char* value=nullptr;
    std::size_t length=0;
    if(_dupenv_s(&value,&length,name)!=0||!value)return {};
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value=std::getenv(name);
    return value?std::string(value):std::string{};
#endif
}

bool ValidFriendId(std::string_view id) {
    return !id.empty()&&id.size()<=128&&id.find('\0')==std::string_view::npos;
}

bool ValidFriendPair(std::string_view sender,std::string_view recipient) {
    return ValidFriendId(sender)&&ValidFriendId(recipient)&&sender!=recipient;
}

bool ValidFriendRequest(const FriendRequestRecord& request) {
    return ValidFriendPair(request.sender_id,request.recipient_id)&&request.created_at_epoch_seconds>0;
}

class InMemoryAuthStore final : public IAuthStore {
public:
    shared::contracts::Result Open() override {
        std::lock_guard lock(mutex_);
        opened_=true;
        return shared::contracts::Result::Ok();
    }

    void Close() noexcept override {
        std::lock_guard lock(mutex_);
        opened_=false;
    }

    shared::contracts::Result LoadUsers(
        std::vector<AuthUserRecord>& users) override {
        std::lock_guard lock(mutex_);
        if(!opened_) return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidState,"auth store is not open");
        users=users_;
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result UpsertUser(
        const AuthUserRecord& user) override {
        std::lock_guard lock(mutex_);
        if(!opened_) return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidState,"auth store is not open");
        for(auto& existing:users_) {
            if(existing.id==user.id) {
                existing=user;
                return shared::contracts::Result::Ok();
            }
        }
        users_.push_back(user);
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result DeleteUser(
        std::string_view user_id) override {
        std::lock_guard lock(mutex_);
        if(!opened_) return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidState,"auth store is not open");
        const auto it=std::remove_if(users_.begin(),users_.end(),
            [user_id](const AuthUserRecord& user){return user.id==user_id;});
        if(it==users_.end())return shared::contracts::Result::Ok();
        users_.erase(it,users_.end());
        std::erase_if(friend_requests_,[user_id](const FriendLink& link){
            return link.request.sender_id==user_id||link.request.recipient_id==user_id;
        });
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result SendFriendRequest(
        const FriendRequestRecord& request,FriendRequestOutcome& outcome) override {
        std::lock_guard lock(mutex_);
        if(!opened_)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidState,"auth store is not open");
        if(!ValidFriendRequest(request))return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,"invalid friend request");
        const auto exists=[this](const std::string& id){
            return std::any_of(users_.begin(),users_.end(),
                [&id](const AuthUserRecord& user){return user.id==id;});
        };
        if(!exists(request.sender_id)||!exists(request.recipient_id)){
            outcome=FriendRequestOutcome::UserNotFound;
            return shared::contracts::Result::Ok();
        }
        for(const auto& [existing,accepted]:friend_requests_){
            const bool same=existing.sender_id==request.sender_id&&existing.recipient_id==request.recipient_id;
            const bool reverse=existing.sender_id==request.recipient_id&&existing.recipient_id==request.sender_id;
            if(!same&&!reverse)continue;
            if(accepted)outcome=FriendRequestOutcome::AlreadyFriends;
            else outcome=same?FriendRequestOutcome::AlreadyPending:FriendRequestOutcome::IncomingPending;
            return shared::contracts::Result::Ok();
        }
        if(last_request_id_==INT64_MAX)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::Internal,"friend request IDs exhausted");
        friend_requests_.push_back({request,false});
        friend_requests_.back().request.request_id=++last_request_id_;
        outcome=FriendRequestOutcome::Created;
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result ListIncomingFriendRequests(
        std::string_view recipient_id,std::vector<FriendRequestRecord>& requests) override {
        std::lock_guard lock(mutex_);
        const std::string id(recipient_id);
        requests.clear();
        if(!opened_)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidState,"auth store is not open");
        if(!ValidFriendId(id))return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,"invalid recipient ID");
        for(const auto& [request,accepted]:friend_requests_){
            if(!accepted&&request.recipient_id==id)requests.push_back(request);
        }
        std::sort(requests.begin(),requests.end(),[](const auto& a,const auto& b){
            if(a.created_at_epoch_seconds!=b.created_at_epoch_seconds)
                return a.created_at_epoch_seconds>b.created_at_epoch_seconds;
            return a.sender_id<b.sender_id;
        });
        if(requests.size()>100)requests.resize(100);
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result DecideFriendRequest(
        std::string_view recipient_id,std::string_view sender_id,std::int64_t request_id,
        bool accept,FriendDecisionOutcome& outcome) override {
        std::lock_guard lock(mutex_);
        outcome=FriendDecisionOutcome::NotFound;
        if(!opened_)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidState,"auth store is not open");
        if(!ValidFriendPair(sender_id,recipient_id)||request_id<=0)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,"invalid friend request decision");
        for(auto it=friend_requests_.begin();it!=friend_requests_.end();++it){
            const auto& request=it->request;
            if(it->accepted||request.request_id!=request_id||
               request.recipient_id!=recipient_id||request.sender_id!=sender_id)continue;
            if(accept)it->accepted=true;
            else friend_requests_.erase(it);
            outcome=accept?FriendDecisionOutcome::Accepted:FriendDecisionOutcome::Rejected;
            break;
        }
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result ListContactPage(
        std::string_view user_id,std::string_view after_id,
        std::vector<std::string>& ids,bool& has_more,
        std::vector<std::int64_t>* relationship_ids) override {
        std::lock_guard lock(mutex_);
        // The caller may reuse ids.back() as the next cursor.
        const std::string id(user_id),after(after_id);
        ids.clear();
        if(relationship_ids)relationship_ids->clear();
        has_more=false;
        if(!opened_)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidState,"auth store is not open");
        if(!ValidFriendId(id)||(!after.empty()&&!ValidFriendId(after)))return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,"invalid user ID or contact cursor");
        // Keep each peer and its accepted request together in a bounded heap.
        std::vector<std::pair<std::string_view,std::int64_t>> page;
        for(const auto& [request,accepted]:friend_requests_){
            if(!accepted||(request.sender_id!=id&&request.recipient_id!=id))continue;
            const auto& peer=request.sender_id==id?request.recipient_id:request.sender_id;
            if(peer<=after)continue;
            page.emplace_back(peer,request.request_id);
            std::push_heap(page.begin(),page.end());
            if(page.size()>100){
                has_more=true;
                std::pop_heap(page.begin(),page.end());
                page.pop_back();
            }
        }
        std::sort_heap(page.begin(),page.end());
        ids.reserve(page.size());
        if(relationship_ids)relationship_ids->reserve(page.size());
        for(const auto& [peer,request_id]:page){
            ids.emplace_back(peer);
            if(relationship_ids)relationship_ids->push_back(request_id);
        }
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result HasContact(std::string_view user_id,std::string_view peer_id,
        std::int64_t relationship_id,bool& found) override {
        std::lock_guard lock(mutex_);
        found=false;
        if(!opened_)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidState,"auth store is not open");
        if(!ValidFriendPair(user_id,peer_id)||relationship_id<=0)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,"invalid contact lookup");
        found=std::any_of(friend_requests_.begin(),friend_requests_.end(),[=](const FriendLink& link){
            const auto& r=link.request;
            return link.accepted&&r.request_id==relationship_id&&
                ((r.sender_id==user_id&&r.recipient_id==peer_id)||(r.sender_id==peer_id&&r.recipient_id==user_id));
        });
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result RemoveContact(
        std::string_view user_id,std::string_view peer_id,
        std::int64_t relationship_id,bool& removed) override {
        std::lock_guard lock(mutex_);
        removed=false;
        if(!opened_)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidState,"auth store is not open");
        if(!ValidFriendPair(user_id,peer_id)||relationship_id<=0)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,"invalid contact removal");
        removed=std::erase_if(friend_requests_,[=](const FriendLink& link){
            const auto& request=link.request;
            return link.accepted&&request.request_id==relationship_id&&
                ((request.sender_id==user_id&&request.recipient_id==peer_id)||
                 (request.sender_id==peer_id&&request.recipient_id==user_id));
        })==1;
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result LoadSecurityEvents(
        std::vector<AuthSecurityEventRecord>& events) override {
        std::lock_guard lock(mutex_);
        if(!opened_) return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidState,"auth store is not open");
        events=events_;
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result AppendSecurityEvent(
        const AuthSecurityEventRecord& event) override {
        std::lock_guard lock(mutex_);
        if(!opened_) return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidState,"auth store is not open");
        events_.push_back(event);
        if(events_.size()>512)events_.erase(events_.begin());
        return shared::contracts::Result::Ok();
    }

private:
    bool opened_{false};
    std::mutex mutex_;
    std::vector<AuthUserRecord> users_;
    struct FriendLink {
        FriendRequestRecord request;
        bool accepted{};
    };
    std::int64_t last_request_id_{};
    std::vector<FriendLink> friend_requests_;
    std::vector<AuthSecurityEventRecord> events_;
};

struct pg_conn;
struct pg_result;
using PGconn=pg_conn;
using PGresult=pg_result;
using Oid=unsigned int;

constexpr int CONNECTION_OK=0;
constexpr int PGRES_COMMAND_OK=1;
constexpr int PGRES_TUPLES_OK=2;

struct PostgresApi {
#ifdef _WIN32
    HMODULE library{nullptr};
#else
    void* library{nullptr};
#endif

    using PQconnectdbFn=PGconn*(*)(const char*);
    using PQstatusFn=int(*)(const PGconn*);
    using PQerrorMessageFn=const char*(*)(const PGconn*);
    using PQfinishFn=void(*)(PGconn*);
    using PQexecFn=PGresult*(*)(PGconn*,const char*);
    using PQexecParamsFn=PGresult*(*)(PGconn*,const char*,int,const Oid*,const char*const*,const int*,const int*,int);
    using PQresultStatusFn=int(*)(const PGresult*);
    using PQresultErrorMessageFn=const char*(*)(const PGresult*);
    using PQntuplesFn=int(*)(const PGresult*);
    using PQnfieldsFn=int(*)(const PGresult*);
    using PQgetvalueFn=char*(*)(const PGresult*,int,int);
    using PQclearFn=void(*)(PGresult*);

    PQconnectdbFn PQconnectdb{nullptr};
    PQstatusFn PQstatus{nullptr};
    PQerrorMessageFn PQerrorMessage{nullptr};
    PQfinishFn PQfinish{nullptr};
    PQexecFn PQexec{nullptr};
    PQexecParamsFn PQexecParams{nullptr};
    PQresultStatusFn PQresultStatus{nullptr};
    PQresultErrorMessageFn PQresultErrorMessage{nullptr};
    PQntuplesFn PQntuples{nullptr};
    PQnfieldsFn PQnfields{nullptr};
    PQgetvalueFn PQgetvalue{nullptr};
    PQclearFn PQclear{nullptr};

    ~PostgresApi() {
#ifdef _WIN32
        if(library) FreeLibrary(library);
#else
        if(library) dlclose(library);
#endif
    }

    template<typename T>
    bool LoadSymbol(T& target,const char* name) {
#ifdef _WIN32
        target=reinterpret_cast<T>(GetProcAddress(library,name));
#else
        target=reinterpret_cast<T>(dlsym(library,name));
#endif
        return target!=nullptr;
    }

    shared::contracts::Result LoadClientLibrary() {
#ifdef _WIN32
        wchar_t configured[32768]{};
        const auto count=GetEnvironmentVariableW(L"LUMALIVE_AUTH_LIBPQ_PATH",configured,32768);
        std::filesystem::path library_path;
        if(count&&count<32768)library_path=configured;
        else if(!count){
            wchar_t executable[32768]{};const auto length=GetModuleFileNameW(nullptr,executable,32768);
            if(length&&length<32768)library_path=std::filesystem::path(executable).parent_path()/L"libpq.dll";
        }
        // Never search CWD/PATH for a database library in the production process.
        if(library_path.is_absolute())library=LoadLibraryExW(library_path.c_str(),nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
#else
        library=dlopen("libpq.so.5",RTLD_NOW|RTLD_LOCAL);
        if(!library) library=dlopen("libpq.so",RTLD_NOW|RTLD_LOCAL);
#endif
        if(!library)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::Internal,"PostgreSQL client library (libpq) was not found");

        if(!LoadSymbol(PQconnectdb,"PQconnectdb")||
           !LoadSymbol(PQstatus,"PQstatus")||
           !LoadSymbol(PQerrorMessage,"PQerrorMessage")||
           !LoadSymbol(PQfinish,"PQfinish")||
           !LoadSymbol(PQexec,"PQexec")||
           !LoadSymbol(PQexecParams,"PQexecParams")||
           !LoadSymbol(PQresultStatus,"PQresultStatus")||
           !LoadSymbol(PQresultErrorMessage,"PQresultErrorMessage")||
           !LoadSymbol(PQntuples,"PQntuples")||
           !LoadSymbol(PQnfields,"PQnfields")||
           !LoadSymbol(PQgetvalue,"PQgetvalue")||
           !LoadSymbol(PQclear,"PQclear")) {
            return shared::contracts::Result::Failure(
                shared::contracts::ErrorCode::Internal,"PostgreSQL client library is missing required symbols");
        }
        return shared::contracts::Result::Ok();
    }
};

class PostgresAuthStore final : public IAuthStore {
public:
    explicit PostgresAuthStore(std::string connection_string)
        : connection_string_(std::move(connection_string)) {}

    ~PostgresAuthStore() override { Close(); }

    shared::contracts::Result Open() override {
        std::lock_guard lock(mutex_);
        if(opened_) return shared::contracts::Result::Ok();
        if(connection_string_.empty()) return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,
            "PostgreSQL connection string is empty");

        auto library=api_.LoadClientLibrary();
        if(!library.IsOk()) return library;

        connection_=api_.PQconnectdb(connection_string_.c_str());
        if(!connection_) return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::Internal,"PostgreSQL connection creation failed");

        if(api_.PQstatus(connection_)!=CONNECTION_OK) {
            const std::string message=api_.PQerrorMessage(connection_);
            api_.PQfinish(connection_);
            connection_=nullptr;
            return shared::contracts::Result::Failure(
                shared::contracts::ErrorCode::Internal,"PostgreSQL connection failed: "+message);
        }

        auto schema=EnsureSchemaLocked();
        if(!schema.IsOk()) {
            api_.PQfinish(connection_);
            connection_=nullptr;
            return schema;
        }

        opened_=true;
        return shared::contracts::Result::Ok();
    }

    void Close() noexcept override {
        std::lock_guard lock(mutex_);
        if(connection_ && api_.PQfinish)api_.PQfinish(connection_);
        connection_=nullptr;
        opened_=false;
    }

    shared::contracts::Result LoadUsers(
        std::vector<AuthUserRecord>& users) override {
        std::lock_guard lock(mutex_);
        if(auto r=CheckOpenLocked();!r.IsOk())return r;

        static constexpr const char* sql=
            "SELECT user_id,username,email,display_name,avatar_url,phone,"
            "password_salt,password_verifier,password_kdf_iterations,email_verified,phone_verified,mfa_enabled,"
            "mfa_recovery_hash,mfa_totp_secret_hex,email_verify_hash,email_verify_expires,"
            "reset_token_hash,reset_token_expires "
            "FROM luma_auth_users ORDER BY user_id";

        PGresult* result=api_.PQexec(connection_,sql);
        if(!result)return FailureLocked("PostgreSQL query failed");
        ResultGuard guard{api_,result};
        if(api_.PQresultStatus(result)!=PGRES_TUPLES_OK)return ResultErrorLocked(result);

        if(api_.PQnfields(result)!=18)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::Internal,"unexpected auth user schema");

        users.clear();
        const int rows=api_.PQntuples(result);
        users.reserve(static_cast<std::size_t>(rows));
        for(int row=0;row<rows;++row) {
            AuthUserRecord u{};
            u.id=Value(result,row,0);
            u.username=Value(result,row,1);
            u.email=Value(result,row,2);
            u.display_name=Value(result,row,3);
            u.avatar_url=Value(result,row,4);
            u.phone=Value(result,row,5);
            u.salt_hex=Value(result,row,6);
            u.verifier_hex=Value(result,row,7);
            u.password_kdf_iterations=static_cast<std::uint32_t>(Int64Value(result,row,8));
            u.email_verified=BoolValue(result,row,9);
            u.phone_verified=BoolValue(result,row,10);
            u.mfa_enabled=BoolValue(result,row,11);
            u.mfa_recovery_hash=Value(result,row,12);
            u.mfa_totp_secret_hex=Value(result,row,13);
            u.email_verify_hash=Value(result,row,14);
            u.email_verify_expires=Int64Value(result,row,15);
            u.reset_token_hash=Value(result,row,16);
            u.reset_token_expires=Int64Value(result,row,17);
            users.push_back(std::move(u));
        }
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result UpsertUser(
        const AuthUserRecord& u) override {
        std::lock_guard lock(mutex_);
        if(auto r=CheckOpenLocked();!r.IsOk())return r;

        static constexpr const char* sql=
            "INSERT INTO luma_auth_users("
            "user_id,username,email,display_name,avatar_url,phone,password_salt,password_verifier,password_kdf_iterations,"
            "email_verified,phone_verified,mfa_enabled,mfa_recovery_hash,mfa_totp_secret_hex,email_verify_hash,"
            "email_verify_expires,reset_token_hash,reset_token_expires)"
            " VALUES($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11,$12,$13,$14,$15,$16,$17,$18)"
            " ON CONFLICT(user_id) DO UPDATE SET "
            "username=EXCLUDED.username,email=EXCLUDED.email,display_name=EXCLUDED.display_name,"
            "avatar_url=EXCLUDED.avatar_url,phone=EXCLUDED.phone,password_salt=EXCLUDED.password_salt,"
            "password_verifier=EXCLUDED.password_verifier,password_kdf_iterations=EXCLUDED.password_kdf_iterations,"
            "email_verified=EXCLUDED.email_verified,phone_verified=EXCLUDED.phone_verified,"
            "mfa_enabled=EXCLUDED.mfa_enabled,mfa_recovery_hash=EXCLUDED.mfa_recovery_hash,"
            "mfa_totp_secret_hex=EXCLUDED.mfa_totp_secret_hex,email_verify_hash=EXCLUDED.email_verify_hash,"
            "email_verify_expires=EXCLUDED.email_verify_expires,reset_token_hash=EXCLUDED.reset_token_hash,"
            "reset_token_expires=EXCLUDED.reset_token_expires";

        const std::string password_kdf_iterations=std::to_string(u.password_kdf_iterations);
        const std::string email_verified=u.email_verified?"true":"false";
        const std::string phone_verified=u.phone_verified?"true":"false";
        const std::string mfa_enabled=u.mfa_enabled?"true":"false";
        const std::string email_expiry=std::to_string(u.email_verify_expires);
        const std::string reset_expiry=std::to_string(u.reset_token_expires);
        const std::string* params[]={
            &u.id,&u.username,&u.email,&u.display_name,&u.avatar_url,&u.phone,
            &u.salt_hex,&u.verifier_hex,&password_kdf_iterations,&email_verified,&phone_verified,&mfa_enabled,
            &u.mfa_recovery_hash,&u.mfa_totp_secret_hex,&u.email_verify_hash,&email_expiry,
            &u.reset_token_hash,&reset_expiry};
        return ExecParamsLocked(sql,params,18);
    }

    shared::contracts::Result DeleteUser(
        std::string_view user_id) override {
        std::lock_guard lock(mutex_);
        if(auto r=CheckOpenLocked();!r.IsOk())return r;
        static constexpr const char* sql="DELETE FROM luma_auth_users WHERE user_id=$1";
        const std::string id(user_id);
        const std::string* params[]={&id};
        return ExecParamsLocked(sql,params,1);
    }

    shared::contracts::Result SendFriendRequest(
        const FriendRequestRecord& request,FriendRequestOutcome& outcome) override {
        std::lock_guard lock(mutex_);
        if(auto r=CheckOpenLocked();!r.IsOk())return r;
        if(!ValidFriendRequest(request))return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,"invalid friend request");

        // Lock both existing account keys through the insert. The unique index
        // arbitrates concurrent sends in either direction across connections.
        static constexpr const char* insert_sql=
            "WITH accounts AS (SELECT $1::text AS sender_id,$2::text AS recipient_id "
            "WHERE EXISTS(SELECT 1 FROM luma_auth_users WHERE user_id=$1 FOR KEY SHARE) "
            "AND EXISTS(SELECT 1 FROM luma_auth_users WHERE user_id=$2 FOR KEY SHARE)), "
            "inserted AS (INSERT INTO luma_auth_friend_requests(sender_id,recipient_id,created_at) "
            "SELECT sender_id,recipient_id,$3::bigint FROM accounts "
            "ON CONFLICT DO NOTHING RETURNING sender_id) "
            "SELECT EXISTS(SELECT 1 FROM inserted) FROM accounts";
        static constexpr const char* lookup_sql=
            "SELECT sender_id,accepted FROM luma_auth_friend_requests "
            "WHERE (sender_id=$1 AND recipient_id=$2) OR (sender_id=$2 AND recipient_id=$1)";
        const std::string timestamp=std::to_string(request.created_at_epoch_seconds);
        const char* params[]={request.sender_id.c_str(),request.recipient_id.c_str(),timestamp.c_str()};
        for(int attempt=0;attempt<3;++attempt){
            PGresult* inserted=api_.PQexecParams(connection_,insert_sql,3,nullptr,params,nullptr,nullptr,0);
            if(!inserted)return FailureLocked("PostgreSQL friend request insert failed");
            ResultGuard insert_guard{api_,inserted};
            if(api_.PQresultStatus(inserted)!=PGRES_TUPLES_OK)return ResultErrorLocked(inserted);
            if(api_.PQntuples(inserted)==0){
                outcome=FriendRequestOutcome::UserNotFound;
                return shared::contracts::Result::Ok();
            }
            if(BoolValue(inserted,0,0)){
                outcome=FriendRequestOutcome::Created;
                return shared::contracts::Result::Ok();
            }

            // A concurrent winner can be invisible to the INSERT's snapshot.
            // Retry if it was rejected between the conflict and this fresh read.
            PGresult* link=api_.PQexecParams(connection_,lookup_sql,2,nullptr,params,nullptr,nullptr,0);
            if(!link)return FailureLocked("PostgreSQL friend request lookup failed");
            ResultGuard lookup_guard{api_,link};
            if(api_.PQresultStatus(link)!=PGRES_TUPLES_OK)return ResultErrorLocked(link);
            if(api_.PQntuples(link)==0)continue;
            if(BoolValue(link,0,1))outcome=FriendRequestOutcome::AlreadyFriends;
            else if(Value(link,0,0)==request.sender_id)outcome=FriendRequestOutcome::AlreadyPending;
            else outcome=FriendRequestOutcome::IncomingPending;
            return shared::contracts::Result::Ok();
        }
        return shared::contracts::Result::Failure(shared::contracts::ErrorCode::Internal,
            "friend request changed repeatedly during send");
    }

    shared::contracts::Result ListIncomingFriendRequests(
        std::string_view recipient_id,std::vector<FriendRequestRecord>& requests) override {
        std::lock_guard lock(mutex_);
        const std::string id(recipient_id);
        requests.clear();
        if(auto r=CheckOpenLocked();!r.IsOk())return r;
        if(!ValidFriendId(id))return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,"invalid recipient ID");
        static constexpr const char* sql=
            "SELECT sender_id,recipient_id,created_at,request_id FROM luma_auth_friend_requests "
            "WHERE recipient_id=$1 AND NOT accepted ORDER BY created_at DESC,sender_id ASC LIMIT 100";
        const char* params[]={id.c_str()};
        PGresult* result=api_.PQexecParams(connection_,sql,1,nullptr,params,nullptr,nullptr,0);
        if(!result)return FailureLocked("PostgreSQL friend request list failed");
        ResultGuard guard{api_,result};
        if(api_.PQresultStatus(result)!=PGRES_TUPLES_OK)return ResultErrorLocked(result);
        const int rows=api_.PQntuples(result);
        requests.reserve(static_cast<std::size_t>(rows));
        for(int row=0;row<rows;++row){
            requests.push_back({Value(result,row,0),Value(result,row,1),
                                Int64Value(result,row,2),Int64Value(result,row,3)});
        }
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result DecideFriendRequest(
        std::string_view recipient_id,std::string_view sender_id,std::int64_t request_id,
        bool accept,FriendDecisionOutcome& outcome) override {
        std::lock_guard lock(mutex_);
        outcome=FriendDecisionOutcome::NotFound;
        if(auto r=CheckOpenLocked();!r.IsOk())return r;
        if(!ValidFriendPair(sender_id,recipient_id)||request_id<=0)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,"invalid friend request decision");

        // Each statement both checks ownership/version and consumes the pending row.
        static constexpr const char* accept_sql=
            "UPDATE luma_auth_friend_requests SET accepted=TRUE "
            "WHERE recipient_id=$1 AND sender_id=$2 AND request_id=$3 AND NOT accepted RETURNING request_id";
        static constexpr const char* reject_sql=
            "DELETE FROM luma_auth_friend_requests "
            "WHERE recipient_id=$1 AND sender_id=$2 AND request_id=$3 AND NOT accepted RETURNING request_id";
        const std::string recipient(recipient_id),sender(sender_id),id=std::to_string(request_id);
        const char* params[]={recipient.c_str(),sender.c_str(),id.c_str()};
        PGresult* result=api_.PQexecParams(connection_,accept?accept_sql:reject_sql,3,nullptr,params,nullptr,nullptr,0);
        if(!result)return FailureLocked("PostgreSQL friend request decision failed");
        ResultGuard guard{api_,result};
        if(api_.PQresultStatus(result)!=PGRES_TUPLES_OK)return ResultErrorLocked(result);
        if(api_.PQntuples(result)==1)
            outcome=accept?FriendDecisionOutcome::Accepted:FriendDecisionOutcome::Rejected;
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result ListContactPage(
        std::string_view user_id,std::string_view after_id,
        std::vector<std::string>& ids,bool& has_more,
        std::vector<std::int64_t>* relationship_ids) override {
        std::lock_guard lock(mutex_);
        // The caller may reuse ids.back() as the next cursor.
        const std::string id(user_id),after(after_id);
        ids.clear();
        if(relationship_ids)relationship_ids->clear();
        has_more=false;
        if(auto r=CheckOpenLocked();!r.IsOk())return r;
        if(!ValidFriendId(id)||(!after.empty()&&!ValidFriendId(after)))return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,"invalid user ID or contact cursor");
        static constexpr const char* sql=
            "SELECT recipient_id AS peer_id,request_id FROM luma_auth_friend_requests "
            "WHERE accepted AND sender_id=$1 AND recipient_id>$2 "
            "UNION ALL "
            "SELECT sender_id AS peer_id,request_id FROM luma_auth_friend_requests "
            "WHERE accepted AND recipient_id=$1 AND sender_id>$2 "
            "ORDER BY peer_id ASC LIMIT 101";
        const char* params[]={id.c_str(),after.c_str()};
        PGresult* result=api_.PQexecParams(connection_,sql,2,nullptr,params,nullptr,nullptr,0);
        if(!result)return FailureLocked("PostgreSQL contact list failed");
        ResultGuard guard{api_,result};
        if(api_.PQresultStatus(result)!=PGRES_TUPLES_OK)return ResultErrorLocked(result);
        const int rows=api_.PQntuples(result);
        has_more=rows>100;
        const int count=has_more?100:rows;
        ids.reserve(static_cast<std::size_t>(count));
        if(relationship_ids)relationship_ids->reserve(static_cast<std::size_t>(count));
        for(int row=0;row<count;++row){
            ids.push_back(Value(result,row,0));
            if(relationship_ids)relationship_ids->push_back(Int64Value(result,row,1));
        }
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result HasContact(std::string_view user_id,std::string_view peer_id,
        std::int64_t relationship_id,bool& found) override {
        std::lock_guard lock(mutex_);
        found=false;
        if(auto r=CheckOpenLocked();!r.IsOk())return r;
        if(!ValidFriendPair(user_id,peer_id)||relationship_id<=0)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,"invalid contact lookup");
        static constexpr const char* sql=
            "SELECT 1 FROM luma_auth_friend_requests WHERE accepted AND request_id=$3 "
            "AND ((sender_id=$1 AND recipient_id=$2) OR (sender_id=$2 AND recipient_id=$1))";
        const std::string user(user_id),peer(peer_id),id=std::to_string(relationship_id);
        const char* params[]={user.c_str(),peer.c_str(),id.c_str()};
        PGresult* result=api_.PQexecParams(connection_,sql,3,nullptr,params,nullptr,nullptr,0);
        if(!result)return FailureLocked("PostgreSQL contact lookup failed");
        ResultGuard guard{api_,result};
        if(api_.PQresultStatus(result)!=PGRES_TUPLES_OK)return ResultErrorLocked(result);
        found=api_.PQntuples(result)==1;
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result RemoveContact(
        std::string_view user_id,std::string_view peer_id,
        std::int64_t relationship_id,bool& removed) override {
        std::lock_guard lock(mutex_);
        removed=false;
        if(auto r=CheckOpenLocked();!r.IsOk())return r;
        if(!ValidFriendPair(user_id,peer_id)||relationship_id<=0)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidArgument,"invalid contact removal");
        static constexpr const char* sql=
            "DELETE FROM luma_auth_friend_requests WHERE accepted AND request_id=$3 "
            "AND ((sender_id=$1 AND recipient_id=$2) OR (sender_id=$2 AND recipient_id=$1)) "
            "RETURNING request_id";
        const std::string user(user_id),peer(peer_id),id=std::to_string(relationship_id);
        const char* params[]={user.c_str(),peer.c_str(),id.c_str()};
        PGresult* result=api_.PQexecParams(connection_,sql,3,nullptr,params,nullptr,nullptr,0);
        if(!result)return FailureLocked("PostgreSQL contact removal failed");
        ResultGuard guard{api_,result};
        if(api_.PQresultStatus(result)!=PGRES_TUPLES_OK)return ResultErrorLocked(result);
        removed=api_.PQntuples(result)==1;
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result LoadSecurityEvents(
        std::vector<AuthSecurityEventRecord>& events) override {
        std::lock_guard lock(mutex_);
        if(auto r=CheckOpenLocked();!r.IsOk())return r;

        static constexpr const char* sql=
            "SELECT event_id,user_id,type,detail,created_at "
            "FROM luma_auth_security_events ORDER BY created_at DESC LIMIT 512";

        PGresult* result=api_.PQexec(connection_,sql);
        if(!result)return FailureLocked("PostgreSQL query failed");
        ResultGuard guard{api_,result};
        if(api_.PQresultStatus(result)!=PGRES_TUPLES_OK)return ResultErrorLocked(result);
        if(api_.PQnfields(result)!=5)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::Internal,"unexpected security event schema");

        events.clear();
        const int rows=api_.PQntuples(result);
        events.reserve(static_cast<std::size_t>(rows));
        for(int row=0;row<rows;++row) {
            AuthSecurityEventRecord e{};
            e.event_id=Value(result,row,0);
            e.user_id=Value(result,row,1);
            e.type=Value(result,row,2);
            e.detail=Value(result,row,3);
            e.created_at_epoch_seconds=Int64Value(result,row,4);
            events.push_back(std::move(e));
        }
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result AppendSecurityEvent(
        const AuthSecurityEventRecord& event) override {
        std::lock_guard lock(mutex_);
        if(auto r=CheckOpenLocked();!r.IsOk())return r;

        static constexpr const char* sql=
            "INSERT INTO luma_auth_security_events(event_id,user_id,type,detail,created_at)"
            " VALUES($1,$2,$3,$4,$5)";

        const std::string timestamp=std::to_string(event.created_at_epoch_seconds);
        const std::string* params[]={
            &event.event_id,&event.user_id,&event.type,&event.detail,&timestamp};
        return ExecParamsLocked(sql,params,5);
    }

private:
    struct ResultGuard {
        PostgresApi& api;
        PGresult* result;
        ~ResultGuard(){ if(result)api.PQclear(result); }
    };

    std::string Value(PGresult* result,int row,int column) const {
        char* value=api_.PQgetvalue(result,row,column);
        return value?std::string(value):std::string{};
    }

    bool BoolValue(PGresult* result,int row,int column) const {
        const auto value=Value(result,row,column);
        return value=="t"||value=="true"||value=="1";
    }

    std::int64_t Int64Value(PGresult* result,int row,int column) const {
        const auto value=Value(result,row,column);
        try{return std::stoll(value);}catch(...){return 0;}
    }

    shared::contracts::Result CheckOpenLocked() const {
        if(!opened_||!connection_)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::InvalidState,"auth database is not open");
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result FailureLocked(const std::string& fallback) const {
        std::string message=fallback;
        if(connection_&&api_.PQerrorMessage) {
            message=api_.PQerrorMessage(connection_);
        }
        return shared::contracts::Result::Failure(shared::contracts::ErrorCode::Internal,message);
    }

    shared::contracts::Result ResultErrorLocked(PGresult* result) const {
        std::string message="PostgreSQL query failed";
        if(result&&api_.PQresultErrorMessage) {
            const char* raw=api_.PQresultErrorMessage(result);
            if(raw&&*raw)message=raw;
        }
        return shared::contracts::Result::Failure(shared::contracts::ErrorCode::Internal,message);
    }

    shared::contracts::Result ExecSimpleLocked(const char* sql) {
        PGresult* result=api_.PQexec(connection_,sql);
        if(!result)return FailureLocked("PostgreSQL command failed");
        ResultGuard guard{api_,result};
        const int status=api_.PQresultStatus(result);
        if(status!=PGRES_COMMAND_OK)return ResultErrorLocked(result);
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result ExecParamsLocked(
        const char* sql,const std::string* const* params,int count) {
        std::vector<const char*> values;
        values.reserve(static_cast<std::size_t>(count));
        for(int i=0;i<count;++i)values.push_back(params[i]->c_str());

        PGresult* result=api_.PQexecParams(
            connection_,sql,count,nullptr,values.data(),nullptr,nullptr,0);
        if(!result)return FailureLocked("PostgreSQL parameterized command failed");
        ResultGuard guard{api_,result};
        if(api_.PQresultStatus(result)!=PGRES_COMMAND_OK)return ResultErrorLocked(result);
        return shared::contracts::Result::Ok();
    }

    shared::contracts::Result EnsureSchemaLocked() {
        static constexpr const char* schema=
            "CREATE TABLE IF NOT EXISTS luma_auth_users("
            "user_id TEXT PRIMARY KEY,"
            "username TEXT NOT NULL,"
            "email TEXT NOT NULL,"
            "display_name TEXT NOT NULL,"
            "avatar_url TEXT NOT NULL DEFAULT '',"
            "phone TEXT NOT NULL DEFAULT '',"
            "password_salt TEXT NOT NULL,"
            "password_verifier TEXT NOT NULL,"
            "password_kdf_iterations INTEGER NOT NULL DEFAULT 600000,"
            "email_verified BOOLEAN NOT NULL DEFAULT FALSE,"
            "phone_verified BOOLEAN NOT NULL DEFAULT FALSE,"
            "mfa_enabled BOOLEAN NOT NULL DEFAULT FALSE,"
            "mfa_recovery_hash TEXT NOT NULL DEFAULT '',"
            "mfa_totp_secret_hex TEXT NOT NULL DEFAULT '',"
            "email_verify_hash TEXT NOT NULL DEFAULT '',"
            "email_verify_expires BIGINT NOT NULL DEFAULT 0,"
            "reset_token_hash TEXT NOT NULL DEFAULT '',"
            "reset_token_expires BIGINT NOT NULL DEFAULT 0"
            ");"
            "ALTER TABLE luma_auth_users ADD COLUMN IF NOT EXISTS password_kdf_iterations INTEGER NOT NULL DEFAULT 600000;"
            "ALTER TABLE luma_auth_users ADD COLUMN IF NOT EXISTS mfa_totp_secret_hex TEXT NOT NULL DEFAULT '';"
            "CREATE UNIQUE INDEX IF NOT EXISTS luma_auth_users_username_idx "
            "ON luma_auth_users(lower(username));"
            "CREATE UNIQUE INDEX IF NOT EXISTS luma_auth_users_email_idx "
            "ON luma_auth_users(lower(email));"
            "CREATE UNIQUE INDEX IF NOT EXISTS luma_auth_users_phone_idx "
            "ON luma_auth_users(phone) WHERE phone <> '';"
            "CREATE TABLE IF NOT EXISTS luma_auth_friend_requests("
            "sender_id TEXT COLLATE \"C\" NOT NULL REFERENCES luma_auth_users(user_id) ON DELETE CASCADE,"
            "recipient_id TEXT COLLATE \"C\" NOT NULL REFERENCES luma_auth_users(user_id) ON DELETE CASCADE,"
            "created_at BIGINT NOT NULL CHECK(created_at>0),"
            "CHECK(octet_length(sender_id) BETWEEN 1 AND 128),"
            "CHECK(octet_length(recipient_id) BETWEEN 1 AND 128),"
            "CHECK(sender_id<>recipient_id)"
            ");"
            "ALTER TABLE luma_auth_friend_requests "
            "ADD COLUMN IF NOT EXISTS request_id BIGINT GENERATED BY DEFAULT AS IDENTITY CHECK(request_id>0),"
            "ADD COLUMN IF NOT EXISTS accepted BOOLEAN NOT NULL DEFAULT FALSE;"
            "CREATE UNIQUE INDEX IF NOT EXISTS luma_auth_friend_requests_id_idx "
            "ON luma_auth_friend_requests(request_id);"
            "CREATE UNIQUE INDEX IF NOT EXISTS luma_auth_friend_requests_pair_idx "
            "ON luma_auth_friend_requests((LEAST(sender_id,recipient_id)),(GREATEST(sender_id,recipient_id)));"
            "CREATE INDEX IF NOT EXISTS luma_auth_friend_requests_inbox_idx "
            "ON luma_auth_friend_requests(recipient_id,created_at DESC,sender_id);"
            "CREATE INDEX IF NOT EXISTS luma_auth_friend_requests_sender_idx "
            "ON luma_auth_friend_requests(sender_id);"
            "CREATE TABLE IF NOT EXISTS luma_auth_security_events("
            "event_id TEXT PRIMARY KEY,"
            "user_id TEXT NOT NULL,"
            "type TEXT NOT NULL,"
            "detail TEXT NOT NULL,"
            "created_at BIGINT NOT NULL"
            ");"
            "CREATE INDEX IF NOT EXISTS luma_auth_security_events_user_idx "
            "ON luma_auth_security_events(user_id,created_at DESC);";

        PGresult* result=api_.PQexec(connection_,schema);
        if(!result)return FailureLocked("PostgreSQL schema initialization failed");
        ResultGuard guard{api_,result};
        if(api_.PQresultStatus(result)!=PGRES_COMMAND_OK)
            return ResultErrorLocked(result);
        return shared::contracts::Result::Ok();
    }

    std::string connection_string_;
    PostgresApi api_;
    PGconn* connection_{nullptr};
    bool opened_{false};
    std::mutex mutex_;
};

}

std::unique_ptr<IAuthStore> CreateInMemoryAuthStore() {
    return std::make_unique<InMemoryAuthStore>();
}

std::unique_ptr<IAuthStore> CreatePostgresAuthStore(std::string connection_string) {
    return std::make_unique<PostgresAuthStore>(std::move(connection_string));
}

std::unique_ptr<IAuthStore> CreateAuthStoreFromEnvironment() {
    const auto connection_string=EnvironmentValue("LUMALIVE_AUTH_DATABASE_URL");
    if(!connection_string.empty())return CreatePostgresAuthStore(connection_string);
    return CreateInMemoryAuthStore();
}

}
