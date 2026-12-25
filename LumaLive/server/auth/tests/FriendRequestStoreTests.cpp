#include "IAuthStore.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <latch>
#include <map>
#include <source_location>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace luma::server::auth;
using luma::shared::contracts::ErrorCode;
using Request = FriendRequestRecord;
using Outcome = FriendRequestOutcome;
using Decision = FriendDecisionOutcome;
using Rows = std::vector<Request>;
using Ids = std::vector<std::string>;
using RelationshipIds = std::vector<std::int64_t>;
using Location = std::source_location;

struct Failure { const char* reason; unsigned line; };

void Check(bool ok, const char* reason, Location where = Location::current()) {
    if (!ok) throw Failure{reason, where.line()};
}

std::string TestConnection(int argc, char** argv) {
    if (argc == 1) return {};
    Check(argc == 3 && std::string_view(argv[1]) == "--test-pg-port",
          "expected no arguments or --test-pg-port <1024..65535>");
    const std::string_view value(argv[2]);
    unsigned port{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), port);
    Check(parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() &&
          port >= 1024 && port <= 65535, "invalid test port");

    const char* password = std::getenv("LUMA_FRIEND_TEST_PASSWORD");
    Check(password && *password &&
          std::string_view(password).find_first_not_of("0123456789abcdefABCDEF") == std::string_view::npos,
          "expected a hexadecimal test password");
    return "hostaddr=127.0.0.1 dbname=luma_friend_test user=luma_friend_test "
           "sslmode=disable connect_timeout=5 port=" + std::to_string(port) + " password=" + password;
}

// Track only synthetic rows created by this run. Never enumerate the database.
struct Accounts {
    IAuthStore& store;
    std::string prefix = "luma_friend_test_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_";
    std::vector<std::string> ids{};

    void Put(const std::string& id, bool rename = false) {
        AuthUserRecord user{};
        user.id = id;
        user.username = id + (rename ? "_renamed" : "");
        user.email = id + "@example.invalid";
        user.display_name = user.username;
        user.salt_hex = "00112233445566778899aabbccddeeff";
        user.verifier_hex = "ffeeddccbbaa99887766554433221100";
        Check(store.UpsertUser(user).IsOk(), "upsert test account");
    }

    std::string Add(std::string suffix) {
        auto id = prefix + suffix;
        Put(id);
        ids.push_back(id);
        return id;
    }

    void Cleanup() {
        while (!ids.empty()) {
            Check(store.DeleteUser(ids.back()).IsOk(), "delete test account");
            ids.pop_back();
        }
    }

    ~Accounts() {
        try { Cleanup(); } catch (...) {} // Preserve the original failure.
    }
};

Outcome Send(IAuthStore& store, const Request& request, Location at = Location::current()) {
    Outcome outcome = static_cast<Outcome>(-1);
    Check(store.SendFriendRequest(request, outcome).IsOk(), "send request failed", at);
    return outcome;
}

void RejectSend(IAuthStore& store, const Request& request, ErrorCode code, Location at = Location::current()) {
    Outcome unused{};
    Check(store.SendFriendRequest(request, unused).Code() == code, "wrong send error", at);
}

Rows Inbox(IAuthStore& store, std::string_view recipient, const Rows& expected,
           ErrorCode code = ErrorCode::None, Location at = Location::current()) {
    Rows actual{{"stale", "stale", 1}};
    const auto result = store.ListIncomingFriendRequests(recipient, actual);
    Check(result.Code() == code, "wrong inbox status", at);
    Check(actual.size() == expected.size(), "wrong inbox size or stale output", at);
    for (std::size_t i = 0; i < actual.size(); ++i) {
        Check(actual[i].sender_id == expected[i].sender_id, "wrong sender or order", at);
        Check(actual[i].recipient_id == recipient, "wrong recipient", at);
        Check(actual[i].created_at_epoch_seconds == expected[i].created_at_epoch_seconds,
              "wrong original timestamp", at);
        Check(actual[i].request_id > 0, "missing request ID", at);
        if (expected[i].request_id)
            Check(actual[i].request_id == expected[i].request_id, "request ID changed", at);
    }
    return actual;
}

Decision Decide(IAuthStore& store, const Request& request, bool accept,
                ErrorCode code = ErrorCode::None, Location at = Location::current()) {
    Decision outcome = Decision::Accepted;
    const auto result = store.DecideFriendRequest(request.recipient_id, request.sender_id,
                                                 request.request_id, accept, outcome);
    Check(result.Code() == code, "wrong decision status", at);
    if (code != ErrorCode::None) Check(outcome == Decision::NotFound, "stale decision outcome", at);
    return outcome;
}

