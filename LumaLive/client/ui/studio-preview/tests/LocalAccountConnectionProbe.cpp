// Explicit local diagnostic. No user input, account operations or saved settings.
#include "IAccountService.hpp"
#include "common/AuthTls.hpp"
#include "contracts/auth/AuthWire.hpp"
#include <cstdio>

namespace {
namespace tls = luma::auth::tls;
namespace wire = luma::contracts::auth::wire;
constexpr char Host[] = "127.0.0.1";
constexpr unsigned short Port = 9100;

struct Socket {
    SOCKET value = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
};

// IAccountService exposes Connect/Stop but no Ping. Use a second bounded
// connection with the same TLS transport, trust file and wire protocol.
bool Ping(const std::filesystem::path& ca) {
    auto context = tls::Context::Create(false, ca);
    if (!context) return false;
    Socket peer;
    u_long enabled = 1;
    if (peer.value == INVALID_SOCKET || ioctlsocket(peer.value, FIONBIO, &enabled)) return false;
    sockaddr_in endpoint{};
    endpoint.sin_family = AF_INET;
    endpoint.sin_port = htons(Port);
    if (InetPtonA(AF_INET, Host, &endpoint.sin_addr) != 1) return false;
    if (connect(peer.value, reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint))) {
        if (WSAGetLastError() != WSAEWOULDBLOCK ||
            !tls::Wait(peer.value, true, tls::Clock::now() + std::chrono::seconds(5))) return false;
        int error = 0, length = sizeof(error);
        if (getsockopt(peer.value, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) || error)
            return false;
    }
    tls::Channel channel;
    if (!channel.Open(context, peer.value, false, Host)) return false;
    const auto request = wire::encode({wire::Type::Ping, {}});
    const auto expected = wire::encode({wire::Type::Pong, {}});
    const auto deadline = tls::Clock::now() + std::chrono::seconds(5);
    if (channel.Write(request.data(), int(request.size()), deadline) != int(request.size())) return false;
    for (char value : expected) {
        char received{};
        if (channel.Read(&received, 1, deadline) != 1 || received != value) return false;
    }
    return true;
}

int Check() {
    if (tls::DevelopmentMode()) return 2;
    auto ca = std::filesystem::path(tls::Environment(L"LUMALIVE_AUTH_TLS_CA_FILE"));
    if (ca.empty()) ca = tls::ExecutableDirectory() / L"lumalive-auth-ca.pem";
    if (!ca.is_absolute() || !std::filesystem::is_regular_file(ca)) return 2;

    auto client = luma::client::account::CreateAccountService();
    const auto connection = client->Connect(Host, Port);
    if (!connection.success) {
        if (connection.code == "tls_configuration") return 2;
        if (connection.code == "tls_failed") return 3;
        return 4;
    }
    if (!client->IsRunning() || !client->Stop().success || client->IsRunning()) return 5;
    return Ping(ca) ? 0 : 6;
}
} // namespace

int main() {
    int result = 7;
    try { result = Check(); } catch (...) { /* Never print exception details. */ }
    if (result) std::fprintf(stderr, "Local TLS connection probe failed (%d)\n", result);
    else std::puts("PASS: account client TLS connect, stop and TLS ping/pong");
    return result;
}
