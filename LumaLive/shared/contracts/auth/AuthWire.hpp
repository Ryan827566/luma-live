#pragma once
#include <charconv>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace luma::contracts::auth::wire {

enum class Type : unsigned char {
    RegisterBegin=1, RegisterChallenge=2, RegisterFinish=3, RegisterOk=4,
    LoginBegin=5, LoginChallenge=6, LoginProof=7, LoginOk=8,
    Logout=9, LogoutOk=10, ValidateSession=11, Error=12, Ping=13, Pong=14,
    GetProfile=15, ProfileOk=16, UpdateProfile=17, UpdateProfileOk=18,
    DeleteAccount=19, DeleteAccountOk=20,
    RequestEmailVerification=21, EmailVerificationIssued=22,
    VerifyEmail=23, EmailVerified=24,
    ChangePasswordBegin=25, ChangePasswordChallenge=26,
    ChangePasswordFinish=27, PasswordChanged=28,
    RequestPasswordReset=29, PasswordResetIssued=30,
    ResetPassword=31, PasswordResetOk=32,
    GetSecuritySummary=33, SecuritySummaryOk=34,
    EnableMfa=35, MfaEnabled=36, DisableMfa=37, MfaDisabled=38,
    GetSessions=39, SessionsOk=40,
    RevokeSession=41, SessionRevoked=42,
    RevokeOtherSessions=43, SessionsRevoked=44,
    GetSecurityEvents=45, SecurityEventsOk=46,
    RequestPhoneVerification=47, PhoneVerificationIssued=48,
    VerifyPhone=49, PhoneVerified=50,
    RequestPhoneLoginCode=51, PhoneLoginCodeIssued=52,
    PhoneLogin=53,
    RefreshSession=54, RefreshSessionOk=55,
    FindUserById=56, UserFound=57,
    // Only the target ID is supplied by the sender. Inbox ownership always
    // comes from the connection's authenticated session.
    SendFriendRequest=58, FriendRequestSent=59,
    ListIncomingFriendRequests=60, IncomingFriendRequests=61,
    // Keep 60/61 unchanged for existing clients. Decisions require a specific
    // stored request, even when the same sender reapplies in the same second.
    ListPendingFriendRequests=62, PendingFriendRequests=63,
    DecideFriendRequest=64, FriendRequestDecided=65,
    ListContacts=66, Contacts=67,
    ListContactPage=68, ContactPage=69,
    ListManagedContacts=70, ManagedContacts=71, RemoveContact=72, ContactRemoved=73,
    OpenContactCall=74, ContactCall=75, ListCallContacts=76, CallContacts=77
};

struct Packet {
    Type type{};
    std::vector<std::string> fields;
};

inline std::string encode(const Packet& p) {
    std::string o=std::to_string((unsigned)p.type);
    o.push_back('|');
    for(std::size_t i=0;i<p.fields.size();++i){
        if(i)o.push_back('|');
        o+=p.fields[i];
    }
    o.push_back('\n');
    return o;
}

inline bool valid_lookup_user_id(std::string_view value){
    if(value.empty()||value.size()>128)return false;
    for(unsigned char c:value)if(c<0x21||c>0x7e||c=='|')return false;
    return true;
}

inline bool valid_lookup_display_name(std::string_view value){
    if(value.size()>64)return false;
    for(unsigned char c:value)if(c<0x20||c==0x7f||c=='|')return false;
    return true;
}

inline Packet decode_line(std::string_view s) {
    // Both socket readers consume the LF. Only a line terminator may be removed.
    if(s.ends_with('\n'))s.remove_suffix(1);
    if(s.ends_with('\r'))s.remove_suffix(1);
    std::vector<std::string> v;
    std::string c;
    for(char x:s){
        if(x=='|'){v.push_back(std::move(c));c.clear();}
        else c.push_back(x);
    }
    v.push_back(std::move(c));
    unsigned n{};
    const auto end=v[0].data()+v[0].size();
    const auto parsed=std::from_chars(v[0].data(),end,n);
    if(parsed.ec!=std::errc{}||parsed.ptr!=end||n>255)
        throw std::invalid_argument("invalid packet type");
    Packet p{static_cast<Type>(n),{}};
    // Lookup and friend request validators must see the original bytes. In particular, an invalid
    // target counts against the actor's budget and cannot match another ID.
    if(p.type!=Type::ListPendingFriendRequests&&p.type!=Type::DecideFriendRequest&&p.type!=Type::ListContacts&&
       p.type!=Type::ListContactPage&&p.type!=Type::ListManagedContacts&&p.type!=Type::RemoveContact&&
       p.type!=Type::OpenContactCall&&p.type!=Type::ListCallContacts&&
       p.type!=Type::FindUserById&&p.type!=Type::UserFound&&
       p.type!=Type::SendFriendRequest&&p.type!=Type::ListIncomingFriendRequests&&
       s.find_first_of("\r\n")!=std::string_view::npos)
        throw std::invalid_argument("invalid line break in packet");
    v.erase(v.begin());
    p.fields=std::move(v);
    return p;
}

inline bool valid_field(std::string_view s){
    for(char c:s)if(c=='|'||c=='\r'||c=='\n'||c=='\t')return false;
    return true;
}

}