void Contacts(IAuthStore& store, std::string_view id, const Ids& expected,
              ErrorCode code = ErrorCode::None, Location at = Location::current()) {
    Ids actual{"stale"};
    const auto result = store.ListContactIds(id, actual);
    Check(result.Code() == code, "wrong contacts status", at);
    Check(actual == expected, "wrong contacts, order or stale output", at);
}

RelationshipIds ContactPage(IAuthStore& store, std::string_view user, std::string_view after,
                            const Ids& expected, bool more, ErrorCode code = ErrorCode::None,
                            Location at = Location::current()) {
    // Reuse the previous page's last ID and output buffer in one call.
    Ids actual{"stale", std::string(after)};
    bool has_more = !more;
    RelationshipIds relationships{-1};
    const auto result = store.ListContactPage(user, actual.back(), actual, has_more, &relationships);
    Check(result.Code() == code, "wrong contact page status", at);
    Check(actual == expected, "wrong contact page, order or stale output", at);
    Check(has_more == more, "incorrect or stale contact continuation flag", at);
    Check(relationships.size() == actual.size(), "wrong relationship count or stale output", at);
    return relationships;
}

void Remove(IAuthStore& store, std::string_view user, std::string_view peer, std::int64_t id,
            bool expected, ErrorCode code = ErrorCode::None, Location at = Location::current()) {
    bool removed = !expected;
    const auto result = store.RemoveContact(user, peer, id, removed);
    Check(result.Code() == code, "wrong contact removal status", at);
    Check(removed == expected, "incorrect or stale contact removal result", at);
}

void Validate(Accounts& accounts, const std::string& a, const std::string& b) {
    auto& store = accounts.store;
    constexpr auto invalid = ErrorCode::InvalidArgument;
    RejectSend(store, {a, b, 0}, invalid);
    RejectSend(store, {a, b, -1}, invalid);
    RejectSend(store, {a, a, 1}, invalid);
    Decide(store, {a, b, 1, 0}, true, invalid);
    Decide(store, {a, b, 1, -1}, false, invalid);
    Decide(store, {a, a, 1, 1}, true, invalid);
    Remove(store, a, b, 0, false, invalid);
    Remove(store, a, b, -1, false, invalid);
    Remove(store, a, a, 1, false, invalid);
    const auto limit = accounts.Add(std::string(128 - accounts.prefix.size(), 'x'));
    for (const auto& id : {std::string{}, a + '\0' + "trailing", limit + "x"}) {
        RejectSend(store, {id, b, 1}, invalid);
        RejectSend(store, {b, id, 1}, invalid);
        Inbox(store, id, {}, invalid);
        Decide(store, {id, b, 1, 1}, true, invalid);
        Decide(store, {b, id, 1, 1}, false, invalid);
        Remove(store, id, b, 1, false, invalid);
        Remove(store, b, id, 1, false, invalid);
        Contacts(store, id, {}, invalid);
        ContactPage(store, id, a, {}, false, invalid);
        if (!id.empty()) ContactPage(store, a, id, {}, false, invalid);
    }
    ContactPage(store, a, limit, {}, false);
    const auto missing = accounts.prefix + "missing";
    Check(Send(store, {a, missing, 1}) == Outcome::UserNotFound, "unknown recipient");
    Check(Send(store, {missing, b, 1}) == Outcome::UserNotFound, "unknown sender");
    Inbox(store, missing, {});
    Contacts(store, missing, {});
    Check(Decide(store, {a, missing, 1, 1}, true) == Decision::NotFound, "missing recipient");
    Inbox(store, a, {});
    Inbox(store, b, {});
    Check(Send(store, {a, limit, 1}) == Outcome::Created, "128-byte recipient");
    Inbox(store, limit, {{a, limit, 1}});
    Check(Send(store, {limit, a, 2}) == Outcome::IncomingPending, "128-byte sender");
}

