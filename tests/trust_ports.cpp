// Exercise the actual Mach and XPC entry points without a system directory.
#include "trust_fixture.hpp"
#include "../src/ports.hpp"
#include <thread>

using namespace trust_fixture;
using namespace idroid::gen;

// Only the guest memory and the daemon's responses are synthetic.
struct Guest {
    uint32_t words[4096]{};
    size_t current = 0;
    struct { bool hasThreadPointer() const { return true; } } memory;
    bool accessible(uint64_t at, size_t n, int) const {
        return at <= sizeof words && n <= sizeof words - at;
    }
    bool copyIn(uint64_t at, void* out, size_t n) {
        if (!accessible(at, n, 1)) return false;
        std::memcpy(out, reinterpret_cast<uint8_t*>(words) + at, n);
        return true;
    }
    bool copyOut(uint64_t at, const void* in, size_t n) {
        if (!accessible(at, n, 2)) return false;
        std::memcpy(reinterpret_cast<uint8_t*>(words) + at, in, n);
        return true;
    }
    uint32_t mapAnonymous(auto&&...) { return 4; }
    uint32_t remap(auto&&...) { return 4; }
};

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (false)

int main() {
    iuwp::trust::Channel channel;
    iuwp::Ports app(123);
    app.enableTrust([&]() -> auto& { return channel; }, nullptr);
    Guest guest;
    auto& msg = guest.words;
    auto trap = [&](int number, const iuwp::Args& args = {}) { return app.trap(guest, number, args); };
    auto task = trap(M_task_self_trap);
    auto first = trap(M_mach_reply_port);
    auto second = trap(M_mach_reply_port);
    auto connection = trap(M_mach_reply_port);
    auto callback = trap(M_mach_reply_port);
    auto send = [&](uint32_t remote, uint32_t local, uint32_t id, const Bytes& body, bool sync) {
        uint32_t header[] = {0x1513, uint32_t(body.size() + 24), remote, local, 0, id};
        std::memcpy(msg, header, sizeof header);
        std::memcpy(msg + 6, body.data(), body.size());
        return trap(M_mach_msg_trap, {0, sync ? 3u : 1u, msg[1], sizeof msg, local});
    };
    CHECK(!send(task, first, MIG_task_get_special_port_from_user, {0,0,0,0,1,0,0,0,4,0,0,0}, true));
    auto bootstrap = msg[7];
    auto lookup = dictionary([](Writer& w) { w.text("name", "com.apple.trustd"); });
    CHECK(!send(bootstrap, first, 0x400000cf, lookup, true));
    auto service = msg[7];
    CHECK(service && service == app.kernel.trustPort);
    CHECK(!trap(M__kernelrpc_mach_port_insert_right_trap, {task, connection, connection, 20}));
    uint32_t connect[]{0x80000013, 52, service, 0, 0, 0x77303074, 2,
                       connection, 0, 16 << 16, callback, 0, 20 << 16};
    std::memcpy(msg, connect, sizeof connect);
    CHECK(!trap(M_mach_msg_trap, {0, 1, sizeof connect}));
    auto requestBody = request(Sample::tls);
    CHECK(!send(connection, first, 0x10000000, requestBody, false));
    CHECK(!send(connection, second, 0x40000000, requestBody, true));
    CHECK(app.blocking && app.awaitingService() && !app.messageSize(first) && !app.messageSize(second));
    // The pending send-once right must appear in mach_port_status.
    auto pending = [&](uint32_t port, uint32_t expected) {
        msg[0] = 10;
        return !trap(M__kernelrpc_mach_port_get_attributes_trap, {task, port, 2, 4, 0}) &&
               msg[1 + 5] == expected;
    };
    CHECK(pending(first, 1) && pending(second, 1));
    CHECK(!trap(M__kernelrpc_mach_port_mod_refs_trap, {task, first, 1, UINT32_MAX}));
    CHECK(!app.canReceive(first));
    auto discarded = dictionary([](Writer& w) { w.integer("result", 4); });
    auto kept = dictionary([](Writer& w) { w.integer("result", 5); });
    CHECK(channel.receive() && channel.request == requestBody);
    CHECK(channel.receive(discarded) && channel.request == requestBody);
    app.fireTimers();
    CHECK(app.awaitingService() && !app.messageSize(second) && pending(second, 1));
    std::thread daemon([&] { channel.receive(kept); });
    app.waitForService(std::chrono::steady_clock::now() + std::chrono::seconds(5));
    app.fireTimers();
    channel.close();
    daemon.join();
    CHECK(!app.awaitingService() && pending(second, 0));
    unsigned woke = 0;
    app.pollReceivers(guest, [&](size_t thread, uint32_t code) {
        if (thread == guest.current && !code) ++woke;
    });
    CHECK(woke == 1 && msg[3] == second && msg[5] == 0x20000000);
    CHECK(msg[1] == 24 + kept.size() && !std::memcmp(msg + 6, kept.data(), kept.size()));
    CHECK(!app.messageSize(second));
    // A dead daemon produces a failure rather than forwarding a stale reply.
    CHECK(!send(connection, second, 0x40000000, requestBody, true));
    auto failure = iuwp::trust::reply(iuwp::trust::Verdict::unsupported, {});
    CHECK(msg[1] == 24 + failure.size() && !std::memcmp(msg + 6, failure.data(), failure.size()));
    std::puts("Asynchronous trustd port rights, reply routing and daemon shutdown passed");
}
