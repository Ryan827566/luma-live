// Local visual QA fixture: real signaling clients, all physical devices OFF.
#include "MeetingSession.hpp"
#include "TcpSignalingServer.hpp"
#include <array>
#include <chrono>
#include <iostream>
#include <thread>

using Session = luma::client::ui::preview::MeetingSession;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

int main() {
    luma::server::signaling::TcpSignalingServer server;
    const auto port = server.StartLoopback();
    if (!port) {
        std::cerr << "Cannot start loopback meeting listener\n";
        return 1;
    }
    constexpr char room[] = "ui-review";
    std::cout << "READY: 127.0.0.1:" << port << " / " << room << " [loopback]" << std::endl;
    if (!std::cout) return 1;

    std::array<Session, 2> guests;
    // A fast host can end the meeting in the same Poll batch as Joined.
    // MeetingSession only enters Ended from Joined.
    const auto hasJoined = [](const Session& guest) {
        return guest.GetState() == Session::State::Joined || guest.GetState() == Session::State::Ended;
    };
    bool joined = false;
    const auto end = Clock::now() + 30s;
    auto retry = Clock::now();
    while (Clock::now() < end) {
        // The driver creates the room after reading READY.
        if (!joined && Clock::now() >= retry) {
            for (std::size_t i = 0; i < guests.size(); ++i) {
                const auto state = guests[i].GetState();
                if (state == Session::State::Offline || state == Session::State::Failed)
                    guests[i].Start("127.0.0.1", port, room, i == 0 ? "review-alex" : "review-sam", false);
            }
            retry = Clock::now() + 500ms;
        }
        for (auto& guest : guests) guest.Poll();
        if (!joined && hasJoined(guests[0]) && hasJoined(guests[1])) {
            std::cout << "JOINED: two real participants, cameras and microphones off" << std::endl;
            joined = true;
        }
        if (joined && guests[0].GetState() == Session::State::Ended &&
            guests[1].GetState() == Session::State::Ended) return 0;
        std::this_thread::sleep_for(10ms);
    }
    std::cerr << "Timed out waiting for both guests to join and observe meeting end\n";
    return 1;
}