void Lifecycle(Accounts& accounts, IAuthStore* second) {
    auto& first = accounts.store;
    auto& peer = second ? *second : first;
    const auto a = accounts.Add("a"), b = accounts.Add("b");
    const auto c = accounts.Add("c"), d = accounts.Add("d");
    Validate(accounts, a, b);
    std::cout << "PASS validation and missing accounts\n";

    const Request ab{a, b, 10}, cb{c, b, 12}, dc{d, c, 11};
    Check(Send(first, ab) == Outcome::Created, "initial request");
    Check(Send(peer, {a, b, 30}) == Outcome::AlreadyPending, "duplicate request");
    Check(Send(peer, {b, a, 40}) == Outcome::IncomingPending, "reverse request");
    Check(Send(first, cb) == Outcome::Created, "second sender");
    Check(Send(peer, dc) == Outcome::Created, "unrelated inbox");
    accounts.Put(a, true);
    accounts.Put(b, true);
    Inbox(peer, a, {});
    const auto pending = Inbox(peer, b, {cb, ab});
    Inbox(first, c, {dc});
    Inbox(first, d, {});

    if (second) second->Close();
    first.Close();
    Inbox(first, b, {}, ErrorCode::InvalidState);
    RejectSend(first, ab, ErrorCode::InvalidState);
    Decide(first, pending.back(), true, ErrorCode::InvalidState);
    Remove(first, a, b, pending.back().request_id, false, ErrorCode::InvalidState);
    Contacts(first, a, {}, ErrorCode::InvalidState);
    ContactPage(first, a, b, {}, false, ErrorCode::InvalidState);
    Check(first.Open().IsOk(), "reopen first store");
    if (second) Check(second->Open().IsOk(), "reopen second store");
    Inbox(peer, b, pending);
    Inbox(first, a, {});
    Check(Send(peer, {b, a, 50}) == Outcome::IncomingPending, "pending after reopen");
    std::cout << "PASS first direction, timestamp, rename, isolation and reopen\n";

    Check(first.DeleteUser(a).IsOk(), "delete sender");
    Inbox(peer, b, {cb});
    accounts.Put(a);
    Inbox(peer, b, {cb});
    Check(Send(peer, {a, b, 60}) == Outcome::Created, "recreated sender");
    Check(peer.DeleteUser(b).IsOk(), "delete recipient");
    Inbox(first, b, {});
    accounts.Put(b);
    Inbox(peer, b, {});
    Check(Send(first, {b, a, 70}) == Outcome::Created, "recreated recipient");
    Inbox(peer, c, {dc});
    std::cout << "PASS deletion from either side\n";
}

void Decisions(Accounts& accounts, IAuthStore& peer) {
    auto& first = accounts.store;
    const auto a = accounts.Add("decide_a"), b = accounts.Add("decide_b");
    const auto c = accounts.Add("decide_c");
    const Request ab{a, b, 101}, cb{c, b, 102};
    Check(Send(first, ab) == Outcome::Created, "send before rejection");
    const auto original = Inbox(peer, b, {ab}).front();
    Check(Send(peer, ab) == Outcome::AlreadyPending, "retry before decision");
    Check(Send(first, cb) == Outcome::Created, "other pending request");
    const auto other = Inbox(peer, b, {cb, original}).front();
    Check(other.request_id != original.request_id, "distinct pending IDs");
    Check(Decide(first, {a, c, 0, original.request_id}, true) == Decision::NotFound, "wrong recipient");
    Check(Decide(peer, {b, a, 0, original.request_id}, false) == Decision::NotFound, "sender cannot decide");
    Check(Decide(peer, {c, b, 0, original.request_id}, false) == Decision::NotFound, "wrong sender");
    Inbox(first, b, {other, original});
    Contacts(first, b, {});
    Contacts(peer, a, {});

    Check(Decide(peer, original, false) == Decision::Rejected, "reject pending request");
    Check(Decide(first, original, false) == Decision::NotFound, "duplicate rejection");
    Inbox(first, b, {other});
    Contacts(peer, a, {});
    Contacts(first, b, {});
    // Even if a caller resubmits the same record in the same second, the store assigns a new ID.
    Check(Send(first, original) == Outcome::Created, "send after rejection");
    const auto retry = Inbox(peer, b, {other, ab}).back();
    Check(retry.request_id != original.request_id, "reused rejected ID");
    Check(Decide(first, original, true) == Decision::NotFound, "stale acceptance");
    Check(Decide(peer, original, false) == Decision::NotFound, "stale rejection");
    Inbox(first, b, {other, retry});
    Check(Decide(peer, retry, true) == Decision::Accepted, "accept retry");
    Check(Decide(first, retry, true) == Decision::NotFound, "duplicate acceptance");
    Check(Decide(first, retry, false) == Decision::NotFound, "cannot reject accepted request");
    Check(Send(first, ab) == Outcome::AlreadyFriends, "resend to friend");
    Check(Send(peer, {b, a, 103}) == Outcome::AlreadyFriends, "reverse send to friend");
    Inbox(first, b, {other});
    Inbox(peer, a, {});
    Contacts(first, a, {b});
    Contacts(peer, b, {a});
    Contacts(peer, c, {});

    Check(Send(first, {b, c, 103}) == Outcome::IncomingPending, "unrelated pending pair preserved");
    Check(Decide(first, other, true) == Decision::Accepted, "second acceptance");
    const auto d = accounts.Add("decide_d");
    const Request bd{b, d, 104};
    Check(Send(peer, bd) == Outcome::Created, "outgoing pending");
    Contacts(peer, b, {a, c});
    ContactPage(first, b, a, {c}, false);
    const auto outgoing = Inbox(first, d, {bd}).front();
    Check(Decide(first, outgoing, true) == Decision::Accepted, "opposite side of contact list");
    accounts.Put(a, true);
    first.Close();
    Check(first.Open().IsOk(), "reopen after acceptance");
    Contacts(first, b, {a, c, d});
    ContactPage(peer, b, a, {c, d}, false);
    ContactPage(first, b, c, {d}, false);
    ContactPage(peer, c, a, {b}, false);
    Contacts(peer, a, {b});
    Contacts(first, d, {b});
    Contacts(first, c, {b});
    Inbox(peer, b, {});
    Check(first.DeleteUser(a).IsOk(), "delete accepted sender");
    accounts.Put(a);
    Contacts(first, a, {});
    Contacts(peer, b, {c, d});
    Check(peer.DeleteUser(b).IsOk(), "delete accepted recipient");
    accounts.Put(b);
    Contacts(first, c, {});
    Contacts(first, d, {});
    Contacts(peer, b, {});
    std::cout << "PASS decision ownership, same-second retries and symmetric contact lifecycle\n";
}

