// Exercise the actual Mach and XPC entry points without a system directory.
#include "trust_fixture.hpp"
#include "../src/ipc/ports.hpp"
#include <cstdlib>
#include <thread>

using namespace trust_fixture;
using namespace idroid::gen;

// Only the guest memory and the daemon's responses are synthetic.
struct Guest {
    uint32_t words[4096]{};
    size_t current = 0;
    struct { bool hasThreadPointer() const { return true; } } memory;
    bool accessible(uint64_t at, size_t n, int, bool releasable = false) const {
        return !releasable && at <= sizeof words && n <= sizeof words - at;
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
    size_t nextMapping = sizeof words;
    uint32_t mapAnonymous(uint64_t& address, size_t n, auto&&...) {
        if (!accessible(nextMapping, n, 2)) return 3; // KERN_NO_SPACE
        address = nextMapping;
        nextMapping += n;
        return 0;
    }
    uint32_t machChange(const iuwp::Args&, bool) { return 4; }
    uint32_t remap(auto&&...) { return 4; }
    uint32_t capturePages(auto&&...) { return 4; }
    void promotePages(auto&&...) { std::abort(); }
    uint32_t mapPages(auto&&...) { return 4; }
};

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (false)

static int sameNameCopySend() {
    using namespace idroid::ipc;
    Guest guest;
    iuwp::Ports app(123);
    const auto task = app.trap(guest, M_task_self_trap, {});
    const auto port = app.trap(guest, M_mach_reply_port, {});
    constexpr auto insert = M__kernelrpc_mach_port_insert_right_trap;
    constexpr auto drop = M__kernelrpc_mach_port_deallocate_trap;
    constexpr auto type = M__kernelrpc_mach_port_type_trap;
    CHECK(app.trap(guest, insert, {task, port, port, 19}) == 17);
    CHECK(!app.trap(guest, insert, {task, port, port, 20}));
    CHECK(!app.trap(guest, insert, {task, port, port, 19}));
    CHECK(!app.trap(guest, drop, {task, port}));
    CHECK(!app.trap(guest, type, {task, port, 0}) && guest.words[0] == (TYPE_SEND | TYPE_RECEIVE));
    CHECK(!app.trap(guest, drop, {task, port}));
    CHECK(!app.trap(guest, type, {task, port, 0}) && guest.words[0] == TYPE_RECEIVE);
    CHECK(app.trap(guest, insert, {task, port, port, 19}) == 17);
    return 0;
}

// A failed OOL mapping consumes the message but still delivers later descriptors.
static int partialDelivery() {
    constexpr uint32_t vmError = 0x1000400c | 0x1000; // MACH_RCV_BODY_ERROR | MACH_MSG_VM_SPACE
    enum { direct, upward, downward };
    for (auto mode : {direct, upward, downward}) {
        iuwp::Ports app(123);
        Guest guest;
        auto trap = [&](int number, const iuwp::Args& args = {}) { return app.trap(guest, number, args); };
        auto carrier = trap(M_mach_reply_port);
        auto right = trap(M_mach_reply_port);
        // Only the last word is available for mappings. The first request needs two.
        constexpr uint64_t slot = sizeof guest.words - 4;
        guest.nextMapping = slot;
        uint32_t packet[]{0x80000014, 72, carrier, 0, 0, 42, 3,
                          256, 0, 0x01000100, 8,
                          right, 0, 16 << 16,
                          264, 0, 0x01000100, 4};
        uint32_t payload[]{1, 2, 0xc0ffee};
        CHECK(guest.copyOut(0, packet, sizeof packet) && guest.copyOut(256, payload, sizeof payload));
        CHECK(!trap(M_mach_msg_trap, {0, 1, sizeof packet}));
        CHECK(!app.canReceive(right) && app.messageSize(carrier) == sizeof packet);
        guest.words[264 / 4] = 0;

        constexpr uint64_t total = sizeof packet + 8; // default trailer
        uint64_t bottom = 1024, top = 4096;
        auto buffer = mode == downward ? top - total : bottom;
        if (mode == direct) {
            CHECK(trap(M_mach_msg_trap, {buffer, 0x102, 0, total, carrier}) == vmError);
        } else {
            struct { uint64_t ident; uint32_t fflags; int64_t data; uint64_t ext[4]; } e{carrier, 2, 0, {}};
            app.deliver(guest, e, top, bottom, mode == downward);
            CHECK(e.fflags == vmError && e.ext[0] == buffer && e.ext[1] == total);
            CHECK(top == (mode == downward ? buffer : 4096));
            CHECK(bottom == (mode == upward ? buffer + total : 1024));
        }
        auto* msg = guest.words + buffer / 4;
        CHECK(msg[1] == sizeof packet && msg[3] == carrier && msg[5] == 42 && msg[6] == 3);
        CHECK(!msg[7] && !msg[8] && !msg[10]);
        CHECK(msg[11] == right && msg[13] == (16 << 16) && app.canReceive(right));
        CHECK(msg[14] == slot && !msg[15] && msg[17] == 4 && guest.words[slot / 4] == payload[2]);
        CHECK(!app.messageSize(carrier));
    }
    std::puts("Partial OOL delivery and automatic kevent buffers passed");
    return 0;
}

// Follow ioswine's tests/host/launchd_listener_test.c with a private name.
// Exercise the same bootstrap port used by the trustd client below.
static int namedListeners(auto& msg, auto trap, auto send, uint32_t task, uint32_t bootstrap) {
    constexpr unsigned checkIn = 0x40000325, lookup = 0x40000324;
    constexpr unsigned tooLarge = idroid::ipc::MACH_RCV_TOO_LARGE;
    auto reply = trap(M_mach_reply_port);
    auto pending = trap(M_mach_reply_port);
    auto receive = [&](uint32_t port) { return trap(M_mach_msg_trap, {0, 0x102, 0, sizeof msg, port}); };
    auto destroy = [&](uint32_t port) {
        return trap(M__kernelrpc_mach_port_mod_refs_trap, {task, port, 1, UINT32_MAX});
    };
    auto registration = [](std::string_view name, uint64_t type = 6, uint64_t flags = 0) {
        return dictionary([&](Writer& w) {
            w.text("name", name);
            w.unsignedInteger("type", type);
            w.unsignedInteger("handle", 0);
            w.unsignedInteger("flags", flags);
        });
    };
    auto error = [&](int64_t code) {
        auto body = ioswine::xpc::reply(code);
        return msg[1] == 24 + body.size() && msg[5] == 0x20000000 &&
               !std::memcmp(msg + 6, body.data(), body.size());
    };
    auto check = [&](const Bytes& body) { return send(bootstrap, reply, checkIn, body, true); };
    auto name = dictionary([](Writer& w) { w.text("name", "org.iuwp.echo"); });
    auto request = registration("org.iuwp.echo");
    using iuwp::launchd::CheckIn;
    using iuwp::launchd::checkInName;
    const auto legacy = registration("org.iuwp.echo", 7);
    CHECK(checkInName(legacy, CheckIn::bootstrap) == "org.iuwp.echo");
    CHECK(!checkInName(legacy) && !checkInName(request, CheckIn::bootstrap));
    CHECK(!checkInName(registration("org.iuwp.echo", 7, 1), CheckIn::bootstrap));
    // The older bootstrap ABI is only enabled for a provisioned WSM route.
    CHECK(!send(bootstrap, reply, iuwp::launchd::bootstrapCheckIn, legacy, true) &&
          !(msg[0] & 0x80000000u));
    CHECK(!check({1, 2, 3, 4}) && error(22));
    CHECK(!check(registration("org.iuwp.echo", 7)) && error(124));
    CHECK(!check(registration("com.apple.trustd")) && error(124));
    CHECK(!check(registration("com.apple.system.notification_center")) && error(124));
    CHECK(!check(registration(IUWP_DISPLAY_SERVICE)) && error(124));
    // Reserve the name until the holder of MOVE_RECEIVE picks it up or drops it.
    CHECK(!send(bootstrap, pending, checkIn, request, false));
    CHECK(trap(M_mach_msg_trap, {0, 6, 0, 24, pending}) == tooLarge);
    CHECK(!check(request) && error(16));
    CHECK(!send(bootstrap, reply, lookup, name, true) && error(124));
    CHECK(trap(M_mach_msg_trap, {0, 2, 0, 24, pending}) == tooLarge);
    CHECK(!send(bootstrap, pending, checkIn, request, false));
    CHECK(!destroy(pending));
    CHECK(!check(request) && msg[6] == 1 && msg[9] == (16u << 16));
    auto listener = msg[7];
    CHECK(!check(request) && error(16));
    CHECK(!send(bootstrap, reply, lookup, name, true));
    CHECK(msg[6] == 1 && msg[7] == listener && msg[9] == (17u << 16));
    auto body = ioswine::xpc::reply(0, true, 123, 1);
    CHECK(msg[1] == 40 + body.size() && !std::memcmp(msg + 10, body.data(), body.size()));

    msg[0] = 0x810; // MPO_CONNECTION_PORT | MPO_INSERT_SEND_RIGHT
    msg[1] = msg[3] = 0;
    msg[2] = listener;
    CHECK(!trap(M__kernelrpc_mach_port_construct_trap, {task, 0, 0, 16}));
    auto connection = msg[4];
    auto match = [&](uint32_t service, uint32_t kr) {
        uint32_t words[]{0, 1, connection, service};
        Bytes args(sizeof words);
        std::memcpy(args.data(), words, sizeof words);
        return !send(task, reply, MIG_mach_port_is_connection_for_service, args, true) &&
               msg[8] == kr && (kr || (msg[1] == 44 && !msg[9] && !msg[10]));
    };
    CHECK(match(listener, 0));
    CHECK(!check(registration("org.iuwp.another")));
    auto other = msg[7];
    CHECK(match(other, 5));

    // Publishing survives a second MOVE_RECEIVE, even while in flight.
    auto carrier = trap(M_mach_reply_port);
    uint32_t move[]{0x80000014, 40, carrier, 0, 0, 42, 1, listener, 0, 16 << 16};
    std::memcpy(msg, move, sizeof move);
    CHECK(!trap(M_mach_msg_trap, {0, 1, sizeof move}));
    CHECK(!send(bootstrap, reply, 0x400000cf, name, true) && msg[7] == listener);
    CHECK(!send(listener, reply, 43, name, false));
    CHECK(match(listener, 5));
    CHECK(!receive(carrier) && msg[7] == listener && match(listener, 0));
    CHECK(!receive(listener) && msg[5] == 43);
    auto once = msg[2];
    CHECK(!trap(M__kernelrpc_mach_port_deallocate_trap, {task, once}));
    CHECK(!receive(reply) && msg[5] == 71);
    // Destroy the service before a delayed lookup is copied out. Reusing
    // its spelling must neither revive the stale right nor match the old peer.
    CHECK(!send(bootstrap, carrier, lookup, name, false));
    CHECK(!destroy(listener) && !check(request));
    auto replacement = msg[7];
    CHECK(replacement && replacement != listener && match(replacement, 5));
    CHECK(!receive(carrier) && msg[6] == 1 && !msg[7]);
    CHECK(!destroy(carrier) && !destroy(replacement) && !destroy(other) && !destroy(reply));
    std::puts("Named service registration, rights transfer and connection lifetime passed");
    return 0;
}

static int trustAuditSnapshot() {
    iuwp::trust::Channel channel;
    constexpr uint32_t caller = 403, replaced = 704;
    channel.client = caller;
    channel.request = request(Sample::tls);
    iuwp::Ports server(2);
    server.enableTrust({}, &channel);
    Guest guest;
    auto trap = [&](int number, const iuwp::Args& args = {}) { return server.trap(guest, number, args); };
    auto& msg = guest.words;
    auto reply = trap(M_mach_reply_port);
    auto task = trap(M_task_self_trap);
    const uint32_t getBootstrap[]{0x1513, 36, task, reply, 0, MIG_task_get_special_port_from_user, 0, 1, 4};
    std::memcpy(msg, getBootstrap, sizeof getBootstrap);
    CHECK(!trap(M_mach_msg_trap, {0, 3, sizeof getBootstrap, sizeof msg, reply}));
    const auto bootstrap = msg[7];
    CHECK(bootstrap == server.kernel.bootstrap);

    const auto checkIn = dictionary([](Writer& w) {
        w.text("name", "com.apple.trustd");
        w.unsignedInteger("type", 6);
        w.unsignedInteger("handle", 0);
        w.unsignedInteger("flags", 0);
    });
    uint32_t header[]{0x1513, uint32_t(24 + checkIn.size()), bootstrap, reply, 0, 0x40000325};
    std::memcpy(msg, header, sizeof header);
    std::memcpy(msg + 6, checkIn.data(), checkIn.size());
    CHECK(!trap(M_mach_msg_trap, {0, 3, header[1], sizeof msg, reply}));
    const auto listener = msg[7];
    CHECK(listener && server.canReceive(listener));

    // A later transport owner must never change a queued handshake or request.
    channel.client = replaced;
    auto receive = [&](uint32_t port, uint32_t expectedId) {
        if (trap(M_mach_msg_trap, {0, 0x03000102, 0, sizeof msg, port}) || msg[5] != expectedId)
            return false;
        const auto* trailer = msg + msg[1] / 4;
        return trailer[1] == 52 && trailer[6] == 501 && trailer[7] == 501 &&
               trailer[10] == caller && trailer[12] == 1;
    };
    CHECK(receive(listener, 0x77303074));
    auto peer = msg[7];
    CHECK(peer && server.canReceive(peer));
    CHECK(receive(peer, 0x40000000));
    return 0;
}

static int hybridNotificationRight() {
    using iuwp::SessionIpc;
    using idroid::ipc::TYPE_SEND;
    constexpr std::string_view serviceName = "com.apple.system.notification_center";
    iuwp::SessionIpc supervisor;
    CHECK(supervisor.bootRoot({1, 0, 0, 1}));
    auto service = supervisor.call(SessionIpc::allocate);
    auto privateBootstrap = supervisor.call(SessionIpc::allocate);
    CHECK(service && privateBootstrap);
    CHECK(!supervisor.call(SessionIpc::insert, service) && !supervisor.call(SessionIpc::insert, privateBootstrap));

    auto bootstrapRequest = [](iuwp::Ports& app, Guest& guest, std::string_view name, uint32_t id) {
        const auto task = app.trap(guest, M_task_self_trap, {});
        auto reply = app.trap(guest, M_mach_reply_port, {});
        const uint32_t getBootstrap[]{0x1513, 36, task, reply, 0, MIG_task_get_special_port_from_user, 0, 1, 4};
        std::memcpy(guest.words, getBootstrap, sizeof getBootstrap);
        auto kr = app.trap(guest, M_mach_msg_trap, {0, 3, sizeof getBootstrap, sizeof guest.words, reply});
        if (kr) return kr;
        const auto bootstrap = guest.words[7];
        const auto dictionaryBytes = dictionary([&](Writer& w) {
            w.text("name", name);
            if (id == 0x40000325) {
                w.unsignedInteger("type", 6);
                w.unsignedInteger("handle", 0);
                w.unsignedInteger("flags", 0);
            }
        });
        uint32_t header[] = {0x1513, uint32_t(24 + dictionaryBytes.size()), bootstrap, reply, 0, id};
        std::memcpy(guest.words, header, sizeof header);
        std::memcpy(guest.words + 6, dictionaryBytes.data(), dictionaryBytes.size());
        return app.trap(guest, M_mach_msg_trap, {0, 3, header[1], sizeof guest.words, reply});
    };
    auto denied = [](const Guest& guest, int error) {
        auto expected = ioswine::xpc::reply(error);
        return guest.words[1] == 24 + expected.size() &&
               !std::memcmp(guest.words + 6, expected.data(), expected.size());
    };
    Guest guest;
    iuwp::Ports outside(42);
    CHECK(!bootstrapRequest(outside, guest, serviceName, 0x400000cf) && denied(guest, 124));

    auto adopt = [&](iuwp::Ports& app, iuwp::NotificationGrant& grant) -> int {
        const auto originalBootstrap = app.kernel.bootstrapPort;
        auto& client = grant.client;
        CHECK(client.endpoint.name && grant.lease);
        CHECK(!outside.adoptNotificationService(client));
        CHECK(app.adoptNotificationService(client));
        CHECK(!client.endpoint.name && !client.endpoint.attached && !client.endpoint.input && !client.endpoint.output);
        CHECK(!app.adoptNotificationService(client));
        CHECK(app.kernel.bootstrapPort == originalBootstrap &&
              std::ranges::all_of(app.kernel.registered, [](auto name) { return !name; }));
        return 0;
    };

    auto roundtrip = [&](iuwp::Ports& app, const iuwp::BootAudit& audit, uint32_t lookup) -> int {
        CHECK(!bootstrapRequest(app, guest, "com.apple.xpc.launchd", lookup) && denied(guest, 124));
        CHECK(!bootstrapRequest(app, guest, serviceName, 0x40000325) && denied(guest, 124));

        CHECK(!bootstrapRequest(app, guest, serviceName, lookup));
        const uint32_t target = guest.words[7];
        CHECK(target && guest.words[9] == 17u << 16 && !app.canReceive(target));
        auto expected = ioswine::xpc::reply(0, true, audit.pid, audit.version);
        CHECK(guest.words[1] == 40 + expected.size() && !std::memcmp(guest.words + 10, expected.data(), expected.size()));
        auto task = app.trap(guest, M_task_self_trap, {});
        CHECK(!app.trap(guest, M__kernelrpc_mach_port_type_trap, {task, target, 256}) && guest.words[64] == TYPE_SEND);
        CHECK(!app.trap(guest, M__kernelrpc_mach_port_deallocate_trap, {task, target}));
        CHECK(!bootstrapRequest(app, guest, serviceName, lookup) && guest.words[7] == target);
        const auto request = dictionary([](Writer& w) { w.unsignedInteger("nonce", 2837); });
        auto reply = app.trap(guest, M_mach_reply_port, {});
        uint32_t header[] = {0x1513, uint32_t(24 + request.size()), target, reply, 0, 0x40000000};
        std::memcpy(guest.words, header, sizeof header);
        std::memcpy(guest.words + 6, request.data(), request.size());
        CHECK(!app.trap(guest, M_mach_msg_trap, {0, 1, header[1]}));
        std::vector<uint8_t> wire(512), aux;
        CHECK(!supervisor.poll(service, wire, aux));
        CHECK(supervisor.lastBootAudit().token() == audit.token());
        CHECK(!std::memcmp(wire.data() + 24, request.data(), request.size()));
        uint32_t once = 0;
        std::memcpy(&once, wire.data() + 8, 4);
        uint32_t response[] = {18, uint32_t(24 + request.size()), once, 0, 0, 0x20000000};
        wire.resize(response[1]);
        std::memcpy(wire.data(), response, sizeof response);
        CHECK(!supervisor.send(wire, aux, 0));
        app.fireTimers();
        CHECK(!app.trap(guest, M_mach_msg_trap, {0, 0x102, 0, sizeof guest.words, reply}));
        CHECK(guest.words[5] == response[5] && !std::memcmp(guest.words + 6, request.data(), request.size()));
        return 0;
    };
    iuwp::BootAudit firstAudit{30, 501, 501, 4}, secondAudit{31, 501, 501, 5};
    iuwp::Ports first(30), second(31);
    auto firstGrant = supervisor.copyNotificationService(service, firstAudit);
    auto secondGrant = supervisor.copyNotificationService(service, secondAudit);
    CHECK(!adopt(first, firstGrant) && !adopt(second, secondGrant));
    CHECK(!roundtrip(first, firstAudit, 0x400000cf));

    CHECK(!bootstrapRequest(first, guest, serviceName, 0x400000cf));
    const auto firstReply = first.trap(guest, M_mach_reply_port, {});
    const uint32_t request[] = {0x1513, 24, guest.words[7], firstReply, 0, 0xab12};
    std::memcpy(guest.words, request, sizeof request);
    CHECK(!first.trap(guest, M_mach_msg_trap, {0, 3, sizeof request, sizeof guest.words, firstReply}));
    CHECK(first.blocking);
    firstGrant.lease.reset();
    std::vector<uint8_t> wire(512), aux;
    CHECK(supervisor.poll(service, wire, aux) == idroid::ipc::MACH_RCV_TIMED_OUT);
    first.fireTimers();
    bool resumed = false;
    first.pollReceivers(guest, [&](size_t thread, uint32_t result) { resumed = thread == guest.current && !result; });
    CHECK(resumed && first.canReceive(firstReply) && guest.words[5] == 71);
    CHECK(!bootstrapRequest(first, guest, serviceName, 0x400000cf) && denied(guest, 113));
    CHECK(!roundtrip(second, secondAudit, 0x40000324));

    auto idleGrant = supervisor.copyNotificationService(service, {32, 501, 501, 6});
    iuwp::Ports idle(32);
    CHECK(!adopt(idle, idleGrant));
    idleGrant.lease.reset();
    idle.fireTimers();
    CHECK(idle.nextTimer() == std::chrono::steady_clock::time_point::max());

    auto revokedBeforeAttach = supervisor.copyNotificationService(service, {33, 501, 501, 7});
    CHECK(revokedBeforeAttach.client.endpoint.name && revokedBeforeAttach.lease);
    revokedBeforeAttach.lease.reset();
    iuwp::Ports unlaunched(33);
    CHECK(!unlaunched.adoptNotificationService(revokedBeforeAttach.client));
    CHECK(!supervisor.copyNotificationService(service, {32, 0, 0, 6}).client.endpoint.name);
    CHECK(!supervisor.copyNotificationService(service, {32, 501, 501, 0}).client.endpoint.name);
    CHECK(!supervisor.copyNotificationService(service, {UINT32_MAX, 501, 501, 6}).client.endpoint.name);
    CHECK(!supervisor.copyNotificationService(service, {32, 501, 501, UINT32_MAX}).client.endpoint.name);
    CHECK(!supervisor.call(SessionIpc::destroy, service));
    CHECK(!bootstrapRequest(second, guest, serviceName, 0x400000cf) && denied(guest, 113));
    CHECK(!supervisor.copyNotificationService(service, {32, 501, 501, 6}).client.endpoint.name);
    CHECK(!supervisor.call(SessionIpc::destroy, privateBootstrap));
    std::puts("Hybrid service grant, audit snapshot, isolated revocation and service retirement passed");
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--hybrid-notify") return hybridNotificationRight();
    CHECK(!sameNameCopySend());
    CHECK(!partialDelivery());
    CHECK(!trustAuditSnapshot());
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
    CHECK(!namedListeners(msg, trap, send, task, bootstrap));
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
    // The daemon can exit between notifying the application scheduler and
    // the scheduler collecting this already validated send-once reply.
    channel.close();
    daemon.join();
    app.fireTimers();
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
