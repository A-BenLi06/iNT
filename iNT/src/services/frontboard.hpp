#pragma once
#include "../runtime/display.hpp"
#include "kernel/darwin.h"
#include "../../third_party/ioswine/scene.hpp"
#include <optional>

namespace iuwp {
// The application-support and workspace services share a physical XPC
// connection. Each logical service is addressed by its own child channel.
struct FrontBoard {
    uint32_t callback;
    bool hid = false;
    uint64_t observer = 0, manager = 0, keyboard = 0;
    bool observesChanges = false, observesKeyboards = false;
    enum class Scene { none, creating, connected };
    Scene scene = Scene::none;
    bool active = false;
    uint64_t support = 0, workspace = 0;

    struct Delivery {
        uint32_t target = 0;
        std::vector<uint8_t> body{};
    };

    // Apply to a candidate state. The caller commits only after reserving
    // space for any outgoing message and validating its destination right.
    std::optional<Delivery> dispatch(const ioswine::xpc::Message& msg, uint32_t reply,
                                     std::string_view bundle, Display display) {
        if (msg.reverse.value_or(false) || (!msg.command.empty() && !msg.selector.empty())) return {};
        if (msg.command == "activate" && !msg.cid && !reply) {
            active = true;
            return Delivery{};
        }
        if (!active || !msg.cid || !*msg.cid) return {};
        auto cid = *msg.cid;
        if (hid) {
            // BackBoardServices multiplexes the observer and delivery
            // manager on a separate physical connection (ioswine bkshid.c).
            if (msg.command == "connect" && !reply && cid != observer && cid != manager && cid != keyboard) {
                if (msg.service == "BKHIDEventDeliveryObserver" && !observer) observer = cid;
                else if (msg.service == "BKHIDEventDeliveryManager" && !manager) manager = cid;
                else if (msg.service == "BKKeyboardService" && !keyboard) keyboard = cid;
                else if (!msg.service.empty()) return Delivery{callback, ioswine::scene::invalidate(cid)};
                else return {};
                return Delivery{};
            }
            if (msg.command == "invalidate" && !reply) {
                if (cid == observer) { observer = 0; observesChanges = false; }
                if (cid == manager) manager = 0;
                if (cid == keyboard) { keyboard = 0; observesKeyboards = false; }
                return Delivery{};
            }
            if (cid == observer && msg.selector == "setObservesDeferringChanges:" && msg.firstBoolean) {
                observesChanges = *msg.firstBoolean;
                return reply ? Delivery{reply, ioswine::xpc::channelReply(cid, std::nullopt)} : Delivery{};
            }
            if (cid == keyboard && msg.selector == "setObservingUsableKeyboardConnections:" && msg.firstBoolean) {
                observesKeyboards = *msg.firstBoolean;
                return reply ? Delivery{reply, ioswine::scene::keyboardDevices(cid)} : Delivery{};
            }
            if (reply) return Delivery{reply, ioswine::xpc::channelReply(cid, idroid::darwin::ENOTSUP_)};
            return msg.selector.empty() ? std::optional<Delivery>{} : Delivery{};
        }
        if (msg.command == "connect" && !reply && cid != support && cid != workspace) {
            if (msg.service == "com.apple.uis.applicationSupportService" && !support) support = cid;
            else if (msg.service == "com.apple.frontboard.workspace-service" && !workspace) workspace = cid;
            else if (!msg.service.empty()) return Delivery{callback, ioswine::scene::invalidate(cid)};
            else return {};
            return Delivery{};
        }
        if (msg.command == "invalidate" && !reply) {
            if (cid == support) support = 0;
            else if (cid == workspace) { workspace = 0; scene = Scene::none; }
            return Delivery{};
        }
        if (cid == support && reply && msg.selector == "initializeClientWithParameters:completion:")
            return Delivery{reply, ioswine::xpc::channelReply(cid)};
        if (cid == workspace && !reply && msg.selector == "handshakeWithRemnants:") {
            if (scene != Scene::none) return Delivery{};
            auto body = ioswine::scene::create(cid, bundle, display.width, display.height, display.scale);
            if (body.empty()) return {};
            scene = Scene::creating;
            return Delivery{callback, std::move(body)};
        }
        if (cid == workspace && scene != Scene::none &&
            msg.selector == "sceneID:didUpdateClientSettingsWithDiff:transitionContext:completion:" &&
            msg.sceneID == "sceneID:" + std::string(bundle) + "-default") {
            scene = Scene::connected;
            return reply ? Delivery{reply, ioswine::xpc::channelReply(cid)} : Delivery{};
        }
        // A valid send to a multiplexed connection is not a transport
        // failure. One-way calls can race channel invalidation. Answer
        // unsupported synchronous requests with the Darwin service error.
        if (reply) return Delivery{reply, ioswine::xpc::channelReply(cid, idroid::darwin::ENOTSUP_)};
        if (!msg.selector.empty()) return Delivery{};
        return {};
    }
};
} // namespace iuwp
