#include "../third_party/ioswine/scene.hpp"
#include <bit>
#include <fstream>
#include <limits>

namespace wire = ioswine::xpc::detail;
using ioswine::scene::create;

// Walk a body already validated by decode(). Inspect fields at their actual
// paths so a matching byte sequence in a different object cannot pass.
struct Value {
    std::span<const uint8_t> bytes;

    wire::Reader payload(wire::Type expected) const {
        wire::Reader r{bytes};
        uint32_t type;
        if (!r.word(type) || type != expected) return {};
        return r;
    }
    Value child(wire::Type type, std::string_view key, uint32_t index) const {
        auto r = payload(type);
        uint32_t size, count;
        if (!r.word(size) || size != r.bytes.size() || !r.word(count)) return {};
        for (uint32_t i = 0; i < count; ++i) {
            std::string_view name;
            if (type == wire::dictionary && !r.key(name)) return {};
            auto start = r.bytes;
            wire::Decoded ignored;
            if (!r.value(0, wire::Field::other, ignored)) return {};
            if (type == wire::dictionary ? name == key : i == index)
                return {start.first(start.size() - r.bytes.size())};
        }
        return {};
    }
    Value operator[](std::string_view key) const { return child(wire::dictionary, key, 0); }
    Value at(uint32_t index) const { return child(wire::array, {}, index); }
    bool text(std::string_view expected) const {
        std::string_view value;
        return payload(wire::string).text(value) && value == expected;
    }
    bool number(uint64_t expected, wire::Type type = wire::unsignedInt) const {
        auto r = payload(type);
        uint32_t lo, hi;
        return r.word(lo) && r.word(hi) && (lo | uint64_t(hi) << 32) == expected;
    }
    bool real(double expected) const { return number(std::bit_cast<uint64_t>(expected), wire::real); }
    bool reals(std::initializer_list<double> values) const {
        uint32_t index = 0;
        for (auto value : values) if (!at(index++).real(value)) return false;
        return at(index).bytes.empty();
    }
    Value setting(uint64_t id, std::string_view cls) const {
        for (uint32_t i = 0;; ++i) {
            auto tuple = at(i);
            if (tuple.bytes.empty()) return {};
            if (!tuple.at(0).number(id)) continue;
            auto object = tuple.at(1);
            if (!tuple.at(2).number(1, wire::signedInt) || !object["__BSXPCSecureClass"].text(cls))
                return {};
            return object["__BSXPCSecureValue"];
        }
    }
};

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)

static int checkScene(uint64_t cid, std::string bundle, double width, double height,
                      double scale, uint64_t preferred, double overrideScale,
                      std::vector<uint8_t> bytes = {}) {
    if (bytes.empty()) bytes = create(cid, bundle, width, height, scale);
    auto message = ioswine::xpc::decode(bytes);
    CHECK(message && message->cid == cid && message->reverse == true);
    CHECK(message->selector == "createSceneWithIdentity:parameters:transitionContext:completion:");
    Value root{std::span(bytes).subspan(8)};
    CHECK(root["bsxpc"].bytes.empty());
    auto identity = root["1"], parameters = root["2"];
    auto sceneID = "sceneID:" + bundle + "-default";
    CHECK(identity["bsx_class"].text("FBSSceneIdentity") && identity["w"].text("default"));
    CHECK(identity["i"].text(sceneID) && identity["iw"].text(sceneID));
    CHECK(parameters["bsx_class"].text("FBSSceneParameters"));
    CHECK(parameters["specification"].text("UIApplicationSceneSpecification"));
    CHECK(root["3"]["bsx_class"].text("UIApplicationSceneTransitionContext"));

    auto settings = parameters["settings"];
    CHECK(settings["bsx_class"].text("FBSSceneSettingsDiff"));
    CHECK(settings["settingsClass"].text("UIApplicationSceneSettings"));
    auto objects = settings["mainDiff"]["_changes"]["objects"];
    auto frame = objects.setting(0x000010044a783a10ULL, "NSValue");
    CHECK(frame["bsx_class"].text("NSValue") && frame["type"].text("{CGRect={CGPoint=dd}{CGSize=dd}}"));
    auto data = frame["data"].payload(wire::data);
    uint32_t size, lo, hi;
    CHECK(data.word(size) && size == 32);
    for (double n : {0., 0., width, height})
        CHECK(data.word(lo) && data.word(hi) && std::bit_cast<double>(lo | uint64_t(hi) << 32) == n);

    auto display = objects.setting(0xed9405554827cd62ULL, "FBSDisplayConfiguration");
    CHECK(display["bsx_class"].text("FBSDisplayConfiguration"));
    auto w = width * scale, h = height * scale;
    CHECK(display["bounds"].reals({0, 0, width, height}));
    CHECK(display["nativeBounds"].reals({0, 0, w, h}) && display["pixelSize"].reals({w, h}));
    for (auto mode : {display["currentMode"], display["preferredMode"]}) {
        CHECK(mode["bsx_class"].text("FBSDisplayMode"));
        CHECK(mode["width"].number(uint64_t(w)) && mode["height"].number(uint64_t(h)));
        CHECK(mode["preferredScale"].number(preferred) && mode["scaleOverride"].real(overrideScale));
    }
    return 0;
}

