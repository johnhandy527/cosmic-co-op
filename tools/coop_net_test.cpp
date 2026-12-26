#include "coop_net.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#endif
#include <enet/enet.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace g2c;
using namespace std::chrono_literals;

// Ask the OS for an unused UDP port. The socket must be released before the runtime
// binds it, so callers retry that handoff a bounded number of times if another
// process wins the race. ENet keeps this portable across Windows and Unix.
int availableUdpPort() {
    const ENetSocket socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if (socket == ENET_SOCKET_NULL) return 0;
    ENetAddress address{};
    const bool bound = enet_socket_bind(socket, &address) == 0 &&
                       enet_socket_get_address(socket, &address) == 0;
    enet_socket_destroy(socket);
    return bound ? address.port : 0;
}

int exercise(bool relay) {
    struct StopRelay {
        bool running = false;
        ~StopRelay() { if (running) roomServerStop(); }
    } stop;
    constexpr int portAttempts = 16;
    int gamePort = 0, relayPort = 0;
    if (relay) {
        for (int attempt = 0; attempt < portAttempts && !stop.running; ++attempt) {
            relayPort = availableUdpPort();
            if (relayPort) stop.running = roomServerStart(relayPort);
        }
        if (!stop.running) {
            std::fprintf(stderr, "Could not bind a relay UDP port after %d attempts\n", portAttempts);
            return 1;
        }
    }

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
    bool hosting = false;
    for (int attempt = 0; attempt < portAttempts && !hosting; ++attempt) {
        gamePort = availableUdpPort();
        if (!gamePort) continue;
        host.requestHost(gamePort, 2, {}, relay);
        host.poll();  // Process this bind attempt, not a previous attempt's status.
        hosting = host.status().mode == Mode::Hosting;
        if (!hosting && host.status().mode != Mode::Failed) break;
    }
    if (!hosting) return fail("Could not bind a host UDP port after startup attempts");
    if (relay && !waitFor([&] { return CoopNet::isRoomCode(host.status().roomCode); }))
        return fail("Host did not receive a room code");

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

    // status() is a throttled snapshot: the initial host-only roster is not
    // evidence that a disconnect was observed. First observe this guest by id.
    const auto guestId = guest.localId();
    if (!waitFor([&] {
            const auto status = host.status();
            return status.mode == Mode::Hosting && status.players.size() == 2 &&
                   std::any_of(status.players.begin(), status.players.end(),
                               [&](const CoopPlayerInfo& p) { return p.present && p.id == guestId; });
        })) return fail("Host did not publish the joined guest");

    guest.requestDisconnect();
    if (!waitFor([&] {
            const auto status = host.status();
            return guest.status().mode == Mode::Off && status.mode == Mode::Hosting &&
                   status.players.size() == 1 && status.players.front().present &&
                   status.players.front().id == host.localId();
        }))
        return fail("Host did not see the guest disconnect");
    return 0;
}

}  // namespace

int main() {
    if (enet_initialize() != 0) {
        std::fprintf(stderr, "ENet initialization failed\n");
        return 1;
    }
    const int result = exercise(false) || exercise(true);
    enet_deinitialize();
    return result;
}
