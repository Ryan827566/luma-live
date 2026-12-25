#pragma once
#include "contracts/errors/Error.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace luma::server::auth {

struct AuthUserRecord {
    std::string id;
    std::string username;
    std::string email;
    std::string display_name;
    std::string avatar_url;
    std::string phone;
    std::string salt_hex;
    std::string verifier_hex;
    std::uint32_t password_kdf_iterations{600000};
    bool email_verified{false};
    bool phone_verified{false};
    bool mfa_enabled{false};
    std::string mfa_recovery_hash;
    std::string mfa_totp_secret_hex;
    std::string email_verify_hash;
    std::int64_t email_verify_expires{0};
    std::string reset_token_hash;
    std::int64_t reset_token_expires{0};
};

struct AuthSecurityEventRecord {
    std::string event_id;
    std::string user_id;
    std::string type;
    std::string detail;
    std::int64_t created_at_epoch_seconds{0};
};

struct FriendRequestRecord {
    std::string sender_id;
    std::string recipient_id;
    std::int64_t created_at_epoch_seconds{};
    std::int64_t request_id{}; // Store-assigned, never reused for a retry after rejection.
};

enum class FriendRequestOutcome {
    Created,
    AlreadyPending,
    IncomingPending,
    UserNotFound,
    AlreadyFriends
};

enum class FriendDecisionOutcome { Accepted, Rejected, NotFound };

class IAuthStore {
public:
    virtual ~IAuthStore() = default;

    virtual shared::contracts::Result Open() = 0;
    virtual void Close() noexcept = 0;

    virtual shared::contracts::Result LoadUsers(
        std::vector<AuthUserRecord>& users) = 0;

    // Persist exactly one account row. Implementations must keep unrelated
    // accounts untouched so multiple auth-service instances cannot overwrite
    // each other's user changes.
    virtual shared::contracts::Result UpsertUser(
        const AuthUserRecord& user) = 0;

    virtual shared::contracts::Result DeleteUser(
        std::string_view user_id) = 0;

    // Caller supplies the authenticated sender and the server timestamp.
    // Keep the first request for an unordered pair, including its direction.
    // Only inspect outcome on success.
    virtual shared::contracts::Result SendFriendRequest(
        const FriendRequestRecord& request, FriendRequestOutcome& outcome) = 0;

    // The newest 100 pending requests to this account, tied by sender ID
    // in ascending byte order. Never return stale records on failure.
    virtual shared::contracts::Result ListIncomingFriendRequests(
        std::string_view recipient_id, std::vector<FriendRequestRecord>& requests) = 0;

    // Match the exact pending request and its owner in one atomic operation.
    virtual shared::contracts::Result DecideFriendRequest(
        std::string_view recipient_id, std::string_view sender_id,
        std::int64_t request_id, bool accept, FriendDecisionOutcome& outcome) = 0;

    // Return up to 100 symmetric contacts in ascending byte order, strictly after
    // after_id. An empty cursor starts the list. A deleted cursor stays valid.
    // Optional relationship_ids holds each peer's accepted request ID in the same order.
    // On failure clear both outputs and set has_more to false.
    virtual shared::contracts::Result ListContactPage(
        std::string_view user_id, std::string_view after_id,
        std::vector<std::string>& ids, bool& has_more,
        std::vector<std::int64_t>* relationship_ids = nullptr) = 0;

    // An exact accepted relationship, independent of the visible page.
    virtual shared::contracts::Result HasContact(
        std::string_view user_id, std::string_view peer_id,
        std::int64_t relationship_id, bool& found) = 0;

    // Either party can remove only this accepted request. A stale ID is a no-op.
    virtual shared::contracts::Result RemoveContact(
        std::string_view user_id, std::string_view peer_id,
        std::int64_t relationship_id, bool& removed) = 0;

    shared::contracts::Result ListContactIds(
        std::string_view user_id, std::vector<std::string>& ids) {
        bool has_more{};
        return ListContactPage(user_id, {}, ids, has_more);
    }

    virtual shared::contracts::Result LoadSecurityEvents(
        std::vector<AuthSecurityEventRecord>& events) = 0;

    virtual shared::contracts::Result AppendSecurityEvent(
        const AuthSecurityEventRecord& event) = 0;
};

std::unique_ptr<IAuthStore> CreateInMemoryAuthStore();
std::unique_ptr<IAuthStore> CreatePostgresAuthStore(std::string connection_string);
std::unique_ptr<IAuthStore> CreateAuthStoreFromEnvironment();

}