static int checkVisibility(bool visible) {
    constexpr uint64_t cid = 0xe012345600000002;
    auto bytes = ioswine::scene::visibility(cid, "org.iuwp.scene", visible);
    auto msg = ioswine::xpc::decode(bytes);
    CHECK(msg && msg->cid == cid && msg->reverse == true);
    CHECK(msg->selector == "sceneID:updateWithSettingsDiff:transitionContext:completion:");
    Value root{std::span(bytes).subspan(8)};
    CHECK(root["bsxpc"].bytes.empty() && root["4"].bytes.empty());
    auto identity = root["1"], diff = root["2"], main = diff["mainDiff"];
    CHECK(identity["bsx_class"].text("FBSSceneIdentity") && identity["w"].text("default"));
    CHECK(identity["i"].text("sceneID:org.iuwp.scene-default"));
    CHECK(identity["iw"].text("sceneID:org.iuwp.scene-default"));
    CHECK(root["3"]["bsx_class"].text("UIApplicationSceneTransitionContext"));
    CHECK(diff["bsx_class"].text("FBSSceneSettingsDiff") && diff["otherDiff"].bytes.empty());
    CHECK(diff["settingsClass"].text("UIApplicationSceneSettings"));
    CHECK(main["bsx_class"].text("BSKeyedSettingsDiff"));
    auto remove = main["_flagRemovals"], changes = main["_changes"];
    if (!visible) {
        CHECK(changes.bytes.empty() && remove.at(0).text("foreground") && remove.at(1).bytes.empty());
    } else {
        CHECK(remove.bytes.empty() && changes["bsx_class"].text("BSMutableKeyedSettings"));
        CHECK(changes["BSKeys"].at(0).text("foreground") && changes["BSKeys"].at(1).bytes.empty());
        auto flags = changes["flags"];
        CHECK(flags.at(1).bytes.empty() && flags.at(0).at(0).number(0x2a71e1c084937645ULL));
        uint32_t value = 0;
        CHECK(flags.at(0).at(1).payload(wire::boolean).word(value) && value == 1);
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2) {
        std::ifstream file(argv[1], std::ios::binary);
        std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
        CHECK(!bytes.empty());
        return checkScene(0x8765432100000002ULL, "org.iuwp.frontboard", 393, 852, 3, 3, 0,
                          std::move(bytes));
    }
    if (int r = checkScene(0xfedcba9876543210ULL, "org.example.first", 393, 852, 3, 3, 0)) return r;
    if (int r = checkScene(42, "org.example.second", 800, 412, 2.5, 2, 2.5)) return r;
    if (int r = checkVisibility(false)) return r;
    if (int r = checkVisibility(true)) return r;
    if (int r = checkScene(1, std::string(175, 'a'), 640, 480, 0.5, 1, 0.5)) return r;
    CHECK(create(1, {}, 1, 1, 1).empty());
    CHECK(create(1, std::string_view("a\0b", 3), 1, 1, 1).empty());
    CHECK(create(1, std::string(176, 'a'), 1, 1, 1).empty());
    using Limits = std::numeric_limits<double>;
    for (auto bad : {0., -1., 0x1p64, Limits::infinity(), Limits::quiet_NaN()}) {
        CHECK(create(1, "a", bad, 1, 1).empty());
        CHECK(create(1, "a", 1, bad, 1).empty());
        CHECK(create(1, "a", 1, 1, bad).empty());
    }
    CHECK(create(1, "a", 0x1p63, 1, 2).empty());
    CHECK(create(1, "a", 1, 1, 0.5).empty());
    return 0;
}
