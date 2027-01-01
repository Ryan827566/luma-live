#include "AccountPanel.hpp"
#include "AccountConnectionSettings.hpp"
#include "IAccountService.hpp"
#include "contracts/auth/AuthWire.hpp"
#include "UiTheme.hpp"
#include "UiAccessibility.hpp"
#include "TranscriptView.hpp"
#include "PhoneRegion.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <ctime>
#include <vector>

namespace luma::client::ui::preview {
namespace {
using Service = luma::client::account::IAccountService;
using Result = luma::client::account::OperationResult;
enum class Page { Login, Register, Recovery, Profile, Security, Devices, Service };
enum class Action { None, Connect, Login, Register, RequestReset, Reset, Profile, Logout,
    Refresh, Validate, RequestEmail, VerifyEmail, RequestPhone, VerifyPhone, PhoneCode, PhoneLogin,
    Password, EnableMfa, DisableMfa, Sessions, Revoke, RevokeOthers, Events, Delete,
    FindUser, SendFriendRequest, IncomingRequests, AcceptRequest, RejectRequest, Contacts, NextContacts, PreviousContacts, RemoveContact, OpenContactCall };
using IncomingRequest = luma::client::account::IncomingFriendRequest;
using IncomingRequests = std::vector<IncomingRequest>;
struct ContactPage {
    std::vector<contracts::auth::PublicUserProfile> users;
    std::uint64_t number{}; // Zero until the first page has been loaded.
    bool hasMore{},legacyLimit{};
    std::vector<std::int64_t> relationshipIds;
    std::vector<std::string> callDirections;
    std::string_view Direction(size_t index)const{
        if(callDirections.size()!=users.size()||index>=users.size())return {};
        return callDirections[index];
    }
    const wchar_t* InvitePrefix(size_t index)const{
        const auto direction=Direction(index);
        if(direction=="incoming")return UiLabel(L"[通话邀请] ",L"[Incoming call] ");
        if(direction=="outgoing")return UiLabel(L"[已发出] ",L"[Invite sent] ");
        return L"";
    }
    bool CanManage()const{
        return number&&!legacyLimit&&!users.empty()&&relationshipIds.size()==users.size()&&
            std::all_of(relationshipIds.begin(),relationshipIds.end(),[](auto id){return id>0;});
    }
};
bool IsContactPaging(Action action){return action==Action::NextContacts||action==Action::PreviousContacts;}
bool IsContactAction(Action action){return action==Action::Contacts||IsContactPaging(action);}
bool IsContactPageAction(Action action){
    return IsContactAction(action)||action==Action::RemoveContact||action==Action::OpenContactCall;
}
bool IsDecision(Action action){return action==Action::AcceptRequest||action==Action::RejectRequest;}
bool IsLookupAction(Action action){
    return action==Action::FindUser||action==Action::SendFriendRequest||action==Action::IncomingRequests||
        IsDecision(action)||IsContactPageAction(action);
}
constexpr int TabBase=2100, FieldBase=2120, LabelBase=2140, Primary=2160, Secondary=2161,
    Third=2162, Status=2163, Detail=2164, Mode=2165, Confirm=2166, Cancel=2167, Reveal=2168,
    RegisterLink=2170, RecoveryLink=2171, BackLink=2172, MethodLink=2173, MfaLink=2174, ResetCodeLink=2175, MoreLink=2176, Country=2177,
    RequestPicker=2178, AcceptRequest=2179, RejectRequest=2180, ContactPicker=2181, RemoveContactButton=2182, ContactCallButton=2183,
    PreviousContactsButton=2184;
std::wstring Wide(const std::string& text) {
    if(text.empty())return {};
    const int n=MultiByteToWideChar(CP_UTF8,0,text.data(),int(text.size()),nullptr,0);
    std::wstring out(n,L'\0');MultiByteToWideChar(CP_UTF8,0,text.data(),int(text.size()),out.data(),n);return out;
}
std::wstring Text(HWND control) {
    const int n=GetWindowTextLengthW(control);std::wstring out(size_t(n)+1,L'\0');
    const int copied=GetWindowTextW(control,out.data(),n+1);out.resize(std::max(0,copied));return out;
}
std::string Part(const std::string& value,const std::string& key,const std::string& end=" ") {
    const auto pos=value.find(key);if(pos==std::string::npos)return {};
    const auto start=pos+key.size();return value.substr(start,value.find(end,start)-start);
}
LRESULT CALLBACK SubmitEdit(HWND h,UINT m,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR){
    if(m==WM_IME_STARTCOMPOSITION)SetPropW(h,L"LumaAccountComposing",HANDLE(1));
    if(m==WM_IME_ENDCOMPOSITION)RemovePropW(h,L"LumaAccountComposing");
    if(m==WM_GETDLGCODE&&l&&reinterpret_cast<MSG*>(l)->message==WM_KEYDOWN&&reinterpret_cast<MSG*>(l)->wParam==VK_RETURN)
        return DefSubclassProc(h,m,w,l)|DLGC_WANTMESSAGE;
    if(m==WM_KEYDOWN&&w==VK_RETURN&&!GetPropW(h,L"LumaAccountComposing")){
        if(!(l&(LPARAM(1)<<30)))PostMessageW(GetParent(h),WM_COMMAND,Primary,0);
        return 0;
    }
    if(m==WM_NCDESTROY){RemovePropW(h,L"LumaAccountComposing");RemoveWindowSubclass(h,SubmitEdit,id);}
    return DefSubclassProc(h,m,w,l);
}
const wchar_t* ErrorLabel(const std::string& error) {
    if(error=="already_friends")return UiLabel(L"你们已经是好友。",L"You are already friends.");
    if(error=="request_not_found")return UiLabel(L"该申请已失效，请刷新列表。",L"This request is no longer pending. Refresh the list.");
    if(error=="self_request")return UiLabel(L"不能向自己发送好友申请。",L"You cannot send a friend request to yourself.");
    if(error=="storage_failed")return UiLabel(L"服务暂时无法处理好友申请，请稍后重试。",L"The service could not process friend requests. Try again later.");
    if(error=="access_token_expired")return UiLabel(L"登录状态已失效，请重新登录。",L"Your session is no longer valid. Sign in again.");
    if(error=="invalid_user_id")return UiLabel(L"用户 ID 需为 1–128 个 ASCII 可见字符，不能包含空格或 |。",L"Use 1–128 visible ASCII characters for the user ID, without spaces or |.");
    if(error=="user_not_found")return UiLabel(L"未找到该用户，请检查用户 ID。",L"User not found. Check the user ID.");
    if(error=="profile_unavailable")return UiLabel(L"暂时无法显示该用户的公开资料。",L"This public profile is currently unavailable.");
    if(error=="invalid_response")return UiLabel(L"账户服务返回了无效信息，请重新连接后再试。",L"The account service returned invalid data. Reconnect and try again.");
    if(error=="tls_configuration"||error=="tls_failed")return UiLabel(L"账户服务的安全连接不可用，请联系服务管理员。",L"A secure account connection is unavailable. Contact your administrator.");
    if(error=="storage_error")return UiLabel(L"服务器暂时无法保存账户信息，请稍后重试。",L"The server could not save your account. Please try again later.");
    if(error=="invalid_registration")return UiLabel(L"注册信息未通过验证，请检查用户名和邮箱。",L"Check your username and email before registering.");
    if(error=="email_delivery_failed")return UiLabel(L"邮件暂时无法发送，请稍后重试或联系服务管理员。",L"The service could not send the email. Try again later or contact your administrator.");
    if(error=="sms_delivery_failed")return UiLabel(L"短信暂时无法发送，请稍后重试或联系服务管理员。",L"The service could not send the text message. Try again later or contact your administrator.");
    if(error=="invalid_challenge")return UiLabel(L"账户服务返回了无效的认证信息，已断开连接。请联系服务管理员。",L"The account service returned invalid authentication data. Disconnected; contact your administrator.");
    if(error.find("invalid_credentials")!=std::string::npos)return UiLabel(L"账户或密码不正确。",L"The account or password is incorrect.");
    if(error.find("locked")!=std::string::npos||error.find("rate_limit")!=std::string::npos)return UiLabel(L"尝试次数过多，请稍后再试。",L"Too many attempts. Please try again later.");
    if(error.find("mfa")!=std::string::npos||error.find("recovery code")!=std::string::npos)return UiLabel(L"请输入有效的身份验证器代码或恢复码。",L"Enter a valid authenticator or recovery code.");
    if(error.find("exists")!=std::string::npos||error.find("taken")!=std::string::npos)return UiLabel(L"用户名、邮箱或手机号已被使用。",L"That username, email or phone number is already in use.");
    if(error.find("session")!=std::string::npos||error.find("authenticated")!=std::string::npos)return UiLabel(L"登录状态已失效，请重新登录。",L"Your session is no longer valid. Sign in again.");
    if(error.find("connect")!=std::string::npos||error.find("send failed")!=std::string::npos||error.find("receive failed")!=std::string::npos||error.find("timeout")!=std::string::npos)return UiLabel(L"暂时无法连接账户服务，请稍后重试。",L"Unable to reach the account service. Please try again later.");
    if(error.find("IPv4")!=std::string::npos)return UiLabel(L"请输入有效的服务器 IPv4 地址。",L"Enter a valid server IPv4 address.");
    if(error.find("token")!=std::string::npos||error.find("challenge")!=std::string::npos||error.find("code")!=std::string::npos)return UiLabel(L"验证码无效或已过期，请重新获取。",L"The verification code is invalid or expired. Request a new one.");
    return UiLabel(L"操作未完成，请检查填写的信息后重试。",L"Unable to complete the action. Check your information and try again.");
}
const wchar_t* FriendRequestLabel(const std::string& status){
    if(status=="created")return UiLabel(L"好友申请已发送，等待对方回复。",L"Friend request sent. Waiting for a response.");
    if(status=="already_pending")return UiLabel(L"你已发送过好友申请，正在等待对方回复。",L"Your friend request is already pending.");
    if(status=="incoming_pending")return UiLabel(L"对方已向你发送好友申请。",L"This user has already sent you a friend request.");
    return ErrorLabel("invalid_response");
}
const wchar_t* SuccessLabel(Action action) {
    switch(action){
    case Action::Connect:return UiLabel(L"已连接账户服务。",L"Connected to the account service.");
    case Action::Login:case Action::PhoneLogin:return UiLabel(L"登录成功。",L"You are signed in.");
    case Action::Register:return UiLabel(L"账户创建成功，请使用新账户登录。",L"Your account is ready. Sign in to continue.");
    case Action::RequestReset:return UiLabel(L"如账户存在，请查收重置邮件。",L"If the account exists, check your email for a reset code.");
    case Action::RequestEmail:return UiLabel(L"验证邮件已发送，请输入邮件中的验证码。",L"Verification email sent. Enter the code from your email.");
    case Action::RequestPhone:return UiLabel(L"短信已发送，请输入收到的验证码。",L"Text message sent. Enter the code you receive.");
    case Action::PhoneCode:return UiLabel(L"如该手机号已绑定账户，请查收登录验证码。",L"If this phone number is linked to an account, check for a sign-in code.");
    case Action::Logout:return UiLabel(L"已退出登录。",L"You are signed out.");
    case Action::Delete:return UiLabel(L"账户已删除。",L"Your account has been deleted.");
    case Action::AcceptRequest:return UiLabel(L"已同意好友申请。",L"Friend request accepted.");
    case Action::RejectRequest:return UiLabel(L"已拒绝好友申请。",L"Friend request rejected.");
    case Action::Contacts:return UiLabel(L"已刷新联系人。",L"Contacts refreshed.");
    case Action::NextContacts:return UiLabel(L"已加载下一页。",L"Next page loaded.");
    case Action::PreviousContacts:return UiLabel(L"已加载上一页。",L"Previous page loaded.");
    case Action::RemoveContact:return UiLabel(L"已解除好友关系。请刷新联系人。",L"Contact removed. Refresh to see your contacts.");
    case Action::IncomingRequests:return UiLabel(L"已刷新收到的好友申请。",L"Friend requests refreshed.");
    case Action::FindUser:return UiLabel(L"已找到用户。此查询不会添加联系人。",L"User found. This search does not add a contact.");
    case Action::Password:case Action::Reset:return UiLabel(L"密码已更新，请重新登录。",L"Password updated. Sign in again.");
    case Action::EnableMfa:return UiLabel(L"已启用双重验证。请保存右侧密钥和恢复码。",L"Two-step verification is on. Save the key and recovery codes on the right.");
    default:return UiLabel(L"已完成。",L"Done.");
    }
}
std::wstring EventText(const contracts::auth::SecurityEvent& event){
    struct Label{const char* code;const wchar_t* zh;const wchar_t* en;};
    static const Label labels[]={
        {"account_registered",L"账户已创建",L"Account created"},{"login_success",L"密码登录成功",L"Password sign-in succeeded"},
        {"login_failure",L"登录失败",L"Sign-in failed"},{"new_network",L"从新网络登录",L"Signed in from a new network"},
        {"logout",L"退出登录",L"Signed out"},{"session_refreshed",L"会话已续期",L"Session renewed"},
        {"profile_updated",L"资料已更新",L"Profile updated"},{"profile_email_changed",L"邮箱已修改",L"Email changed"},
        {"email_verification_requested",L"请求邮箱验证",L"Email verification requested"},{"email_verified",L"邮箱已验证",L"Email verified"},
        {"phone_verification_code_requested",L"请求手机验证",L"Phone verification requested"},{"phone_verified",L"手机已验证",L"Phone verified"},
        {"phone_verification_delivery_failed",L"验证短信发送失败",L"Verification message delivery failed"},
        {"phone_login_code_requested",L"请求登录短信",L"Sign-in code requested"},{"phone_login_delivery_failed",L"登录短信发送失败",L"Sign-in message delivery failed"},
        {"phone_login_success",L"短信登录成功",L"Text message sign-in succeeded"},{"phone_login_failure",L"短信登录失败",L"Text message sign-in failed"},
        {"password_changed",L"密码已修改",L"Password changed"},{"password_reset_requested",L"请求重置密码",L"Password reset requested"},
        {"password_reset_completed",L"密码已重置",L"Password reset completed"},{"password_reset_delivery_failed",L"重置邮件发送失败",L"Reset email delivery failed"},
        {"mfa_enabled",L"启用双重验证",L"Two-step verification enabled"},{"mfa_disabled",L"关闭双重验证",L"Two-step verification disabled"},
        {"session_revoked",L"移除登录设备",L"Device signed out"},{"other_sessions_revoked",L"退出其它设备",L"Other devices signed out"}
    };
    const wchar_t* label=UiLabel(L"账户安全活动",L"Account security activity");for(const auto& item:labels)if(event.type==item.code){label=UiLabel(item.zh,item.en);break;}
    const auto time=static_cast<std::time_t>(event.created_at_epoch_seconds);std::tm local{};wchar_t date[32]{};
    if(localtime_s(&local,&time)==0)std::wcsftime(date,32,L"%Y-%m-%d %H:%M",&local);
    return std::wstring(date)+L"\r\n"+label+L"\r\n\r\n";
}
struct LookupReply {
    std::uint64_t generation{};
    std::string owner,target,requestStatus;
    contracts::auth::PublicUserProfile profile;
    IncomingRequests requests;
    std::int64_t requestId{};
    ContactPage contacts;
    luma::client::account::ContactCallResult call;
};
struct Snapshot {
    Action action{};Result result;bool connected{},authenticated{};std::wstring settingsError;
    std::string connectedHost,requestedPhone;std::uint16_t connectedPort{};
    std::int64_t expires_at_epoch_seconds{};
    contracts::auth::UserProfile profile;contracts::auth::SecuritySummary security;
    std::vector<contracts::auth::DeviceSession> sessions;
    std::vector<contracts::auth::SecurityEvent> events;
    LookupReply lookup;
};
struct Worker {
    std::unique_ptr<Service> service{luma::client::account::CreateAccountService()};
    std::mutex mutex;std::optional<Snapshot> completed;
};
}

struct AccountPanel::Impl {
    HWND window{};HFONT body{},heading{};HBRUSH background{CreateSolidBrush(UiTheme::Background)},surface{CreateSolidBrush(UiTheme::Surface)};
    std::array<HWND,4> tabs{};std::array<Page,4> pages{};
    std::array<HWND,6> fields{},labels{};std::array<bool,6> secrets{};
    HWND primary{},secondary{},third{},status{},detail{},mode{},confirm{},cancel{},reveal{},country{};
    HWND requestPicker{},acceptRequest{},rejectRequest{};
    HWND contactPicker{},removeContact{},contactCall{},previousContacts{};
    std::function<bool()> canOpenCall;
    std::function<bool(const std::string&,const std::string&,const std::string&)> prepareCall;
    std::vector<PhoneRegion> regions;
    std::array<HWND,7> links{};
    std::shared_ptr<Worker> worker{std::make_shared<Worker>()};
    Snapshot state;Page page{Page::Login};Action first{},second{},thirdAction{},pending{};
    std::wstring statusText;std::string host{"127.0.0.1"};std::uint16_t port{9100};
    std::string phoneChallenge,verifyChallenge,phoneNumber,verifyNumber,pendingDevice;
    std::optional<contracts::auth::PublicUserProfile> foundUser;
    std::optional<IncomingRequests> incomingRequests;
    ContactPage contacts;
    // Only the after_id for pages 2 through the current page. Page 1 starts at "".
    std::vector<std::string> contactPageStarts;
    int selectedRequest{-1},selectedContact{-1};
    std::string requestStatus;
    std::uint64_t lookupGeneration{};
    bool busy{},validating{},error{},showPassword{};UINT dpi{96};ULONGLONG nextValidationAt{};
    bool showMfa{},showMethods{},resetCode{},smsCode{};
    int entranceTop{};
    int width{},height{},formX{},formWidth{},fieldCount{},section{},contentWidth{},detailX{};
    ~Impl(){Close();if(body)DeleteObject(body);if(heading)DeleteObject(heading);DeleteObject(background);DeleteObject(surface);}
    int S(int value)const{return MulDiv(value,int(dpi),96);}
    bool IsAuthenticated()const{return window&&state.connected&&state.authenticated&&state.expires_at_epoch_seconds>std::time(nullptr);}
    bool IsLookupPage()const{return page==Page::Profile&&section==1;}
    bool IsInboxPage()const{return page==Page::Profile&&section==2;}
    bool IsContactsPage()const{return page==Page::Profile&&section==3;}
    bool IsSocialPage()const{return IsLookupPage()||IsInboxPage()||IsContactsPage();}
    bool MatchesPage(Action action)const{
        if(IsContactPageAction(action))return IsContactsPage();
        if(action==Action::IncomingRequests||IsDecision(action))return IsInboxPage();
        return IsLookupPage();
    }
    const IncomingRequest* SelectedRequest()const{
        if(!IsInboxPage()||!IsAuthenticated()||!incomingRequests||selectedRequest<0||
           size_t(selectedRequest)>=incomingRequests->size()||
           SendMessageW(requestPicker,CB_GETCURSEL,0,0)!=selectedRequest)return nullptr;
        const auto& request=(*incomingRequests)[selectedRequest];
        if(request.request_id<=0||request.sender.user_id.empty()||request.sender.user_id==state.profile.user_id)return nullptr;
        return &request;
    }
    bool LegacyInbox()const{
        return incomingRequests&&std::any_of(incomingRequests->begin(),incomingRequests->end(),
            [](const IncomingRequest& r){return r.request_id<=0;});
    }
    bool HasSelectedContact()const{
        if(!IsContactsPage()||!IsAuthenticated()||!contacts.CanManage()||selectedContact<0||
           size_t(selectedContact)>=contacts.users.size()||
           SendMessageW(contactPicker,CB_GETCURSEL,0,0)!=selectedContact)return false;
        const auto& peer=contacts.users[selectedContact].user_id;
        return !state.profile.user_id.empty()&&peer!=state.profile.user_id&&contracts::auth::wire::valid_lookup_user_id(peer);
    }
    bool CanInviteContact()const{
        if(pending!=Action::None||!canOpenCall||!prepareCall||!HasSelectedContact())return false;
        const auto direction=contacts.Direction(selectedContact);
        return direction=="none"||direction=="incoming"||direction=="outgoing";
    }
    void PopulatePicker(HWND picker,size_t count,auto profileAt){
        // Preserve the exact server order. A failed insertion must never shift a decision to another row.
        for(size_t i=0;i<count;++i){
            const auto& user=profileAt(i);
            auto label=Wide(user.display_name);
            if(!label.empty())label+=L"  ";
            label+=L"("+Wide(user.user_id)+L")";
            if(picker==contactPicker)label.insert(0,contacts.InvitePrefix(i));
            if(SendMessageW(picker,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(label.c_str()))!=LRESULT(i)){
                SendMessageW(picker,CB_RESETCONTENT,0,0);break;
            }
        }
        SendMessageW(picker,CB_SETCURSEL,WPARAM(-1),0);
    }
    bool CanPageContacts()const{
        return IsContactsPage()&&IsAuthenticated()&&!state.profile.user_id.empty()&&
            !contacts.legacyLimit&&contacts.number&&contacts.number-1==contactPageStarts.size();
    }
    bool CanAdvanceContacts()const{
        return CanPageContacts()&&contacts.hasMore&&!contacts.users.empty();
    }
    bool CanGoBackContacts()const{
        // Concurrent removals can leave a valid last page with no rows.
        return CanPageContacts()&&!contactPageStarts.empty();
    }
    bool CanSendRequest()const{
        return IsLookupPage()&&IsAuthenticated()&&foundUser&&requestStatus.empty()&&
            !state.profile.user_id.empty()&&foundUser->user_id!=state.profile.user_id&&
            foundUser->user_id==UiUtf8(Text(fields[0]).c_str());
    }
    void ClearLookup(Action next=Action::None){
        ++lookupGeneration;foundUser.reset();requestStatus.clear();incomingRequests.reset();contacts={};
        if(!IsContactPaging(next))contactPageStarts.clear();
        selectedRequest=selectedContact=-1;
        if(pending==Action::RemoveContact){
            pending=Action::None;
            if(window){ShowWindow(confirm,SW_HIDE);ShowWindow(cancel,SW_HIDE);EnableWindow(mode,!busy);}
        }
        if(!window)return;
        if(contactPicker){
            SendMessageW(contactPicker,CB_RESETCONTENT,0,0);
            EnableWindow(contactPicker,FALSE);EnableWindow(removeContact,FALSE);EnableWindow(contactCall,FALSE);
            SetWindowTextW(contactCall,UiLabel(L"邀请通话",L"Invite to call"));
        }
        if(requestPicker){
            SendMessageW(requestPicker,CB_RESETCONTENT,0,0);
            for(auto h:{requestPicker,acceptRequest,rejectRequest})EnableWindow(h,FALSE);
        }
        if(secondary&&(second==Action::SendFriendRequest||second==Action::NextContacts))EnableWindow(secondary,FALSE);
        if(previousContacts)EnableWindow(previousContacts,FALSE);
    }
    void HideLookup(){ClearLookup();if(detail&&IsSocialPage()){RefreshDetail();Notice(L"");}}
    void Close(){ClearLookup();if(window){DestroyWindow(window);window=nullptr;}worker.reset();}
    HWND Make(int id,const wchar_t* cls,const wchar_t* label,DWORD style=0) {
        auto h=CreateWindowExW(0,cls,label,WS_CHILD|WS_CLIPSIBLINGS|style,0,0,1,1,window,reinterpret_cast<HMENU>(INT_PTR(id)),GetModuleHandleW(nullptr),nullptr);
        SendMessageW(h,WM_SETFONT,reinterpret_cast<WPARAM>(body),TRUE);return h;
    }
    HWND Button(int id,const wchar_t* text){auto h=Make(id,L"BUTTON",text,WS_TABSTOP|BS_OWNERDRAW);UiTheme::InstallHover(h);return h;}
    void Fonts(){
        auto oldBody=body,oldHeading=heading;body=UiTheme::Font(S(14));heading=UiTheme::Font(S(25),600);
        if(window)EnumChildWindows(window,[](HWND h,LPARAM f)->BOOL{SendMessageW(h,WM_SETFONT,WPARAM(f),TRUE);return TRUE;},reinterpret_cast<LPARAM>(body));
        if(oldBody)DeleteObject(oldBody);if(oldHeading)DeleteObject(oldHeading);
    }
    void Open(HWND owner){
        if(window){ShowWindow(window,SW_SHOW);return;}
        WNDCLASSW wc{};wc.hInstance=GetModuleHandleW(nullptr);wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.lpfnWndProc=Proc;wc.lpszClassName=L"LumaAccountPage";RegisterClassW(&wc);
        dpi=GetDpiForWindow(owner);Fonts();window=CreateWindowExW(WS_EX_CONTROLPARENT,L"LumaAccountPage",UiLabel(L"账户",L"Account"),WS_CHILD|WS_CLIPCHILDREN,0,0,1,1,owner,nullptr,wc.hInstance,this);
        for(int i=0;i<4;++i)tabs[i]=Button(TabBase+i,L"");
        mode=Make(Mode,L"COMBOBOX",L"",WS_TABSTOP|CBS_DROPDOWNLIST|CBS_OWNERDRAWFIXED|CBS_HASSTRINGS|WS_VSCROLL);UiTheme::InstallCombo(mode);
        SetAccessibleName(mode,UiLabel(L"账户操作方式",L"Account action"));
        country=Make(Country,L"COMBOBOX",L"",WS_TABSTOP|CBS_DROPDOWNLIST|CBS_OWNERDRAWFIXED|CBS_HASSTRINGS|WS_VSCROLL);UiTheme::InstallCombo(country);
        SetAccessibleName(country,UiLabel(L"国家或地区区号",L"Country or region calling code"));
        regions=DefaultRegions();for(const auto& region:regions)SendMessageW(country,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(region.label.c_str()));
        SendMessageW(country,CB_SETCURSEL,DefaultPhoneRegionIndex(regions),0);
        for(int i=0;i<6;++i){labels[i]=Make(LabelBase+i,L"STATIC",L"");fields[i]=Make(FieldBase+i,L"EDIT",L"",WS_TABSTOP|WS_BORDER|ES_AUTOHSCROLL);UiTheme::InstallEdit(fields[i]);SetWindowSubclass(fields[i],SubmitEdit,8,0);SendMessageW(fields[i],EM_SETLIMITTEXT,1024,0);}
        reveal=Button(Reveal,UiLabel(L"显示密码",L"Show password"));primary=Button(Primary,L"");
        // Keep Tab order Refresh, Previous, Next and isolate late clicks from profile actions.
        previousContacts=Button(PreviousContactsButton,UiLabel(L"上一页",L"Previous page"));
        secondary=Button(Secondary,L"");third=Button(Third,L"");
        requestPicker=Make(RequestPicker,L"COMBOBOX",L"",WS_TABSTOP|CBS_DROPDOWNLIST|CBS_OWNERDRAWFIXED|CBS_HASSTRINGS|WS_VSCROLL);
        UiTheme::InstallCombo(requestPicker);SetAccessibleName(requestPicker,UiLabel(L"选择一条好友申请",L"Select a friend request"));
        acceptRequest=Button(AcceptRequest,UiLabel(L"同意",L"Accept"));rejectRequest=Button(RejectRequest,UiLabel(L"拒绝",L"Reject"));
        SetAccessibleName(acceptRequest,UiLabel(L"同意所选好友申请",L"Accept selected friend request"));
        SetAccessibleName(rejectRequest,UiLabel(L"拒绝所选好友申请",L"Reject selected friend request"));
        contactPicker=Make(ContactPicker,L"COMBOBOX",L"",WS_TABSTOP|CBS_DROPDOWNLIST|CBS_OWNERDRAWFIXED|CBS_HASSTRINGS|WS_VSCROLL);
        UiTheme::InstallCombo(contactPicker);SetAccessibleName(contactPicker,UiLabel(L"选择本页联系人",L"Select a contact on this page"));
        contactCall=Button(ContactCallButton,UiLabel(L"邀请通话",L"Invite to call"));
        removeContact=Button(RemoveContactButton,UiLabel(L"解除好友关系",L"Remove contact"));
        detail=Make(Detail,L"EDIT",L"",WS_TABSTOP|ES_MULTILINE|ES_READONLY|ES_AUTOVSCROLL|WS_VSCROLL|WS_BORDER);UiTheme::InstallEdit(detail);SetAccessibleName(detail,UiLabel(L"账户详情",L"Account details"));
        status=Make(Status,L"STATIC",L"",SS_LEFT|SS_NOPREFIX);confirm=Button(Confirm,UiLabel(L"确认操作",L"Confirm"));cancel=Button(Cancel,UiLabel(L"取消",L"Cancel"));
        const wchar_t* linkLabels[]={UiLabel(L"注册",L"Register"),UiLabel(L"忘记密码？",L"Forgot password?"),UiLabel(L"返回登录",L"Back to sign in"),UiLabel(L"短信登录",L"Text message sign-in"),UiLabel(L"双重验证码",L"Two-step code"),UiLabel(L"我已有重置验证码",L"I have a reset code"),UiLabel(L"其它登录方式",L"Other sign-in options")};
        for(int i=0;i<7;++i)links[i]=Button(RegisterLink+i,linkLabels[i]);
        ShowWindow(detail,SW_SHOW);ShowWindow(status,SW_HIDE);
        SendMessageW(detail,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(S(12),S(12)));
        AccountConnectionSettings saved;std::wstring settingsError;
        const bool loaded=LoadAccountConnectionSettings(saved,settingsError);host=saved.host;port=saved.port;
        SetTimer(window,1,80,nullptr);Configure();if(!loaded)Notice(settingsError.c_str(),true);ShowWindow(window,SW_SHOW);
    }
    void Field(int i,const wchar_t* label,const std::wstring& value=L"",bool secret=false){
        ++fieldCount;secrets[i]=secret;SetWindowTextW(labels[i],label);SetAccessibleName(fields[i],label);SetWindowTextW(fields[i],value.c_str());
        SendMessageW(fields[i],EM_SETPASSWORDCHAR,secret?L'\x25cf':0,0);ShowWindow(fields[i],SW_SHOW);ShowWindow(labels[i],SW_SHOW);
    }
    void Buttons(Action a,const wchar_t* al,Action b=Action::None,const wchar_t* bl=L"",Action c=Action::None,const wchar_t* cl=L""){
        first=a;second=b;thirdAction=c;SetWindowTextW(primary,al);SetWindowTextW(secondary,bl);SetWindowTextW(third,cl);
        ShowWindow(primary,a==Action::None?SW_HIDE:SW_SHOW);ShowWindow(secondary,b==Action::None?SW_HIDE:SW_SHOW);ShowWindow(third,c==Action::None?SW_HIDE:SW_SHOW);
    }
    void Configure(){
        ClearLookup();
        pending=Action::None;showPassword=false;fieldCount=0;
        SetWindowTextW(reveal,UiLabel(L"显示密码",L"Show password"));
        for(int i=0;i<6;++i){SetWindowTextW(fields[i],L"");secrets[i]=false;ShowWindow(fields[i],SW_HIDE);ShowWindow(labels[i],SW_HIDE);}
        ShowWindow(confirm,SW_HIDE);ShowWindow(cancel,SW_HIDE);ShowWindow(reveal,SW_HIDE);ShowWindow(mode,SW_HIDE);ShowWindow(country,SW_HIDE);
        if(state.authenticated){pages={Page::Profile,Page::Security,Page::Devices,Page::Service};const wchar_t* names[]={UiLabel(L"个人资料",L"Profile"),UiLabel(L"账户安全",L"Security"),UiLabel(L"登录设备",L"Devices"),UiLabel(L"服务连接",L"Connection")};for(int i=0;i<4;++i)SetWindowTextW(tabs[i],names[i]);}
        else{pages={Page::Login,Page::Register,Page::Recovery,Page::Service};const wchar_t* names[]={UiLabel(L"登录",L"Sign in"),UiLabel(L"注册",L"Register"),UiLabel(L"找回密码",L"Reset password"),UiLabel(L"服务连接",L"Connection")};for(int i=0;i<4;++i)SetWindowTextW(tabs[i],names[i]);}
        for(auto tab:tabs)ShowWindow(tab,state.authenticated?SW_SHOW:SW_HIDE);
        for(auto link:links)ShowWindow(link,SW_HIDE);
        for(auto h:{requestPicker,acceptRequest,rejectRequest})ShowWindow(h,IsInboxPage()?SW_SHOW:SW_HIDE);
        for(auto h:{previousContacts,contactPicker,contactCall,removeContact})ShowWindow(h,IsContactsPage()?SW_SHOW:SW_HIDE);
        ShowWindow(status,statusText.empty()?SW_HIDE:SW_SHOW);
        ShowWindow(detail,state.authenticated?SW_SHOW:SW_HIDE);
        auto setModes=[&](std::initializer_list<const wchar_t*> names){SendMessageW(mode,CB_RESETCONTENT,0,0);for(auto name:names)SendMessageW(mode,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(name));SendMessageW(mode,CB_SETCURSEL,section,0);ShowWindow(mode,SW_SHOW);};
        switch(page){
        case Page::Login:
            if(section==0){Field(0,UiLabel(L"用户名或邮箱",L"Username or email"));Field(1,UiLabel(L"密码",L"Password"),L"",true);Buttons(Action::Login,UiLabel(L"登录",L"Sign in"));}
            else{Field(0,UiLabel(L"手机号",L"Phone number"));ShowWindow(country,SW_SHOW);if(smsCode)Field(1,UiLabel(L"短信验证码",L"Text message code"));Buttons(smsCode?Action::PhoneLogin:Action::None,UiLabel(L"登录",L"Sign in"),Action::PhoneCode,smsCode?UiLabel(L"重新发送",L"Resend code"):UiLabel(L"获取验证码",L"Send code"));}
            if(showMfa)Field(2,UiLabel(L"双重验证码或恢复码",L"Two-step or recovery code"));
            if(section==0){
                for(int i:{0,1,6})ShowWindow(links[i],SW_SHOW);
                ShowWindow(links[3],showMethods?SW_SHOW:SW_HIDE);ShowWindow(links[4],showMethods&&!showMfa?SW_SHOW:SW_HIDE);
            }else ShowWindow(links[3],SW_SHOW);
            SetWindowTextW(links[3],section==0?UiLabel(L"短信登录",L"Text message sign-in"):UiLabel(L"密码登录",L"Password sign-in"));break;
        case Page::Register:
            Field(0,UiLabel(L"用户名",L"Username"));Field(1,UiLabel(L"邮箱",L"Email"));Field(3,UiLabel(L"密码",L"Password"),L"",true);Field(4,UiLabel(L"确认密码",L"Confirm password"),L"",true);Buttons(Action::Register,UiLabel(L"注册",L"Register"));ShowWindow(links[2],SW_SHOW);break;
        case Page::Recovery:
            if(!resetCode)Field(0,UiLabel(L"用户名或邮箱",L"Username or email"));
            if(resetCode){Field(1,UiLabel(L"邮件中的重置验证码",L"Reset code from your email"));Field(2,UiLabel(L"新密码",L"New password"),L"",true);Field(3,UiLabel(L"确认新密码",L"Confirm new password"),L"",true);}
            Buttons(resetCode?Action::Reset:Action::None,UiLabel(L"重置密码",L"Reset password"),resetCode?Action::None:Action::RequestReset,UiLabel(L"发送重置邮件",L"Send reset email"));
            ShowWindow(links[2],SW_SHOW);ShowWindow(links[5],resetCode?SW_HIDE:SW_SHOW);break;
        case Page::Profile:
            setModes({UiLabel(L"我的资料",L"My profile"),UiLabel(L"查找用户",L"Find user"),UiLabel(L"收到的申请",L"Incoming requests"),UiLabel(L"联系人",L"Contacts")});
            if(IsLookupPage()){
                Field(0,UiLabel(L"目标用户 ID",L"User ID to find"));
                Buttons(Action::FindUser,UiLabel(L"查询",L"Find user"),Action::SendFriendRequest,UiLabel(L"发送好友申请",L"Send friend request"));break;
            }
            if(IsInboxPage()){
                Buttons(Action::IncomingRequests,UiLabel(L"刷新申请",L"Refresh requests"));
                SetWindowTextW(labels[0],UiLabel(L"选择一条好友申请",L"Select a friend request"));ShowWindow(labels[0],SW_SHOW);break;
            }
            if(IsContactsPage()){
                Buttons(Action::Contacts,UiLabel(L"刷新联系人",L"Refresh contacts"),Action::NextContacts,UiLabel(L"下一页",L"Next page"));
                SetWindowTextW(labels[0],UiLabel(L"选择本页联系人",L"Select a contact on this page"));ShowWindow(labels[0],SW_SHOW);break;
            }
            Field(0,UiLabel(L"用户名",L"Username"),Wide(state.profile.username));Field(1,UiLabel(L"邮箱",L"Email"),Wide(state.profile.email));Field(2,UiLabel(L"显示名称",L"Display name"),Wide(state.profile.display_name));Field(3,UiLabel(L"头像地址（可选）",L"Avatar URL (optional)"),Wide(state.profile.avatar_url));Buttons(Action::Profile,UiLabel(L"保存资料",L"Save changes"),Action::Logout,UiLabel(L"退出登录",L"Sign out"),Action::Delete,UiLabel(L"删除账户",L"Delete account"));break;
        case Page::Security:
            setModes({UiLabel(L"邮箱验证",L"Verify email"),UiLabel(L"手机验证",L"Verify phone"),UiLabel(L"修改密码",L"Change password"),UiLabel(L"双重验证",L"Two-step verification"),UiLabel(L"安全记录",L"Security activity")});
            if(section==0){Field(0,UiLabel(L"邮件中的验证码",L"Code from your email"));Buttons(Action::VerifyEmail,UiLabel(L"验证邮箱",L"Verify email"),Action::RequestEmail,UiLabel(L"发送验证邮件",L"Send email"));}
            if(section==1){Field(0,UiLabel(L"手机号（含国家区号）",L"Phone number with country code"),Wide(state.profile.phone));Field(1,UiLabel(L"短信验证码",L"Text message code"));Buttons(Action::VerifyPhone,UiLabel(L"验证手机",L"Verify phone"),Action::RequestPhone,UiLabel(L"获取验证码",L"Send code"));}
            if(section==2){Field(0,UiLabel(L"当前密码",L"Current password"),L"",true);Field(1,UiLabel(L"新密码",L"New password"),L"",true);Field(2,UiLabel(L"确认新密码",L"Confirm new password"),L"",true);Buttons(Action::Password,UiLabel(L"更新密码",L"Update password"));}
            if(section==3){Field(0,UiLabel(L"关闭时输入恢复码",L"Recovery code to turn off"),L"",true);Buttons(state.security.mfa_enabled?Action::DisableMfa:Action::EnableMfa,state.security.mfa_enabled?UiLabel(L"关闭双重验证",L"Turn off verification"):UiLabel(L"启用双重验证",L"Turn on verification"));}break;

        case Page::Devices:
            ShowWindow(mode,SW_SHOW);SendMessageW(mode,CB_RESETCONTENT,0,0);for(const auto& device:state.sessions){auto name=Wide(device.device_name)+(device.current?UiLabel(L"（当前设备）",L" (this device)"):L"");SendMessageW(mode,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(name.c_str()));}SendMessageW(mode,CB_SETCURSEL,0,0);
            Buttons(Action::Sessions,UiLabel(L"刷新设备",L"Refresh devices"),Action::Revoke,UiLabel(L"移除所选设备",L"Remove selected"),Action::RevokeOthers,UiLabel(L"退出其它设备",L"Sign out others"));break;
        case Page::Service:
            Field(0,UiLabel(L"账户服务器地址",L"Account server address"),Wide(host));Field(1,UiLabel(L"端口",L"Port"),std::to_wstring(port));Buttons(Action::Connect,UiLabel(L"连接服务",L"Connect"),state.authenticated?Action::Refresh:Action::None,UiLabel(L"刷新会话",L"Refresh session"));break;
        }
        if(page==Page::Security&&section==4)Buttons(Action::Events,UiLabel(L"刷新安全记录",L"Refresh activity"));
        ShowWindow(reveal,std::any_of(secrets.begin(),secrets.end(),[](bool value){return value;})?SW_SHOW:SW_HIDE);
        RefreshDetail();Layout();Enable();
    }
    const wchar_t* SocialCaption()const{
        if(IsInboxPage())return SelectedRequest()?UiLabel(L"所选发件人",L"Selected sender"):UiLabel(L"收到的好友申请",L"Incoming friend requests");
        if(IsContactsPage())return UiLabel(L"联系人（每页最多 100 人）",L"Contacts (up to 100 per page)");
        return UiLabel(L"用户查询结果",L"User search result");
    }
    void RefreshDetail(){
        std::wstring text;
        SetAccessibleName(detail,IsSocialPage()?SocialCaption():UiLabel(L"账户详情",L"Account details"));
        auto appendUser=[&](const contracts::auth::PublicUserProfile& user,const wchar_t* prefix=L""){
            if(!text.empty())text+=L"\r\n\r\n";
            text+=prefix;
            text+=user.display_name.empty()?UiLabel(L"未设置显示名称",L"No display name"):Wide(user.display_name);
            text+=L"\r\n";text+=UiLabel(L"用户 ID",L"User ID");text+=L"\r\n"+Wide(user.user_id);
        };
        if(IsLookupPage()){
            text=UiLabel(L"按用户 ID 查询公开资料。此功能仅查询，不会添加联系人。",L"Find a public profile by user ID. This search does not add a contact.");
            if(IsAuthenticated()&&foundUser){
                text=std::wstring(UiLabel(L"查询到的用户 ID",L"Found user ID"))+L"\r\n"+Wide(foundUser->user_id)+L"\r\n\r\n"+
                    UiLabel(L"显示名称",L"Display name")+L"\r\n"+Wide(foundUser->display_name)+L"\r\n\r\n";
                if(foundUser->user_id==state.profile.user_id)text+=UiLabel(L"这是你自己的资料。",L"This is your own profile.");
                else if(requestStatus.empty())text+=UiLabel(L"仅查询，未添加为联系人。",L"Search only. No contact has been added.");
                else text+=FriendRequestLabel(requestStatus);
            }
        }else if(IsInboxPage()){
            if(!IsAuthenticated()||!incomingRequests)text=UiLabel(L"点击刷新，查看收到的好友申请。",L"Refresh to see incoming friend requests.");
            else if(incomingRequests->empty())text=UiLabel(L"暂无待处理的好友申请。",L"No pending friend requests.");
            else if(const auto* selected=SelectedRequest())appendUser(selected->sender);
            else for(const auto& request:*incomingRequests)appendUser(request.sender);
        }else if(IsContactsPage()){
            if(!IsAuthenticated()||!contacts.number)text=UiLabel(L"点击刷新，查看你的联系人。",L"Refresh to see your contacts.");
            else if(contacts.users.empty())text=contacts.number==1?UiLabel(L"暂无联系人。",L"No contacts yet."):
                UiLabel(L"本页暂无联系人。可返回上一页或刷新。",L"No contacts on this page. Go back one page or refresh.");
            else for(size_t i=0;i<contacts.users.size();++i)appendUser(contacts.users[i],contacts.InvitePrefix(i));
        }else if(state.authenticated){text=Wide(state.profile.display_name)+L"\r\n"+Wide(state.profile.email)+L"\r\n\r\n";
            if(page==Page::Profile&&!state.profile.user_id.empty())text+=std::wstring(UiLabel(L"用户 ID",L"User ID"))+L"\r\n"+Wide(state.profile.user_id)+L"\r\n\r\n";
            text+=state.security.email_verified?UiLabel(L"邮箱已验证",L"Email verified"):UiLabel(L"邮箱未验证",L"Email not verified");text+=L"\r\n";
            text+=state.security.phone_verified?UiLabel(L"手机已验证",L"Phone verified"):UiLabel(L"手机未验证",L"Phone not verified");text+=L"\r\n";
            text+=state.security.mfa_enabled?UiLabel(L"双重验证已启用",L"Two-step verification on"):UiLabel(L"双重验证未启用",L"Two-step verification off");
            if(page==Page::Devices){text+=L"\r\n\r\n";for(const auto& device:state.sessions)text+=Wide(device.device_name)+L"\r\n"+Wide(device.remote_address)+L"\r\n\r\n";}
        }else text=UiLabel(L"登录后，即可使用视频通话、视频会议和 AI 助手。",L"Sign in to use video calls, meetings and your AI assistant.");
        if(page==Page::Service)text=UiLabel(L"输入管理员提供的 IPv4 地址和端口。连接成功后保存，下次自动填入。",L"Enter your administrator's server IPv4 address and port. A successful connection saves them for your next visit.");
        if(page==Page::Security&&section==4){text=UiLabel(L"安全记录（本地时间）\r\n\r\n",L"Security activity (local time)\r\n\r\n");for(const auto& event:state.events)text+=EventText(event);if(state.events.empty())text+=UiLabel(L"暂无记录。",L"No activity yet.");}
        SetWindowTextW(detail,text.c_str());UpdateTranscriptScrollbar(detail);if(state.authenticated)Layout();
    }
    void Move(HWND h,int x,int y,int w,int heightValue){MoveWindow(h,S(x),S(y),S(std::max(1,w)),S(heightValue),TRUE);}
    void Layout(){
        if(!window)return;RECT r{};GetClientRect(window,&r);width=MulDiv(r.right,96,int(dpi));height=MulDiv(r.bottom,96,int(dpi));
        if(!state.authenticated){
            // A focused entrance: one form, a primary action and contextual text links.
            // The compact Codex-style window is 560 DIP; the longest form fits at 560 high.
            formWidth=std::min(320,std::max(1,width-48));formX=(width-formWidth)/2;
            const int pitch=60;
            const bool phone=page==Page::Login&&section==1;
            const int footer=page==Page::Login?(phone?36:(showMethods?100:68)):(page==Page::Recovery&&!resetCode?68:36);
            int noticeHeight=24;
            if(!statusText.empty()){
                auto dc=GetDC(status);auto old=SelectObject(dc,body);RECT measured{0,0,S(formWidth),0};
                DrawTextW(dc,statusText.c_str(),-1,&measured,DT_CALCRECT|DT_WORDBREAK|DT_NOPREFIX);
                SelectObject(dc,old);ReleaseDC(status,dc);noticeHeight=std::max(24,MulDiv(measured.bottom,96,int(dpi))+2);
            }
            const int blockHeight=60+fieldCount*pitch+(phone?6:0)+8+36+8+noticeHeight+footer;
            entranceTop=std::max(8,(height-blockHeight)/2);
            int y=entranceTop+60,revealField=-1;
            for(int i=0;i<6;++i)if(secrets[i])revealField=i;
            for(int i=0;i<6;++i){
                if(!(GetWindowLongPtrW(fields[i],GWL_STYLE)&WS_VISIBLE))continue;
                Move(labels[i],formX,y,formWidth,20);
                const bool eye=i==revealField;
                const int prefix=phone&&i==0?112:0;
                if(prefix){Move(country,formX,y+22,104,240);UiTheme::SetComboDpi(country,dpi);}
                Move(fields[i],formX+prefix,y+22,formWidth-prefix,prefix?40:34);
                SendMessageW(fields[i],EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(S(8),S(eye?38:8)));
                if(eye){Move(reveal,formX+formWidth-32,y+25,28,28);SetWindowPos(reveal,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);}
                y+=pitch+(prefix?6:0);
            }
            const int actionY=y+8,half=(formWidth-8)/2;
            Move(primary,formX,actionY,second==Action::None?formWidth:half,36);
            Move(secondary,first==Action::None?formX:formX+half+8,actionY,first==Action::None?formWidth:half,36);
            const int statusY=actionY+44,linkY=statusY+noticeHeight;
            Move(status,formX,statusY,formWidth,noticeHeight);
            Move(links[0],formX,linkY,half,28);Move(links[1],formX+half+8,linkY,half,28);
            Move(links[2],formX,linkY,formWidth,28);Move(links[5],formX,linkY+32,formWidth,28);
            Move(links[6],formX,linkY+32,formWidth,28);
            Move(links[3],formX,linkY+64,half,28);Move(links[4],formX+half+8,linkY+64,half,28);
            if(phone)Move(links[3],formX,linkY,formWidth,28);
            if(page==Page::Recovery&&!resetCode){Move(links[5],formX,linkY,formWidth,28);Move(links[2],formX,linkY+32,formWidth,28);}
            InvalidateRect(window,nullptr,TRUE);return;
        }
        contentWidth=std::min(880,std::max(1,width-56));formX=(width-contentWidth)/2;
        formWidth=std::min(464,(contentWidth*57)/100);detailX=formX+formWidth+32;
        const int tabWidth=std::min(152,(contentWidth-24)/4);for(int i=0;i<4;++i)Move(tabs[i],formX+i*(tabWidth+8),96,tabWidth,36);
        int y=160;if(GetWindowLongPtrW(mode,GWL_STYLE)&WS_VISIBLE){Move(mode,formX,y,formWidth,180);UiTheme::SetComboDpi(mode,dpi);y+=44;}
        int revealField=-1;for(int i=0;i<fieldCount;++i)if(secrets[i])revealField=i;
        for(int i=0;i<fieldCount;++i){
            Move(labels[i],formX,y,formWidth,20);
            Move(fields[i],formX,y+22,formWidth,34);
            SendMessageW(fields[i],EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(S(8),S(i==revealField?38:8)));
            if(i==revealField){Move(reveal,formX+formWidth-32,y+25,28,28);SetWindowPos(reveal,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);}
            y+=60;
        }
        const int actionY=y+8,half=(formWidth-8)/2;
        const bool stackButtons=(IsLookupPage()&&half<168)||(IsContactsPage()&&half<144);
        int statusY=actionY+48;
        if(IsContactsPage()){
            if(formWidth>=400){
                const int pageWidth=(formWidth-16)*3/10;
                Move(primary,formX,actionY,formWidth-2*pageWidth-16,36);
                Move(previousContacts,formX+formWidth-2*pageWidth-8,actionY,pageWidth,36);
                Move(secondary,formX+formWidth-pageWidth,actionY,pageWidth,36);
            }else{
                Move(primary,formX,actionY,formWidth,36);
                Move(previousContacts,formX,actionY+44,half<120?formWidth:half,36);
                if(half<120)Move(secondary,formX,actionY+88,formWidth,36);
                else Move(secondary,formX+half+8,actionY+44,half,36);
                statusY+=half<120?88:44;
            }
        }else{
            Move(primary,formX,actionY,second==Action::None||stackButtons?formWidth:half,36);
            if(stackButtons)Move(secondary,formX,actionY+44,formWidth,36);
            else Move(secondary,formX+half+8,actionY,half,36);
            Move(third,formX,actionY+44,half,30);
            statusY=actionY+(stackButtons?92:thirdAction==Action::None?48:88);
        }
        if(IsInboxPage()||IsContactsPage()){
            Move(labels[0],formX,statusY,formWidth,20);
            const auto picker=IsContactsPage()?contactPicker:requestPicker;
            Move(picker,formX,statusY+22,formWidth,210);UiTheme::SetComboDpi(picker,dpi);
            if(IsContactsPage()){
                Move(contactCall,formX,statusY+70,stackButtons?formWidth:half,36);
                if(stackButtons){statusY+=44;Move(removeContact,formX,statusY+70,formWidth,36);}
                else Move(removeContact,formX+half+8,statusY+70,half,36);
            }
            else{Move(acceptRequest,formX,statusY+70,half,36);Move(rejectRequest,formX+half+8,statusY+70,half,36);}
            statusY+=118;
        }
        Move(status,formX,statusY,formWidth,52);Move(confirm,formX,statusY+60,half,34);Move(cancel,formX+half+8,statusY+60,half,34);
        const bool recordView=IsInboxPage()||IsContactsPage()||page==Page::Devices||(page==Page::Security&&(section==3||section==4));
        if(recordView)RemovePropW(detail,L"LumaQuietField");else SetPropW(detail,L"LumaQuietField",HANDLE(1));
        SendMessageW(detail,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(recordView?S(12):0,recordView?S(12):0));
        const int detailWidth=formX+contentWidth-detailX;
        int detailHeight=std::max(160,height-220);
        if(!recordView){
            // Size short account/service guidance to its wrapped text, not the whole page.
            auto dc=GetDC(detail);auto old=SelectObject(dc,body);RECT measured{0,0,S(std::max(1,detailWidth-28)),0};const auto text=Text(detail);
            DrawTextW(dc,text.c_str(),-1,&measured,DT_CALCRECT|DT_WORDBREAK|DT_EDITCONTROL|DT_NOPREFIX);
            SelectObject(dc,old);ReleaseDC(detail,dc);detailHeight=std::clamp(MulDiv(measured.bottom,96,int(dpi))+12,60,std::max(60,height-220));
        }
        Move(detail,detailX,192,detailWidth,detailHeight);UpdateTranscriptScrollbar(detail);
        InvalidateRect(window,nullptr,TRUE);
    }
    void Enable(){
        // Quiet session checks must not disable the focused input or clear edits.
        for(auto f:fields)EnableWindow(f,!busy||validating);for(auto t:tabs)EnableWindow(t,!busy);
        for(auto h:{primary,third,mode,country,reveal,confirm,cancel})EnableWindow(h,!busy);
        EnableWindow(previousContacts,!busy&&CanGoBackContacts());
        EnableWindow(secondary,!busy&&(second!=Action::SendFriendRequest||CanSendRequest())&&
            (second!=Action::NextContacts||CanAdvanceContacts()));
        EnableWindow(requestPicker,!busy&&IsInboxPage()&&IsAuthenticated()&&SendMessageW(requestPicker,CB_GETCOUNT,0,0)>0);
        const bool canDecide=!busy&&SelectedRequest();
        EnableWindow(acceptRequest,canDecide);EnableWindow(rejectRequest,canDecide);
        const bool canSelect=!busy&&pending==Action::None&&IsContactsPage()&&IsAuthenticated()&&
            contacts.CanManage()&&SendMessageW(contactPicker,CB_GETCOUNT,0,0)==LRESULT(contacts.users.size());
        EnableWindow(contactPicker,canSelect);EnableWindow(removeContact,canSelect&&HasSelectedContact());
        EnableWindow(contactCall,canSelect&&CanInviteContact());
        const auto direction=contacts.Direction(selectedContact);
        SetWindowTextW(contactCall,direction=="incoming"||direction=="outgoing"?
            UiLabel(L"打开邀请",L"Open invite"):UiLabel(L"邀请通话",L"Invite to call"));
        for(auto h:links)EnableWindow(h,!busy);
        if(pending!=Action::None)EnableWindow(mode,FALSE);
        if(validating)EnableWindow(reveal,TRUE);
        if(page==Page::Devices&&state.sessions.empty())EnableWindow(secondary,FALSE);
        SetWindowTextW(status,statusText.c_str());InvalidateRect(status,nullptr,TRUE);
    }
    void Notice(const wchar_t* text,bool failure=false){statusText=text;error=failure;SetWindowTextW(status,statusText.c_str());ShowWindow(status,statusText.empty()?SW_HIDE:SW_SHOW);if(!state.authenticated)Layout();InvalidateRect(status,nullptr,TRUE);}
    std::string LoginPhoneNumber()const{
        const auto selected=SendMessageW(country,CB_GETCURSEL,0,0);
        const auto number=NormalizePhoneNumber(Text(fields[0]),selected>=0&&size_t(selected)<regions.size()?regions[selected].prefix:L"");
        return UiUtf8(number.c_str());
    }
    void ResetSmsCode(){
        smsCode=false;showMfa=false;phoneChallenge.clear();phoneNumber.clear();
        for(int i:{1,2}){SetWindowTextW(fields[i],L"");secrets[i]=false;ShowWindow(fields[i],SW_HIDE);ShowWindow(labels[i],SW_HIDE);}
        fieldCount=1;Buttons(Action::None,UiLabel(L"登录",L"Sign in"),Action::PhoneCode,UiLabel(L"获取验证码",L"Send code"));
        Notice(L"");
    }
    void PhoneEdited(){
        if(!busy&&!state.authenticated&&page==Page::Login&&section==1&&smsCode&&LoginPhoneNumber()!=phoneNumber)ResetSmsCode();
    }
    void Entrance(Page next){
        // Only these two forms share a username/email field. Other pages reuse the same edit controls.
        const bool keepIdentity=!state.authenticated&&
            ((page==Page::Login&&section==0&&next==Page::Recovery)||
             (page==Page::Recovery&&!resetCode&&next==Page::Login));
        const auto identity=keepIdentity?Text(fields[0]):std::wstring{};
        page=next;section=0;showMfa=false;showMethods=false;resetCode=false;smsCode=false;phoneChallenge.clear();
        Notice(L"");Configure();
        if(!identity.empty())SetWindowTextW(fields[0],identity.c_str());
        SetFocus(fields[0]);
        if(!identity.empty())SendMessageW(fields[0],EM_SETSEL,0,-1);
    }
    bool CancelPending(){
        if(pending==Action::None){if(!state.authenticated&&!busy&&page!=Page::Login){Entrance(Page::Login);return true;}return false;}
        const auto previous=pending;pending=Action::None;pendingDevice.clear();
        ShowWindow(confirm,SW_HIDE);ShowWindow(cancel,SW_HIDE);Notice(UiLabel(L"已取消。",L"Cancelled."));Enable();
        SetFocus(previous==Action::RemoveContact?contactPicker:thirdAction==Action::Delete?third:secondary);return true;
    }
    bool Required(int i){if(Text(fields[i]).empty()){Notice(UiLabel(L"请填写必填信息。",L"Complete the required fields."),true);SetFocus(fields[i]);return false;}return true;}
    void Start(Action action,bool confirmed=false){
        if(busy||action==Action::None)return;
        std::string contactId;
        std::int64_t relationshipId{};
        std::uint64_t requestedPage=1;
        if(IsLookupAction(action)){
            if(!IsWindowVisible(window)||!MatchesPage(action))return;
            if(!IsAuthenticated()){HideLookup();Notice(ErrorLabel("invalid_session"),true);return;}
            if(action==Action::SendFriendRequest){
                // Also guard direct WM_COMMAND dispatch to a disabled button.
                if(!CanSendRequest())return;
            }else if(IsDecision(action)){
                if(!SelectedRequest())return;
            }else if(action==Action::OpenContactCall){
                if(!CanInviteContact()||!IsWindowEnabled(contactCall))return;
                if(!canOpenCall()){
                    Notice(UiLabel(L"当前无法打开通话，请结束正在进行的通话或会议后重试。",
                        L"Cannot open a call now. End any active call or meeting and try again."),true);
                    return;
                }
                contactId=contacts.users[selectedContact].user_id;
                relationshipId=contacts.relationshipIds[selectedContact];
            }else if(action==Action::RemoveContact){
                // Freeze the selected row while the prompt is open. Changing pages clears both.
                if(!HasSelectedContact()){if(confirmed)HideLookup();return;}
                contactId=contacts.users[selectedContact].user_id;
                if(!confirmed){
                    if(pending!=Action::None)return;
                    pending=action;
                    const auto prompt=UiLabel(L"确认解除与 ",L"Remove contact ")+Wide(contactId)+UiLabel(L" 的好友关系？",L"?");
                    Notice(prompt.c_str());Enable();ShowWindow(confirm,SW_SHOW);ShowWindow(cancel,SW_SHOW);SetFocus(cancel);return;
                }
                if(pending!=action||!IsWindowVisible(confirm))return;
                relationshipId=contacts.relationshipIds[selectedContact];
                ClearLookup();RefreshDetail();
            }else{
                // Drop the current rows and any pending removal before fetching fresh data.
                // Moving forward again uses the latest page's boundary.
                if(action==Action::NextContacts){
                    if(!CanAdvanceContacts())return;
                    contactPageStarts.push_back(contacts.users.back().user_id);
                }else if(action==Action::PreviousContacts){
                    if(!CanGoBackContacts())return;
                    contactPageStarts.pop_back();
                }
                if(IsContactPaging(action)){
                    if(!contactPageStarts.empty())contactId=contactPageStarts.back();
                    requestedPage=contactPageStarts.size()+1;
                }
                ClearLookup(action);RefreshDetail();
            }
        }
        if((action==Action::Delete||action==Action::Revoke||action==Action::RevokeOthers||action==Action::DisableMfa)&&!confirmed){
            std::wstring prompt=action==Action::Delete?UiLabel(L"删除账户后无法恢复，确认继续？",L"Deleting your account cannot be undone. Continue?"):UiLabel(L"确认执行此安全操作？",L"Confirm this security action?");
            if(action==Action::Revoke){const auto index=SendMessageW(mode,CB_GETCURSEL,0,0);if(index<0||size_t(index)>=state.sessions.size())return;pendingDevice=state.sessions[index].session_id;prompt=UiLabel(L"确认退出设备：",L"Sign out device: ")+Wide(state.sessions[index].device_name)+L"?";}
            pending=action;Notice(prompt.c_str());EnableWindow(mode,FALSE);ShowWindow(confirm,SW_SHOW);ShowWindow(cancel,SW_SHOW);SetFocus(cancel);return;
        }
        pending=Action::None;ShowWindow(confirm,SW_HIDE);ShowWindow(cancel,SW_HIDE);Enable();
        std::array<std::string,6> values;for(int i=0;i<6;++i)values[i]=UiUtf8(Text(fields[i]).c_str());
        if(action==Action::SendFriendRequest)values[0]=foundUser->user_id;
        if(IsContactPageAction(action))values[0]=std::move(contactId);
        std::int64_t requestId{};
        if(IsDecision(action)){
            const auto* selected=SelectedRequest();if(!selected)return;
            values[0]=selected->sender.user_id;requestId=selected->request_id;
        }
        if(action==Action::FindUser&&!contracts::auth::wire::valid_lookup_user_id(values[0])){
            Notice(ErrorLabel("invalid_user_id"),true);SetFocus(fields[0]);return;
        }
        auto required=[&](std::initializer_list<int> indices){for(int i:indices)if(!Required(i))return false;return true;};
        if((action==Action::Login&&!required({0,1}))||(action==Action::Register&&!required({0,1,3,4}))||(action==Action::Reset&&!required({1,2,3}))||(action==Action::Password&&!required({0,1,2}))||((action==Action::RequestReset||action==Action::RequestPhone||action==Action::PhoneCode||action==Action::VerifyEmail||action==Action::DisableMfa)&&!required({0})))return;
        if(action==Action::Register){
            auto invalid=[&](int field,const wchar_t* message){Notice(message,true);SetFocus(fields[field]);};
            const auto& name=values[0];
            if(name.size()<3||name.size()>32||name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-")!=std::string::npos){invalid(0,UiLabel(L"用户名需为 3–32 位字母、数字或 . _ -。",L"Use 3–32 letters, numbers, or . _ - for your username."));return;}
            const auto& email=values[1];const auto at=email.find('@');
            if(email.size()>254||at==std::string::npos||at==0||at+1==email.size()||email.find('@',at+1)!=std::string::npos||email.find_first_of(" \t\r\n")!=std::string::npos){invalid(1,UiLabel(L"请输入有效的邮箱地址。",L"Enter a valid email address."));return;}
            if(values[3].size()<8){invalid(3,UiLabel(L"密码太短，请使用更长的密码。",L"Your password is too short. Use a longer password."));return;}
            if(values[3].size()>128){invalid(3,UiLabel(L"密码太长，请缩短后重试。",L"Your password is too long. Shorten it and try again."));return;}
            values[2]=values[0];
        }
        if(action==Action::PhoneCode||action==Action::PhoneLogin){
            const auto number=LoginPhoneNumber();
            if(number.empty()){Notice(UiLabel(L"请选择国家区号并输入有效的手机号。",L"Choose a calling code and enter a valid phone number."),true);SetFocus(fields[0]);return;}
            values[0]=number;
        }
        if((action==Action::Register&&values[3]!=values[4])||(action==Action::Reset&&values[2]!=values[3])||(action==Action::Password&&values[1]!=values[2])){Notice(UiLabel(L"两次输入的密码不一致。",L"The passwords do not match."),true);return;}
        if(action==Action::Connect){
            if(!required({0,1}))return;
            if(values[1].find_first_not_of("0123456789")!=std::string::npos||values[1].size()>5){Notice(UiLabel(L"端口必须在 1–65535 之间。",L"Port must be between 1 and 65535."),true);return;}
            const auto number=std::stoul(values[1]);if(!number||number>65535){Notice(UiLabel(L"端口必须在 1–65535 之间。",L"Port must be between 1 and 65535."),true);return;}
        }
        auto challenge=action==Action::PhoneLogin?phoneChallenge:verifyChallenge;
        const auto challengeNumber=action==Action::PhoneLogin?phoneNumber:verifyNumber;
        if((action==Action::PhoneLogin||action==Action::VerifyPhone)&&(challenge.empty()||values[0]!=challengeNumber||!required({0,1}))){Notice(UiLabel(L"请为当前手机号重新获取验证码，再输入收到的代码。",L"Request a code for this phone number, then enter the code you receive."),true);return;}
        const std::string device=action==Action::Revoke?pendingDevice:std::string{};pendingDevice.clear();
        // A rejected resend must leave the previous, still-valid login code usable.
        if(action==Action::RequestPhone){verifyNumber=values[0];verifyChallenge.clear();}
        busy=true;Notice(UiLabel(L"正在处理，请稍候…",L"Working. Please wait…"));Enable();
        // Keep a masked password while a second-factor prompt is being resolved.
        // Configure clears every field on page changes, sign-in success and sign-out.
        for(int i=0;i<6;++i)if(secrets[i]&&action!=Action::Login)SetWindowTextW(fields[i],L"");
        auto shared=worker;const auto address=action==Action::Connect?values[0]:host;const auto servicePort=action==Action::Connect?static_cast<std::uint16_t>(std::stoul(values[1])):port;
        const auto requestGeneration=lookupGeneration;const auto requestOwner=state.profile.user_id;
        try{std::thread([shared,action,address,servicePort,values=std::move(values),challenge,device,requestGeneration,requestOwner,requestId,requestedPage,relationshipId]()mutable{
            Snapshot out;out.action=action;if(action==Action::PhoneCode)out.requestedPhone=values[0];auto& s=*shared->service;
            if(IsLookupAction(action)){
                out.lookup.generation=requestGeneration;out.lookup.owner=requestOwner;
                out.lookup.requestId=requestId;
                if(action!=Action::IncomingRequests&&!IsContactAction(action))out.lookup.target=values[0];
            }
            try{
                Result result{true,{}};
                if(action!=Action::Logout&&(action==Action::Connect||!s.IsRunning()))result=s.Connect(address,servicePort);
                // Renew a naturally expired access token before sending the user's operation.
                if(result.success&&action!=Action::Logout&&action!=Action::Refresh&&s.IsRunning()&&!s.IsAuthenticated()&&!s.Session().refresh_token.empty())result=s.RefreshSession();
                if(result.success&&IsLookupAction(action)&&(!s.IsAuthenticated()||s.Session().user.user_id!=requestOwner)){
                    s.Stop();result={false,"session expired","invalid_session"};
                }
                if(result.success){switch(action){
                case Action::Connect:break;
                case Action::Login:result=s.Login(values[0],values[1],"luma-studio","LumaLive Studio",values[2]);break;
                case Action::Register:result=s.Register(values[0],values[1],values[2],values[3]);break;
                case Action::RequestReset:result=s.RequestPasswordReset(values[0]);break;
                case Action::Reset:result=s.ResetPassword(values[1],values[2]);break;
                case Action::Profile:result=s.UpdateProfile(values[0],values[1],values[2],values[3]);break;
                case Action::FindUser:{auto lookup=s.FindUserById(values[0]);result=std::move(lookup.result);if(result.success)out.lookup.profile=std::move(lookup.profile);break;}
                case Action::SendFriendRequest:{
                    auto sent=s.SendFriendRequest(values[0]);result=std::move(sent.result);
                    if(result.success)out.lookup.requestStatus=std::move(sent.status);
                    break;
                }
                case Action::IncomingRequests:{
                    auto inbox=s.ListPendingFriendRequests();result=std::move(inbox.result);
                    if(result.success)out.lookup.requests=std::move(inbox.requests);
                    break;
                }
                case Action::AcceptRequest:case Action::RejectRequest:
                    result=s.DecideFriendRequest(values[0],requestId,action==Action::AcceptRequest);break;
                case Action::Contacts:case Action::NextContacts:case Action::PreviousContacts:{
                    auto list=s.ListCallContacts(values[0]);result=std::move(list.result);
                    if(result.success)out.lookup.contacts={std::move(list.contacts),requestedPage,list.has_more,list.legacy_limit,std::move(list.relationship_ids),std::move(list.call_directions)};
                    break;
                }
                case Action::OpenContactCall:
                    out.lookup.call=s.OpenContactCall(values[0],relationshipId);
                    result=std::move(out.lookup.call.result);break;
                case Action::RemoveContact:result=s.RemoveContact(values[0],relationshipId);break;
                case Action::Logout:result=s.Logout();s.Stop();result={true,{}};break;
                case Action::Refresh:result=s.RefreshSession();break;
                case Action::RequestEmail:result=s.RequestEmailVerification();break;
                case Action::VerifyEmail:result=s.VerifyEmail(values[0]);break;
                case Action::RequestPhone:result=s.RequestPhoneVerification(values[0]);break;
                case Action::VerifyPhone:result=s.VerifyPhone(challenge,values[1]);break;
                case Action::PhoneCode:result=s.RequestPhoneLoginCode(values[0]);break;
                case Action::PhoneLogin:result=s.LoginWithPhoneCode(challenge,values[1],"luma-studio","LumaLive Studio",values[2]);break;
                case Action::Password:result=s.ChangePassword(values[0],values[1]);if(result.success)s.Stop();break;
                case Action::EnableMfa:result=s.EnableMfa();break;
                case Action::DisableMfa:result=s.DisableMfa(values[0]);break;
                case Action::Sessions:result=s.GetSessions();break;
                case Action::Revoke:result=s.RevokeSession(device);if(result.success&&s.IsAuthenticated())s.GetSessions();break;
                case Action::RevokeOthers:result=s.RevokeOtherSessions();if(result.success)s.GetSessions();break;
                case Action::Events:result=s.GetSecurityEvents();break;
                case Action::Delete:result=s.DeleteAccount();break;
                default:break;
                }}
                if(result.success&&action==Action::Connect){out.connectedHost=address;out.connectedPort=servicePort;SaveAccountConnectionSettings({address,servicePort},out.settingsError);}
                out.result=std::move(result);
                if(out.result.success&&s.IsAuthenticated()&&(action==Action::Login||action==Action::PhoneLogin||action==Action::Profile||action==Action::Refresh||action==Action::VerifyEmail||action==Action::VerifyPhone)){
                    auto checked=s.GetSecuritySummary();if(checked.success)checked=s.GetProfile();if(!checked.success)out.result=std::move(checked);
                }
                const auto session=s.Session();out.authenticated=s.IsAuthenticated();out.connected=s.IsRunning();out.profile=session.user;out.expires_at_epoch_seconds=session.expires_at_epoch_seconds;out.security=s.Security();out.sessions=s.Sessions();out.events=s.SecurityEvents();
            }catch(...){s.Stop();out.result={false,"request failed"};}
            for(auto& value:values)if(!value.empty())SecureZeroMemory(value.data(),value.size());
            std::lock_guard lock(shared->mutex);shared->completed=std::move(out);
        }).detach();}catch(...){
            busy=false;
            if(IsContactPageAction(action))HideLookup();
            Notice(UiLabel(L"暂时无法启动请求，请重试。",L"Unable to start the request. Try again."),true);Enable();
        }
    }
    void StartValidation(){
        if(busy||!state.authenticated)return;
        busy=true;validating=true;Enable();auto shared=worker;
        try{std::thread([shared]{
            Snapshot out;out.action=Action::Validate;auto& s=*shared->service;
            try{
                out.result=s.ValidateSession();
                if(out.result.success&&!s.IsAuthenticated())out.result={false,"session expired","invalid_session"};
                // Validation never reconnects or refreshes. Malformed replies must also fail closed.
                if(!out.result.success)s.Stop();
                const auto session=s.Session();out.connected=s.IsRunning();out.authenticated=s.IsAuthenticated();out.profile=session.user;out.expires_at_epoch_seconds=session.expires_at_epoch_seconds;out.security=s.Security();out.sessions=s.Sessions();out.events=s.SecurityEvents();
            }catch(...){s.Stop();out={};out.action=Action::Validate;out.result={false,"session validation failed","invalid_session"};}
            std::lock_guard lock(shared->mutex);shared->completed=std::move(out);
        }).detach();}catch(...){
            busy=false;validating=false;state={};page=Page::Login;section=0;showMfa=false;showMethods=false;resetCode=false;smsCode=false;phoneChallenge.clear();verifyChallenge.clear();Configure();
            Notice(UiLabel(L"无法验证登录状态，请重新登录。",L"Unable to verify your session. Sign in again."),true);
        }
    }
    bool CurrentLookupReply(const Snapshot& reply)const{
        const auto action=reply.action;
        const auto& data=reply.lookup;
        if(!IsLookupAction(action)||!MatchesPage(action)||data.generation!=lookupGeneration||
           data.owner!=state.profile.user_id||data.owner!=reply.profile.user_id||
           !IsAuthenticated()||!IsWindowVisible(window))return false;
        if(IsDecision(action)){
            const auto* selected=SelectedRequest();
            return selected&&selected->request_id==data.requestId&&selected->sender.user_id==data.target;
        }
        if(action==Action::OpenContactCall)
            return CanInviteContact()&&contacts.users[selectedContact].user_id==data.target;
        if(!IsLookupPage())return true;
        if(data.target!=UiUtf8(Text(fields[0]).c_str()))return false;
        if(action==Action::SendFriendRequest)return CanSendRequest();
        return !reply.result.success||data.profile.user_id==data.target;
    }
    void Poll(){
        std::optional<Snapshot> completed;{std::lock_guard lock(worker->mutex);completed.swap(worker->completed);}
        if(!completed){
            if(state.authenticated&&!IsAuthenticated()&&(foundUser||incomingRequests||contacts.number||!contactPageStarts.empty()))HideLookup();
            if(state.authenticated&&!busy&&(!IsAuthenticated()||GetTickCount64()>=nextValidationAt))StartValidation();return;
        }
        // Keep transient results outside the account snapshot. A quiet session check
        // must neither discard visible results nor restore a previously hidden page.
        const auto previousUser=state.profile.user_id;
        const auto action=completed->action;
        const bool currentLookupReply=CurrentLookupReply(*completed);
        auto lookup=std::move(completed->lookup);completed->lookup={};
        busy=false;validating=false;const bool wasAuthenticated=state.authenticated;state=std::move(*completed);
        if(IsLookupAction(action)&&state.result.success&&(!IsAuthenticated()||previousUser!=state.profile.user_id)){
            state.authenticated=false;state.result={false,"session expired","invalid_session"};
        }
        if(!state.result.success||!IsAuthenticated()||previousUser!=state.profile.user_id){
            HideLookup();
        }else if(IsLookupAction(action)){
            if(!currentLookupReply||IsDecision(action))ClearLookup();
            else if(action==Action::FindUser)foundUser=std::move(lookup.profile);
            else if(action==Action::SendFriendRequest)requestStatus=std::move(lookup.requestStatus);
            else if(IsContactAction(action)){
                contacts=std::move(lookup.contacts);
                if(contacts.CanManage())PopulatePicker(contactPicker,contacts.users.size(),[this](size_t i)->const auto&{return contacts.users[i];});
            }
            else if(action==Action::IncomingRequests){
                incomingRequests=std::move(lookup.requests);
                if(!LegacyInbox())PopulatePicker(requestPicker,incomingRequests->size(),[this](size_t i)->const auto&{return (*incomingRequests)[i].sender;});
            }
            if(IsSocialPage())RefreshDetail();
        }
        if(action==Action::Validate){
            nextValidationAt=GetTickCount64()+60000;
            if(state.result.success&&IsAuthenticated()){if(IsLookupPage())RefreshDetail();Enable();return;}
            state.authenticated=false;state.expires_at_epoch_seconds=0;
            if(state.result.success)state.result={false,"session expired","invalid_session"};
        }else if(state.authenticated&&!wasAuthenticated)nextValidationAt=GetTickCount64()+60000;
        auto message=std::move(state.result.message);const bool success=state.result.success;
        if(success&&action==Action::Connect){host=state.connectedHost;port=state.connectedPort;}
        if(success&&state.authenticated&&(action==Action::Login||action==Action::PhoneLogin)){page=Page::Profile;section=0;Configure();if(IsWindowVisible(window))SetFocus(fields[0]);}
        else if((success&&(action==Action::Register||action==Action::Reset||action==Action::Password||action==Action::Logout||action==Action::Delete))||(wasAuthenticated&&!state.authenticated)){page=Page::Login;section=0;showMfa=false;showMethods=false;resetCode=false;phoneChallenge.clear();verifyChallenge.clear();Configure();if(IsWindowVisible(window))SetFocus(fields[0]);}
        else if(success&&(action==Action::Profile||action==Action::Connect||action==Action::Refresh||action==Action::DisableMfa||action==Action::VerifyEmail||action==Action::VerifyPhone||action==Action::Revoke||action==Action::RevokeOthers||action==Action::Sessions)){if(page==Page::Devices||action==Action::DisableMfa)Configure();else RefreshDetail();}
        // A confirmed removal also invalidates a prepared call if the user left this page.
        if(success&&action==Action::RemoveContact&&prepareCall)prepareCall({},{},{});
        if(IsLookupAction(action)&&!currentLookupReply&&IsAuthenticated()){
            if(IsSocialPage())Notice(L"");
        }else if(success){
            if(action==Action::SendFriendRequest)Notice(FriendRequestLabel(requestStatus));
            else if(action==Action::FindUser)Notice(foundUser?SuccessLabel(action):L"");
            else if(action==Action::OpenContactCall){
                // A call may have started while the invitation was in flight.
                const auto& call=lookup.call;
                Notice(L"");
                if(!canOpenCall()||!prepareCall(call.room,call.own_alias,call.other_alias))
                    Notice(UiLabel(L"通话邀请已就绪，请稍后刷新联系人再打开。",L"Call invite ready. Refresh contacts to open it later."),true);
            }
            else if(IsContactAction(action)){
                std::wstring notice=SuccessLabel(action);
                notice+=UiLabel(L"第 ",L" Page ");notice+=std::to_wstring(contacts.number);notice+=UiLabel(L" 页。",L".");
                if(contacts.legacyLimit)notice+=UiLabel(L"旧版服务最多显示 100 位联系人。",L" Older service shows up to 100 contacts.");
                if(!contacts.users.empty()&&!contacts.CanManage())notice+=UiLabel(L"联系人列表只读。",L" Contacts are read-only.");
                else if(contacts.CanManage()&&SendMessageW(contactPicker,CB_GETCOUNT,0,0)<=0)
                    notice+=UiLabel(L"无法选择联系人，请重新刷新。",L" Cannot select a contact. Refresh the list.");
                Notice(notice.c_str());
            }
            else if(action==Action::IncomingRequests&&LegacyInbox())
                Notice(UiLabel(L"已刷新申请。升级账户服务后才能同意或拒绝。",L"Friend requests refreshed. Upgrade the account service to respond."));
            else if(action==Action::IncomingRequests&&incomingRequests&&!incomingRequests->empty()&&SendMessageW(requestPicker,CB_GETCOUNT,0,0)<=0)
                Notice(UiLabel(L"无法选择申请，请重新刷新。",L"Cannot select a request. Refresh the list."),true);
            else if(action==Action::Connect&&!state.settingsError.empty())Notice((std::wstring(SuccessLabel(action))+L" "+state.settingsError).c_str(),true);
            else Notice(SuccessLabel(action));
            if(action==Action::Events)RefreshDetail();
            if(action==Action::PhoneCode){
                phoneChallenge=Part(message,"challenge="," expires=");phoneNumber=state.requestedPhone;smsCode=true;
                if(!(GetWindowLongPtrW(fields[1],GWL_STYLE)&WS_VISIBLE))Field(1,UiLabel(L"短信验证码",L"Text message code"));
                else SetWindowTextW(fields[1],L"");
                if(showMfa){showMfa=false;--fieldCount;SetWindowTextW(fields[2],L"");ShowWindow(fields[2],SW_HIDE);ShowWindow(labels[2],SW_HIDE);}
                Buttons(Action::PhoneLogin,UiLabel(L"登录",L"Sign in"),Action::PhoneCode,UiLabel(L"重新发送",L"Resend code"));Layout();SetFocus(fields[1]);
            }
            if(action==Action::RequestPhone)verifyChallenge=Part(message,"challenge="," expires=");
            if(action==Action::RequestReset&&!resetCode){resetCode=true;Configure();Notice(SuccessLabel(action));SetFocus(fields[1]);}
            if(action==Action::EnableMfa){Configure();std::wstring text=UiLabel(L"身份验证器密钥\r\n",L"Authenticator key\r\n")+Wide(Part(message,"TOTP secret=","; otpauth="))+L"\r\n\r\n"+UiLabel(L"恢复码（妥善保存）\r\n",L"Recovery codes (keep safe)\r\n")+Wide(Part(message,"recovery codes=","; TOTP secret="));SetWindowTextW(detail,text.c_str());UpdateTranscriptScrollbar(detail);if(IsWindowVisible(window))SetFocus(detail);}
        }else {
            if(action==Action::PhoneLogin&&(state.result.code=="invalid_token"||state.result.code=="verification_expired")){
                ResetSmsCode();SetFocus(fields[0]);
            }
            if(page==Page::Login&&!showMfa&&(state.result.code=="mfa_required"||message.find("MFA")!=std::string::npos)){
                showMfa=true;Field(2,UiLabel(L"双重验证码或恢复码",L"Two-step or recovery code"));ShowWindow(links[4],SW_HIDE);Layout();SetFocus(fields[2]);
            }
            if(action==Action::PhoneLogin&&(state.result.code=="mfa_required"||message.find("MFA")!=std::string::npos))Notice(ErrorLabel("mfa_required"),true);
            else if(action==Action::PhoneLogin&&state.result.code=="invalid_credentials")Notice(UiLabel(L"短信验证码不正确，请检查后重试。",L"The text message code is incorrect. Check it and try again."),true);
            else if(action==Action::Register&&state.result.code=="already_exists")Notice(UiLabel(L"用户名或邮箱已被注册，可返回登录或找回密码。",L"That username or email is registered. Sign in or reset your password."),true);
            else if(IsLookupAction(action)&&state.result.code=="invalid_request")
                Notice(UiLabel(L"请求无效，请刷新后重试。",L"Invalid request. Refresh and try again."),true);
            else if(IsLookupAction(action)&&state.result.code=="unsupported")
                Notice(UiLabel(L"请升级账户服务后再使用此功能。",L"Upgrade the account service to use this feature."),true);
            else if((action==Action::RemoveContact||action==Action::OpenContactCall)&&state.result.code=="contact_not_found")
                Notice(UiLabel(L"好友关系已变更，请刷新后重试。",L"Contact changed. Refresh to try again."),true);
            else if(action==Action::OpenContactCall&&state.result.code=="storage_failed")
                Notice(UiLabel(L"未能打开通话邀请，请刷新后重试。",L"Could not open call invite. Refresh to try again."),true);
            else if(action==Action::RemoveContact&&state.result.code=="storage_failed")
                Notice(UiLabel(L"未能解除好友关系，请刷新后重试。",L"Could not remove contact. Refresh to try again."),true);
            else if(IsContactAction(action)&&state.result.code=="storage_failed")
                Notice(UiLabel(L"暂时无法获取联系人，请稍后重试。",L"Could not load contacts. Try again later."),true);
            else Notice(ErrorLabel(state.result.code.empty()?message:state.result.code),true);
        }
        if(!message.empty())SecureZeroMemory(message.data(),message.size());Enable();InvalidateRect(window,nullptr,FALSE);
    }
    void Paint(HDC dc){
        RECT r;GetClientRect(window,&r);UiTheme::Fill(dc,r,UiTheme::Background);const int saved=SaveDC(dc);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,UiTheme::Text);SelectObject(dc,heading);
        const int offset=state.authenticated?0:entranceTop-22;
        const UINT alignment=state.authenticated?DT_LEFT:DT_CENTER;
        const wchar_t* titleText=UiLabel(L"账户与安全",L"Account & security");
        const wchar_t* subtitle=UiLabel(L"管理个人资料与登录方式",L"Manage your profile and sign-in methods");
        if(!state.authenticated){
            titleText=UiLabel(L"登录 LumaLive",L"Sign in to LumaLive");subtitle=UiLabel(L"连接你的工作空间",L"Connect to your workspace");
            if(page==Page::Register){titleText=UiLabel(L"注册 LumaLive",L"Register for LumaLive");subtitle=UiLabel(L"开启你的工作空间",L"Get started with your workspace");}
            if(page==Page::Recovery){titleText=UiLabel(L"找回密码",L"Reset your password");subtitle=UiLabel(L"通过邮箱验证，重新访问账户",L"Verify your email to regain access");}
            if(page==Page::Service){titleText=UiLabel(L"连接账户服务",L"Connect your account service");subtitle=UiLabel(L"使用管理员提供的连接信息",L"Use the connection details from your administrator");}
        }
        const int inset=state.authenticated?formX:28;
        RECT title{S(inset),S(22+offset),r.right-S(inset),S(56+offset)};DrawTextW(dc,titleText,-1,&title,alignment|DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX);SelectObject(dc,body);SetTextColor(dc,UiTheme::Muted);
        RECT sub{S(inset),S(60+offset),r.right-S(inset),S(82+offset)};DrawTextW(dc,subtitle,-1,&sub,alignment|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
        if(state.authenticated){
            UiTheme::Fill(dc,RECT{S(formX),S(144),S(formX+contentWidth),S(145)},UiTheme::Border);
            const wchar_t* label=UiLabel(L"账户状态",L"Account status");
            if(page==Page::Service)label=UiLabel(L"连接说明",L"Connection details");
            if(IsSocialPage())label=SocialCaption();
            if(page==Page::Devices)label=UiLabel(L"已登录的设备",L"Signed-in devices");
            if(page==Page::Security&&section==3)label=UiLabel(L"双重验证信息",L"Two-step verification details");
            if(page==Page::Security&&section==4)label=UiLabel(L"近期安全活动",L"Recent security activity");
            RECT caption{S(detailX),S(160),S(formX+contentWidth),S(182)};DrawTextW(dc,label,-1,&caption,DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
        }
        RestoreDC(dc,saved);
    }
    void PaintEye(const DRAWITEMSTRUCT& d){
        const auto dc=d.hDC;const int saved=SaveDC(dc);const auto& r=d.rcItem;
        UiTheme::Fill(dc,r,UiTheme::Surface);
        const int cx=(r.left+r.right)/2,cy=(r.top+r.bottom)/2;
        const auto color=d.itemState&ODS_DISABLED?UiTheme::Muted:UiTheme::Text;
        auto pen=CreatePen(PS_SOLID,std::max(1,S(1)),color);SelectObject(dc,pen);SelectObject(dc,GetStockObject(HOLLOW_BRUSH));
        // An eye at device-pixel resolution; accessible button text remains descriptive.
        POINT top[]={{cx-S(9),cy},{cx-S(3),cy-S(8)},{cx+S(3),cy-S(8)},{cx+S(9),cy}};
        POINT bottom[]={{cx-S(9),cy},{cx-S(3),cy+S(8)},{cx+S(3),cy+S(8)},{cx+S(9),cy}};
        PolyBezier(dc,top,4);PolyBezier(dc,bottom,4);Ellipse(dc,cx-S(2),cy-S(2),cx+S(3),cy+S(3));
        if(showPassword){MoveToEx(dc,cx-S(8),cy+S(8),nullptr);LineTo(dc,cx+S(8),cy-S(8));}
        if(d.itemState&ODS_FOCUS){RECT focus=r;InflateRect(&focus,-S(2),-S(2));DrawFocusRect(dc,&focus);}
        RestoreDC(dc,saved);DeleteObject(pen);
    }
    LRESULT Handle(UINT m,WPARAM w,LPARAM l){
        switch(m){
        case WM_SIZE:Layout();return 0;
        case WM_SHOWWINDOW:
            if(!w)HideLookup();break;
        case WM_TIMER:Poll();return 0;
        case WM_COMMAND:{const int id=LOWORD(w);
            if((id==FieldBase&&HIWORD(w)==EN_CHANGE)||(id==Country&&HIWORD(w)==CBN_SELCHANGE)){
                if(id==FieldBase&&IsLookupPage()){ClearLookup();RefreshDetail();if(!busy||validating)Notice(L"");}
                PhoneEdited();return 0;
            }
            if(id>=RegisterLink&&id<=MoreLink&&HIWORD(w)==BN_CLICKED&&!busy&&!state.authenticated){
                if(!(GetWindowLongPtrW(links[id-RegisterLink],GWL_STYLE)&WS_VISIBLE))return 0;
                if(id==RegisterLink)Entrance(Page::Register);
                if(id==RecoveryLink)Entrance(Page::Recovery);
                if(id==BackLink)Entrance(Page::Login);
                if(id==MethodLink){section=section==0?1:0;showMethods=false;showMfa=false;smsCode=false;phoneChallenge.clear();phoneNumber.clear();Notice(L"");Configure();SetFocus(fields[0]);}
                if(id==MfaLink&&!showMfa){showMfa=true;Field(2,UiLabel(L"双重验证码或恢复码",L"Two-step or recovery code"));ShowWindow(links[4],SW_HIDE);Layout();SetFocus(fields[2]);}
                if(id==ResetCodeLink){resetCode=true;Notice(L"");Configure();SetFocus(fields[1]);}
                if(id==MoreLink){showMethods=!showMethods;ShowWindow(links[3],showMethods?SW_SHOW:SW_HIDE);ShowWindow(links[4],showMethods&&!showMfa?SW_SHOW:SW_HIDE);Layout();}
                return 0;
            }
            if(id>=TabBase&&id<TabBase+4&&HIWORD(w)==BN_CLICKED&&!busy){if(!state.authenticated)return 0;page=pages[id-TabBase];section=0;Notice(L"");Configure();if(page==Page::Devices)Start(Action::Sessions);return 0;}
            if(id==Mode&&HIWORD(w)==CBN_SELCHANGE&&state.authenticated&&page!=Page::Devices&&!busy){section=int(SendMessageW(mode,CB_GETCURSEL,0,0));Notice(L"");Configure();if(page==Page::Security&&section==4)Start(Action::Events);return 0;}
            if(id==RequestPicker&&HIWORD(w)==CBN_SELCHANGE){
                if(!busy&&IsInboxPage()&&IsAuthenticated()&&IsWindowVisible(window)&&IsWindowEnabled(requestPicker)){
                    selectedRequest=int(SendMessageW(requestPicker,CB_GETCURSEL,0,0));
                    RefreshDetail();Enable();
                }
                return 0;
            }
            if(id==ContactPicker&&HIWORD(w)==CBN_SELCHANGE){
                if(!busy&&pending==Action::None&&IsContactsPage()&&IsAuthenticated()&&IsWindowVisible(window)&&IsWindowEnabled(contactPicker)){
                    selectedContact=int(SendMessageW(contactPicker,CB_GETCURSEL,0,0));
                    Enable();
                }
                return 0;
            }
            if(HIWORD(w)!=BN_CLICKED)return 0;
            if(id==PreviousContactsButton){
                if(reinterpret_cast<HWND>(l)==previousContacts&&IsContactsPage()&&
                   IsWindowVisible(previousContacts)&&IsWindowEnabled(previousContacts))Start(Action::PreviousContacts);
                return 0;
            }
            if(id==ContactCallButton){Start(Action::OpenContactCall);return 0;}
            if(id==RemoveContactButton){Start(Action::RemoveContact);return 0;}
            if(id==AcceptRequest||id==RejectRequest){Start(id==AcceptRequest?Action::AcceptRequest:Action::RejectRequest);return 0;}
            if(id==Primary)Start(first==Action::None&&!state.authenticated?second:first);if(id==Secondary)Start(second);if(id==Third)Start(thirdAction);if(id==Confirm)Start(pending,true);if(id==Cancel)CancelPending();
            if(id==Reveal){showPassword=!showPassword;for(int i=0;i<6;++i)if(secrets[i]){SendMessageW(fields[i],EM_SETPASSWORDCHAR,showPassword?0:L'\x25cf',0);InvalidateRect(fields[i],nullptr,TRUE);}SetWindowTextW(reveal,showPassword?UiLabel(L"隐藏密码",L"Hide password"):UiLabel(L"显示密码",L"Show password"));}return 0;}
        case WM_CTLCOLORSTATIC:case WM_CTLCOLOREDIT:case WM_CTLCOLORLISTBOX:{auto dc=reinterpret_cast<HDC>(w);const auto control=reinterpret_cast<HWND>(l);const bool quiet=control==detail&&GetPropW(detail,L"LumaQuietField");const bool edit=!quiet&&(m!=WM_CTLCOLORSTATIC||control==detail);SetTextColor(dc,control==status&&error?UiTheme::Danger:(quiet?UiTheme::Muted:UiTheme::Text));SetBkColor(dc,edit?UiTheme::Surface:UiTheme::Background);return reinterpret_cast<LRESULT>(edit?surface:background);}
        case WM_MEASUREITEM:if(auto d=reinterpret_cast<MEASUREITEMSTRUCT*>(l);d->CtlType==ODT_COMBOBOX){d->itemHeight=S(d->itemID==UINT(-1)?34:30);return TRUE;}break;
        case WM_DRAWITEM:{auto& d=*reinterpret_cast<DRAWITEMSTRUCT*>(l);if(d.CtlType==ODT_COMBOBOX)UiTheme::DrawComboItem(d,body);else if(d.CtlID==Reveal)PaintEye(d);else if(d.CtlID>=TabBase&&d.CtlID<TabBase+4)UiTheme::DrawTab(d,body,pages[d.CtlID-TabBase]==page);else if(d.CtlID>=RegisterLink&&d.CtlID<=MoreLink)UiTheme::DrawTab(d,body,false);else UiTheme::DrawButton(d,body,d.CtlID==Primary||d.CtlID==Confirm||(!state.authenticated&&first==Action::None&&d.CtlID==Secondary),false,d.CtlID==RemoveContactButton||(d.CtlID==Third&&thirdAction==Action::Delete));return TRUE;}
        case WM_ERASEBKGND:return 1;
        case WM_PAINT:{PAINTSTRUCT ps;auto dc=BeginPaint(window,&ps);Paint(dc);EndPaint(window,&ps);return 0;}
        case WM_PRINTCLIENT:Paint(reinterpret_cast<HDC>(w));return 0;
        case WM_NCDESTROY:KillTimer(window,1);break;
        }return DefWindowProcW(window,m,w,l);
    }
    static LRESULT CALLBACK Proc(HWND h,UINT m,WPARAM w,LPARAM l){auto self=reinterpret_cast<Impl*>(GetWindowLongPtrW(h,GWLP_USERDATA));if(m==WM_NCCREATE){self=static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);self->window=h;SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));}return self?self->Handle(m,w,l):DefWindowProcW(h,m,w,l);}
};
AccountPanel::AccountPanel():impl_(std::make_unique<Impl>()){}
AccountPanel::~AccountPanel()=default;
void AccountPanel::SetContactCallHandler(std::function<bool()> canOpen,
    std::function<bool(const std::string&,const std::string&,const std::string&)> prepare){
    impl_->canOpenCall=std::move(canOpen);impl_->prepareCall=std::move(prepare);
    if(impl_->window)impl_->Enable();
}
void AccountPanel::Open(HWND owner){impl_->Open(owner);}
void AccountPanel::Hide(){if(impl_->window){impl_->HideLookup();ShowWindow(impl_->window,SW_HIDE);}}
void AccountPanel::Place(RECT bounds,UINT dpi){if(impl_->dpi!=dpi){impl_->dpi=dpi;impl_->Fonts();}MoveWindow(impl_->window,bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,TRUE);impl_->Layout();}
bool AccountPanel::CancelPendingAction(){return impl_->CancelPending();}
void AccountPanel::FocusEntry(){if(impl_->window&&IsWindowVisible(impl_->window)&&!impl_->state.authenticated)SetFocus(impl_->fields[0]);}
bool AccountPanel::IsAuthenticated()const{return impl_->IsAuthenticated();}
std::wstring AccountPanel::DisplayName()const{return IsAuthenticated()?Wide(impl_->state.profile.display_name.empty()?impl_->state.profile.username:impl_->state.profile.display_name):std::wstring{};}
std::wstring AccountPanel::Email()const{return IsAuthenticated()?Wide(impl_->state.profile.email):std::wstring{};}
void AccountPanel::Close(){impl_->Close();}
}
