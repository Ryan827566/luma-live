// Test-only in-memory account server and delivery mailbox. Never contacts a provider.
#include "IAuthService.hpp"
#include "IAuthStore.hpp"
#include "IEmailProvider.hpp"
#include "ISmsProvider.hpp"
#include <cstdlib>
#include <atomic>
#include <iostream>
#include <mutex>
#include <unordered_map>
using namespace luma::server::auth;
namespace shared=luma::shared;
namespace {
struct Mailbox {
    std::mutex mutex;
    std::unordered_map<std::string,std::string> messages;
    std::unordered_map<std::string,std::string> userIds;
    bool rejectEmail{},rejectSms{};
    std::atomic<bool> rejectStorage{false};
    bool Deliver(std::string_view purpose,std::string_view code,bool email){
        std::lock_guard lock(mutex);
        if(email?rejectEmail:rejectSms)return false;
        messages[std::string(purpose)]=code;return true;
    }
    std::string Command(const std::string& line){
        std::lock_guard lock(mutex);
        if(line=="reject-email"){rejectEmail=true;return "OK";}
        if(line=="reject-sms"){rejectSms=true;return "OK";}
        if(line=="accept-delivery"){rejectEmail=rejectSms=false;return "OK";}
        if(line=="reject-storage"){rejectStorage=true;return "OK";}
        if(line=="accept-storage"){rejectStorage=false;return "OK";}
        if(line.rfind("user-id ",0)==0){auto found=userIds.find(line.substr(8));return found==userIds.end()?"MISSING":found->second;}
        auto found=messages.find(line);if(found==messages.end())return "MISSING";
        auto value=std::move(found->second);messages.erase(found);return value;
    }
};
class Store final:public IAuthStore {
    std::unique_ptr<IAuthStore> delegate{CreateInMemoryAuthStore()};std::shared_ptr<Mailbox> mailbox;
public:
    explicit Store(std::shared_ptr<Mailbox> value):mailbox(std::move(value)){}
    // The paging accounts exist only inside this opt-in in-memory UI fixture.
    shared::contracts::Result Open()override{
        auto result=delegate->Open();
        if(!result.IsOk()||!PagingEnabled())return result;
        // AuthService loads its public directory once, before accepting sign-ins.
        const int last=PagingEnabled("LUMALIVE_TEST_PREVIOUS_PAGE")?201:100;
        for(int i=0;i<=last;++i){
            const auto suffix=std::to_string(1000+i).substr(1);
            AuthUserRecord user{};
            user.id="page-peer-"+suffix;
            user.username="pageuser"+suffix;
            user.email=user.username+"@example.invalid";
            user.display_name="Page User "+suffix;
            if(auto inserted=delegate->UpsertUser(user);!inserted.IsOk())return inserted;
        }
        return result;
    }
    static bool PagingEnabled(const char* flag="LUMALIVE_TEST_PAGING"){
        char value[3]{};
        std::size_t length{};
        return getenv_s(&length,value,sizeof(value),flag)==0&&
            length==2&&value[0]=='1';
    }
    bool SeedContacts(const std::string& id){
        if(!PagingEnabled()||id.empty())return false;
        for(int i=0;i<=100;++i)if(!SeedContact(id,i))return false;
        return true;
    }
    bool PreviousPageContacts(std::string_view command){
        if(!PagingEnabled()||!PagingEnabled("LUMALIVE_TEST_PREVIOUS_PAGE"))return false;
        // Scope these pipe commands to the separate synthetic pagination account.
        const auto id=mailbox->Command("user-id previous.friends@example.invalid");
        if(id=="MISSING"||id.empty())return false;
        if(command=="insert-previous-contact")return SeedContact(id,150);
        if(command=="empty-previous-tail"){
            std::vector<std::string> peers;
            std::vector<std::int64_t> keys;
            bool more{};
            if(!delegate->ListContactPage(id,"page-peer-199",peers,more,&keys).IsOk()||
               more||peers.size()!=2||keys.size()!=2||
               peers[0]!="page-peer-200"||peers[1]!="page-peer-201")return false;
            for(std::size_t i=0;i<peers.size();++i){
                bool removed{};
                if(!delegate->RemoveContact(id,peers[i],keys[i],removed).IsOk()||!removed)return false;
            }
            return true;
        }
        if(command!="seed-previous-pages")return false;
        for(int i=0;i<=201;++i)if(i!=150&&!SeedContact(id,i))return false;
        return true;
    }
private:
    bool SeedContact(const std::string& id,int i){
        const auto peer="page-peer-"+std::to_string(1000+i).substr(1);
        FriendRequestOutcome sent{};
        FriendDecisionOutcome decided{};
        std::vector<FriendRequestRecord> pending;
        return delegate->SendFriendRequest({id,peer,1},sent).IsOk()&&
               sent==FriendRequestOutcome::Created&&
               delegate->ListIncomingFriendRequests(peer,pending).IsOk()&&
               pending.size()==1&&pending[0].sender_id==id&&
               delegate->DecideFriendRequest(peer,id,pending[0].request_id,true,decided).IsOk()&&
               decided==FriendDecisionOutcome::Accepted;
    }
public:
    void Close()noexcept override{delegate->Close();}
    shared::contracts::Result LoadUsers(std::vector<AuthUserRecord>& rows)override{return delegate->LoadUsers(rows);}
    shared::contracts::Result UpsertUser(const AuthUserRecord& row)override{
        if(mailbox->rejectStorage)return shared::contracts::Result::Failure(shared::contracts::ErrorCode::Internal,"fixture storage rejection");
        auto result=delegate->UpsertUser(row);
        if(result.IsOk()){std::lock_guard lock(mailbox->mutex);mailbox->userIds[row.email]=row.id;}
        return result;
    }
    shared::contracts::Result DeleteUser(std::string_view id)override{return delegate->DeleteUser(id);}
    shared::contracts::Result SendFriendRequest(
        const FriendRequestRecord& request, FriendRequestOutcome& outcome)override{
        if(mailbox->rejectStorage)return shared::contracts::Result::Failure(shared::contracts::ErrorCode::Internal,"fixture storage rejection");
        return delegate->SendFriendRequest(request,outcome);
    }
    shared::contracts::Result ListIncomingFriendRequests(
        std::string_view recipient_id,std::vector<FriendRequestRecord>& requests)override{
        return delegate->ListIncomingFriendRequests(recipient_id,requests);
    }
    shared::contracts::Result DecideFriendRequest(
        std::string_view recipient,std::string_view sender,std::int64_t id,bool accept,
        FriendDecisionOutcome& outcome)override{
        if(mailbox->rejectStorage)return shared::contracts::Result::Failure(shared::contracts::ErrorCode::Internal,"fixture storage rejection");
        return delegate->DecideFriendRequest(recipient,sender,id,accept,outcome);
    }
    shared::contracts::Result ListContactPage(std::string_view id,std::string_view after,
        std::vector<std::string>& ids,bool& more,std::vector<std::int64_t>* keys)override{
        if(mailbox->rejectStorage){
            if(keys)keys->clear();
            ids.clear();
            more=false;
            return shared::contracts::Result::Failure(shared::contracts::ErrorCode::Internal,"fixture storage rejection");
        }
        return delegate->ListContactPage(id,after,ids,more,keys);
    }
    shared::contracts::Result HasContact(std::string_view id,std::string_view peer,
        std::int64_t key,bool& found)override{
        found=false;
        if(mailbox->rejectStorage)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::Internal,"fixture storage rejection");
        return delegate->HasContact(id,peer,key,found);
    }
    shared::contracts::Result RemoveContact(std::string_view id,std::string_view peer,
        std::int64_t key,bool& removed)override{
        removed=false;
        if(mailbox->rejectStorage)return shared::contracts::Result::Failure(
            shared::contracts::ErrorCode::Internal,"fixture storage rejection");
        return delegate->RemoveContact(id,peer,key,removed);
    }
    shared::contracts::Result LoadSecurityEvents(std::vector<AuthSecurityEventRecord>& rows)override{return delegate->LoadSecurityEvents(rows);}
    shared::contracts::Result AppendSecurityEvent(const AuthSecurityEventRecord& row)override{return delegate->AppendSecurityEvent(row);}
};
class Email final:public IEmailProvider {
    std::shared_ptr<Mailbox> mailbox;
public:
    explicit Email(std::shared_ptr<Mailbox> value):mailbox(std::move(value)){}
    bool IsConfigured()const override{return true;}
    EmailSendResult SendToken(std::string_view,std::string_view purpose,std::string_view token,std::chrono::seconds)override{
        const bool ok=mailbox->Deliver(purpose,token,true);
        return {ok,ok?"fixture-email":"",{},ok?"accepted":"fixture rejected delivery"};
    }
};
class Sms final:public ISmsProvider {
    std::shared_ptr<Mailbox> mailbox;
public:
    explicit Sms(std::shared_ptr<Mailbox> value):mailbox(std::move(value)){}
    bool IsConfigured()const override{return true;}
    SmsSendResult SendOtp(std::string_view,std::string_view purpose,std::string_view code,std::chrono::seconds)override{
        const bool ok=mailbox->Deliver(purpose,code,false);
        return {ok,ok?"fixture-sms":"",{},ok?"accepted":"fixture rejected delivery"};
    }
};
}
int main(int argc,char** argv){
    _putenv_s("LUMALIVE_AUTH_ENV","test");
    _putenv_s("LUMALIVE_AUTH_TLS_CERT_FILE","");
    _putenv_s("LUMALIVE_AUTH_TLS_KEY_FILE","");
    auto mailbox=std::make_shared<Mailbox>();
    auto store=std::make_unique<Store>(mailbox);
    auto* fixture=store.get();
    auto server=CreateAuthService(std::move(store),std::make_unique<Email>(mailbox),std::make_unique<Sms>(mailbox));
    const auto port=static_cast<unsigned short>(argc>1?std::stoi(argv[1]):19241);
    if(!server->StartOnPort(port).IsOk())return 1;
    std::cout<<server->Port()<<std::endl;
    // Only this test executable exposes synthetic delivery through its private stdin/stdout pipe.
    for(std::string line;std::getline(std::cin,line)&&!line.empty();){
        constexpr std::string_view prefix="seed-contacts ";
        if(line.starts_with(prefix))
            std::cout<<(fixture->SeedContacts(line.substr(prefix.size()))?"OK":"FAILED")<<std::endl;
        else if(line=="seed-previous-pages"||line=="insert-previous-contact"||line=="empty-previous-tail")
            std::cout<<(fixture->PreviousPageContacts(line)?"OK":"FAILED")<<std::endl;
        else std::cout<<mailbox->Command(line)<<std::endl;
    }
    server->Stop();return 0;
}
