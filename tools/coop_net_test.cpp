#include "coop_net.hpp"

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace g2c;
using namespace std::chrono_literals;

int exercise(bool relay) {
    constexpr int gamePort = 42385, relayPort = 42386;
    if (relay && !roomServerStart(relayPort)) return 1;

    struct StopRelay {
        bool running;
        ~StopRelay() { if (running) roomServerStop(); }
    } stop{relay};

    CoopNet host, guest;
    using Mode = CoopStatus::Mode;
    auto waitFor = [&](auto ready) {
        const auto end = std::chrono::steady_clock::now() + 5s;
        do {
            host.poll();
            guest.poll();
            if (ready()) return true;
            if (host.status().mode == Mode::Failed || guest.status().mode == Mode::Failed) return false;
            std::this_thread::sleep_for(2ms);
        } while (std::chrono::steady_clock::now() < end);
        return false;
    };
    auto fail = [&](const char* what) {
        std::fprintf(stderr, "%s (%s, host: %s; guest: %s)\n", what, relay ? "relay" : "direct",
                     host.status().message.c_str(), guest.status().message.c_str());
        return 1;
    };

    host.setName("Test host");
    guest.setName("Test guest");
    if (relay) {
        const std::string address = "127.0.0.1:" + std::to_string(relayPort);
        host.setRelay(address);
        guest.setRelay(address);
        guest.setForceRelay(true);
    }
    std::vector<u8> save(12448);
    for (std::size_t i = 0; i < save.size(); ++i) save[i] = static_cast<u8>(i * 71);
    host.setHostSave(save, 2);
    host.requestHost(gamePort, 2, {}, relay);
    if (!waitFor([&] {
            const auto status = host.status();
            return status.mode == Mode::Hosting && (!relay || CoopNet::isRoomCode(status.roomCode));
        })) return fail("Host did not start");

    guest.requestJoin(relay ? host.status().roomCode : "127.0.0.1", gamePort);
    if (!waitFor([&] { return guest.status().mode == Mode::Joined && guest.hostSaveArrived(); }))
        return fail("Could not join and receive a save");
    std::vector<u8> receivedSave;
    int file = 0;
    if (!guest.takeHostSave(receivedSave, file) || receivedSave != save || file != 2 || guest.status().relayed != relay)
        return fail("Wrong save bytes, save slot, or connection path");

    const std::vector<u8> toGuest{0x00, 0xDA, 0xFF}, toHost{0xA5, 0xFF, 0x00};
    host.sendWorld(toGuest);
    guest.sendWorld(toHost);
    bool guestEvent = false, hostEvent = false;
    if (!waitFor([&] {
            std::vector<CoopWorldEvent> events;
            guest.takeWorld(events);
            for (const auto& e : events) guestEvent |= e.payload == toGuest && e.from == host.localId();
            events.clear();
            host.takeWorld(events);
            for (const auto& e : events) hostEvent |= e.payload == toHost && e.from == guest.localId();
            return guestEvent && hostEvent;
        })) return fail("World events did not arrive in both directions");

    guest.requestDisconnect();
    if (!waitFor([&] { return guest.status().mode == Mode::Off && host.status().players.size() == 1; }))
        return fail("Host did not see the guest disconnect");
    return 0;
}

}  // namespace

int main() { return exercise(false) || exercise(true); }