void ContactRemoval(Accounts& accounts, IAuthStore& peer) {
    auto& first = accounts.store;
    const auto a = accounts.Add("remove_a"), b = accounts.Add("remove_b"), c = accounts.Add("remove_c");
    const Request ab{a, b, 105}, bc{b, c, 106};
    Check(Send(first, bc) == Outcome::Created, "send unrelated request");
    const auto other = Inbox(peer, c, {bc}).front();
    Check(Decide(peer, other, true) == Decision::Accepted, "accept unrelated request");

    Check(Send(first, ab) == Outcome::Created, "send before removal");
    const auto original = Inbox(peer, b, {ab}).front();
    const auto id = original.request_id;
    bool found=true;
    Check(peer.HasContact(a,b,id,found).IsOk()&&!found,"pending contact lookup");
    Remove(first, a, b, id, false);
    Remove(peer, b, a, id, false);
    Inbox(first, b, {original});
    Check(Decide(peer, original, true) == Decision::Accepted, "accept before removal");
    Check(first.HasContact(a,b,id,found).IsOk()&&found,"forward lookup");
    Check(peer.HasContact(b,a,id,found).IsOk()&&found,"reverse lookup");
    Check(peer.HasContact(c,b,id,found).IsOk()&&!found,"different pair lookup");
    Check(!peer.HasContact(a,a,id,found).IsOk()&&!found,"self lookup");
    Remove(peer, c, b, id, false);
    Remove(first, a, c, id, false);
    Remove(first, a, b, other.request_id, false);
    Check(ContactPage(peer, b, {}, {a, c}, false) == RelationshipIds{id, other.request_id},
          "mixed-direction relationship order");
    Check(ContactPage(first, a, {}, {b}, false) == RelationshipIds{id}, "sender relationship ID");

    Remove(first, a, b, id, true);
    Check(peer.HasContact(b,a,id,found).IsOk()&&!found,"removed contact lookup");
    Remove(peer, b, a, id, false);
    Contacts(peer, a, {});
    Contacts(first, b, {c});
    Check(Send(first, original) == Outcome::Created, "resend after removal");
    const auto retry = Inbox(peer, b, {ab}).front();
    Check(retry.request_id != id, "reused removed relationship ID");
    Check(Decide(peer, retry, true) == Decision::Accepted, "accept after removal");
    Remove(first, a, b, id, false);
    Remove(peer, b, a, id, false);
    Check(ContactPage(first, b, {}, {a, c}, false) == RelationshipIds{retry.request_id, other.request_id},
          "stale removal affected replacement or unrelated relationship");
    Remove(peer, b, a, retry.request_id, true);
    Contacts(first, a, {});
    Contacts(peer, b, {c});
    Contacts(first, c, {b});
    std::cout << "PASS symmetric contact removal, pending protection and stale relationship IDs\n";
}

void DecisionRace(Accounts& accounts, IAuthStore& peer) {
    auto& first = accounts.store;
    const auto a = accounts.Add("race_sender"), b = accounts.Add("race_recipient");
    const Request ab{a, b, 110};
    Check(Send(first, ab) == Outcome::Created, "send before competing decisions");
    const auto pending = Inbox(peer, b, {ab}).front();
    std::latch ready(2);
    auto task = std::async(std::launch::async, [&] {
        ready.arrive_and_wait();
        return Decide(first, pending, true);
    });
    ready.arrive_and_wait();
    const auto reject = Decide(peer, pending, false);
    const auto accept = task.get();
    const bool accepted = accept == Decision::Accepted;
    Check((accepted && reject == Decision::NotFound) ||
          (accept == Decision::NotFound && reject == Decision::Rejected), "exactly one decision must win");
    Inbox(first, b, {});
    Contacts(first, a, accepted ? Ids{b} : Ids{});
    Contacts(peer, b, accepted ? Ids{a} : Ids{});
    Check(Send(peer, ab) == (accepted ? Outcome::AlreadyFriends : Outcome::Created), "decision race result");
    std::cout << "PASS concurrent acceptance and rejection\n";
}

void ResendRace(Accounts& accounts, IAuthStore& peer) {
    auto& first = accounts.store;
    const auto a = accounts.Add("resend_a"), b = accounts.Add("resend_b");
    const Request ab{a, b, 111};
    Check(Send(first, ab) == Outcome::Created, "send before concurrent retry");
    const auto original = Inbox(peer, b, {ab}).front();
    std::latch ready(2);
    auto task = std::async(std::launch::async, [&] {
        ready.arrive_and_wait();
        return Send(first, ab);
    });
    ready.arrive_and_wait();
    Check(Decide(peer, original, false) == Decision::Rejected, "reject during retry");
    const auto sent = task.get();
    if (sent == Outcome::Created) {
        const auto retry = Inbox(peer, b, {ab}).front();
        Check(retry.request_id != original.request_id, "concurrent retry reused ID");
    } else {
        Check(sent == Outcome::AlreadyPending, "wrong concurrent retry outcome");
        Inbox(peer, b, {});
    }
    Contacts(first, a, {});
    Contacts(peer, b, {});
    std::cout << "PASS concurrent resend and rejection\n";
}

void Race(Accounts& accounts, IAuthStore& peer, bool opposite) {
    auto& first = accounts.store;
    const auto a = accounts.Add(opposite ? "opposite_a" : "same_a");
    const auto b = accounts.Add(opposite ? "opposite_b" : "same_b");
    const Request left{a, b, 101};
    const Request right = opposite ? Request{b, a, 102} : Request{a, b, 102};
    std::latch ready(2);
    auto task = std::async(std::launch::async, [&] {
        ready.arrive_and_wait();
        return Send(first, left);
    });
    ready.arrive_and_wait();
    const auto r = Send(peer, right);
    const auto l = task.get();
    const auto other = opposite ? Outcome::IncomingPending : Outcome::AlreadyPending;
    Check((l == Outcome::Created && r == other) || (r == Outcome::Created && l == other),
          "race must produce exactly one winner and the right pending status");
    const auto& winner = l == Outcome::Created ? left : right;
    Inbox(first, winner.recipient_id, {winner});
    Inbox(peer, winner.sender_id, {});
    std::cout << (opposite ? "PASS opposite-direction race\n" : "PASS same-direction race\n");
}

void Ordering(Accounts& accounts, IAuthStore& peer) {
    const auto target = accounts.Add("ordered");
    Rows expected;
    for (int i = 0; i < 105; ++i) {
        // Include mixed case and ties crossing the 100-row boundary.
        const auto sender = accounts.Add((i % 2 ? "ordered_Z" : "ordered_a") + std::to_string(i));
        const Request request{sender, target, 4'200'000'000LL + (i % 7)};
        Check(Send(accounts.store, request) == Outcome::Created, "populate sorted inbox");
        expected.push_back(request);
    }
    std::sort(expected.begin(), expected.end(), [](const Request& x, const Request& y) {
        if (x.created_at_epoch_seconds != y.created_at_epoch_seconds)
            return x.created_at_epoch_seconds > y.created_at_epoch_seconds;
        return x.sender_id < y.sender_id;
    });
    Inbox(peer, target, Rows(expected.begin(), expected.begin() + 100));
    // The limit applies to the read, so the next row should become visible.
    Check(peer.DeleteUser(expected.front().sender_id).IsOk(), "delete newest request's sender");
    Inbox(accounts.store, target, Rows(expected.begin() + 1, expected.begin() + 101));
    accounts.Put(expected.front().sender_id);
    const auto page = Inbox(peer, target, Rows(expected.begin() + 1, expected.begin() + 101));
    std::cout << "PASS newest 100, byte-order ties and next row\n";

    Ids contacts;
    std::map<std::string, std::int64_t> accepted;
    const auto accept_page = [&](const Rows& rows) {
        for (const auto& request : rows) {
            Check(Decide(accounts.store, request, true) == Decision::Accepted, "accept ordered request");
            contacts.push_back(request.sender_id);
            accepted.emplace(request.sender_id, request.request_id);
        }
    };
    accept_page(page);
    std::sort(contacts.begin(), contacts.end());
    ContactPage(peer, target, {}, contacts, false); // Exactly 100 accepted and four pending.
    accept_page(Inbox(peer, target, Rows(expected.begin() + 101, expected.end())));
    Inbox(peer, target, {});
    std::sort(contacts.begin(), contacts.end());
    const Ids first(contacts.begin(), contacts.begin() + 100);
    const Ids last(contacts.begin() + 100, contacts.end());
    Contacts(peer, target, first);
    const auto first_ids = ContactPage(peer, target, {}, first, true);
    const auto last_ids = ContactPage(accounts.store, target, first.back(), last, false);
    for (std::size_t i = 0; i < first.size(); ++i)
        Check(first_ids[i] == accepted.at(first[i]), "first page relationship mismatch");
    for (std::size_t i = 0; i < last.size(); ++i)
        Check(last_ids[i] == accepted.at(last[i]), "second page relationship mismatch");
    ContactPage(peer, target, contacts.back(), {}, false);
    ContactPage(peer, target, contacts[3], Ids(contacts.begin() + 4, contacts.end()), false);
    ContactPage(peer, target, contacts[2], Ids(contacts.begin() + 3, contacts.end() - 1), true);
    Contacts(accounts.store, contacts.back(), {target});
    const auto outsider = accounts.Add("outsider");
    ContactPage(peer, outsider, first.back(), {}, false);
    ContactPage(accounts.store, contacts.back(), first.back(), {}, false);
    Check(peer.DeleteUser(contacts.front()).IsOk(), "delete first contact");
    Contacts(accounts.store, target, Ids(contacts.begin() + 1, contacts.begin() + 101));
    std::cout << "PASS first 100 contacts by byte order and next row\n";
    Check(peer.DeleteUser(first.back()).IsOk(), "delete cursor contact");
    ContactPage(accounts.store, target, first.back(), last, false);
    std::cout << "PASS exclusive contact pages, exact limit, isolation and deleted cursor\n";
}

void Run(const std::string& connection) {
    auto first = connection.empty() ? CreateInMemoryAuthStore() : CreatePostgresAuthStore(connection);
    auto second = connection.empty() ? nullptr : CreatePostgresAuthStore(connection);
    Accounts accounts{*first};
    const auto a = accounts.prefix + "a", b = accounts.prefix + "b";
    RejectSend(*first, {a, b, 1}, ErrorCode::InvalidState);
    Inbox(*first, b, {}, ErrorCode::InvalidState);
    Check(first->Open().IsOk(), "open first store");
    if (second) Check(second->Open().IsOk(), "open second store");
    Lifecycle(accounts, second.get());
    auto& peer = second ? *second : *first;
    Decisions(accounts, peer);
    ContactRemoval(accounts, peer);
    DecisionRace(accounts, peer);
    ResendRace(accounts, peer);
    Race(accounts, peer, true);
    Race(accounts, peer, false);
    Ordering(accounts, peer);
    accounts.Cleanup();
    if (second) second->Close();
    first->Close();
}
}

int main(int argc, char** argv) {
    try {
        const auto connection = TestConnection(argc, argv);
        Run(connection);
        std::cout << "PASS friend_request_store backend="
                  << (connection.empty() ? "memory" : "postgres") << '\n';
        return 0;
    } catch (const Failure& failure) {
        std::cerr << "FAIL FriendRequestStoreTests.cpp:" << failure.line << " " << failure.reason << '\n';
    } catch (...) {
        // Driver and exception text can include connection details.
        std::cerr << "FAIL unexpected friend request store exception\n";
    }
    return 1;
}
