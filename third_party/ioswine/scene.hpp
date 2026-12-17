// MIT, Copyright (c) 2026 ioswine contributors. See LICENSE.
// Adapted from libsystem_kernel/src/{fakeboard.c,fakeboard_names.h,
// screen_geometry.h,xpcwire.c}, revision 6abc931e37d9c687ef03eb7d73f2ecf081ef236a.
#pragma once
#include "xpcwire.hpp"
#include <array>
#include <bit>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace ioswine::scene {
inline constexpr uint32_t mainDisplayID = 1;
inline constexpr char mainDisplayName[] = "LCD";
namespace detail {
namespace wire = ioswine::xpc::detail;

// Only inline values are needed for the scene callout. Each nested writer
// counts its own entries and patches the container length after its children.
struct Writer {
    std::vector<uint8_t>& bytes;
    uint32_t count = 0;

    void patch(size_t offset, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) bytes[offset + i] = uint8_t(value >> (8 * i));
    }
    void word(uint32_t value) {
        for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(uint8_t(value >> shift));
    }
    void wide(uint64_t value) {
        word(uint32_t(value));
        word(uint32_t(value >> 32));
    }
    void padded(std::string_view value) {
        bytes.insert(bytes.end(), value.begin(), value.end());
        do bytes.push_back(0); while (bytes.size() % 4);
    }
    void entry(std::string_view key, wire::Type type) {
        ++count;
        if (!key.empty()) padded(key); // Root and array elements have no key.
        word(type);
    }
    void text(std::string_view key, std::string_view value) {
        entry(key, wire::string);
        word(uint32_t(value.size() + 1));
        padded(value);
    }
    void boolean(std::string_view key, bool value) {
        entry(key, wire::boolean);
        word(value);
    }
    void integer(std::string_view key, int64_t value) {
        entry(key, wire::signedInt);
        wide(uint64_t(value));
    }
    void unsignedInteger(std::string_view key, uint64_t value) {
        entry(key, wire::unsignedInt);
        wide(value);
    }
    void real(std::string_view key, double value) {
        entry(key, wire::real);
        wide(std::bit_cast<uint64_t>(value));
    }
    void container(std::string_view key, wire::Type type, auto fill) {
        entry(key, type);
        auto offset = bytes.size();
        word(0);
        word(0);
        Writer child{bytes};
        fill(child);
        patch(offset, uint32_t(bytes.size() - offset - 4));
        patch(offset + 4, child.count);
    }
    void array(std::string_view key, auto fill) { container(key, wire::array, fill); }
    void object(std::string_view key, std::string_view cls, auto fill) {
        container(key, wire::dictionary, [&](Writer& obj) {
            obj.text("bsx_class", cls);
            fill(obj);
        });
    }
    void reals(std::string_view key, std::initializer_list<double> values) {
        array(key, [&](Writer& a) {
            for (double value : values) a.real({}, value);
        });
    }
};

// FBSSceneSettingsCore uses hashes of BSKeys. UIApplicationSceneSettings
// uses numeric IDs in a separate BSSettingsDiff.
enum Setting : uint64_t {
    foreground = 0x2a71e1c084937645ULL, frame = 0x000010044a783a10ULL,
    displayConfiguration = 0xed9405554827cd62ULL, level = 0x000010cbb7ccaebdULL,
    interfaceOrientation = 0x6e51b4d92a906951ULL,
    underLock = 1, deactivationReasons = 3, deviceOrientationEvents = 6,
    statusBarDisabled = 9, userInterfaceStyle = 10, deviceOrientation = 13,
    safeAreaPortrait = 15, statusBarHeight = 24, defaultStatusBarHeightPortrait = 25,
    interfaceOrientationMode = 35, enhancedWindowing = 40
};

inline void flag(Writer& flags, Setting id, bool value) {
    flags.array({}, [&](Writer& pair) {
        pair.unsignedInteger({}, id);
        pair.boolean({}, value);
    });
}

inline void secure(Writer& objects, Setting id, std::string_view cls, auto encode) {
    objects.array({}, [&](Writer& tuple) {
        tuple.unsignedInteger({}, id);
        tuple.container({}, wire::dictionary, [&](Writer& value) {
            value.text("__BSXPCSecureClass", cls);
            encode(value, "__BSXPCSecureValue");
        });
        tuple.integer({}, 1); // BSXPCCoder secure object
    });
}

inline void number(Writer& objects, Setting id, int64_t n) {
    secure(objects, id, "NSNumber", [&](Writer& v, auto key) { v.integer(key, n); });
}
inline void decimal(Writer& objects, Setting id, double n) {
    secure(objects, id, "NSNumber", [&](Writer& v, auto key) { v.real(key, n); });
}
inline void value4(Writer& objects, Setting id, std::string_view type, std::array<double, 4> values) {
    secure(objects, id, "NSValue", [&](Writer& v, auto key) {
        // The inner dictionary also needs bsx_class for the NSValue decoder.
        v.object(key, "NSValue", [&](Writer& obj) {
            obj.entry("data", wire::data);
            obj.word(uint32_t(values.size() * sizeof(double)));
            for (double item : values) obj.wide(std::bit_cast<uint64_t>(item));
            obj.text("type", type);
        });
    });
}

struct Geometry {
    double width, height, scale;
};

inline void display(Writer& objects, Geometry g) {
    double pixelsWide = g.width * g.scale, pixelsHigh = g.height * g.scale;
    uint64_t preferred = g.scale < 1 ? 1 : uint64_t(g.scale);
    auto mode = [&](Writer& m) {
        m.unsignedInteger("width", uint64_t(pixelsWide));
        m.unsignedInteger("height", uint64_t(pixelsHigh));
        m.unsignedInteger("preferredScale", preferred);
        m.real("scaleOverride", g.scale == double(preferred) ? 0 : g.scale);
        m.real("refreshRate", 60);
        m.integer("gamut", 0);
        m.integer("hdr", 0);
        m.integer("rotation", 0);
        m.boolean("virtual", false);
    };
    secure(objects, displayConfiguration, "FBSDisplayConfiguration", [&](Writer& v, auto key) {
        v.object(key, "FBSDisplayConfiguration", [&](Writer& d) {
            d.object("identity", "FBSDisplayIdentity", [](Writer& i) {
                i.integer("type", 0);
                i.integer("connectionType", 0);
                i.boolean("mainLike", true);
                i.unsignedInteger("displayID", mainDisplayID);
                i.unsignedInteger("connectionSeed", 1);
                i.integer("pid", 0);
                i.boolean("external", false);
                i.text("uniqueID", "MainDisplay");
                i.boolean("secure", true);
            });
            d.object("currentMode", "FBSDisplayMode", mode);
            d.object("preferredMode", "FBSDisplayMode", mode);
            d.reals("bounds", {0, 0, g.width, g.height});
            d.reals("nativeBounds", {0, 0, pixelsWide, pixelsHigh});
            d.reals("pixelSize", {pixelsWide, pixelsHigh});
            d.reals("safeOverscanRatio", {1, 1});
            d.real("latency", 0);
            d.text("hardwareIdentifier", "MainDisplay");
            d.text("name", mainDisplayName);
            d.text("deviceName", mainDisplayName);
            d.unsignedInteger("seed", 1);
            d.boolean("notComparable", false);
            d.integer("tags", 0);
            d.boolean("cloningSupported", false);
            d.boolean("overscanned", false);
            d.integer("overscanCompensation", 0);
        });
    });
}

inline void mainSettings(Writer& changes, Geometry g) {
    changes.array("BSKeys", [](Writer& keys) {
        for (auto name : {"foreground", "frame", "displayConfiguration", "level", "interfaceOrientation"})
            keys.text({}, name);
    });
    changes.array("flags", [](Writer& flags) { flag(flags, foreground, true); });
    changes.array("objects", [&](Writer& objects) {
        value4(objects, frame, "{CGRect={CGPoint=dd}{CGSize=dd}}", {0, 0, g.width, g.height});
        display(objects, g);
        decimal(objects, level, 1);
        number(objects, interfaceOrientation, 1);
    });
}

inline void uiSettings(Writer& changes) {
    changes.array("flags", [](Writer& flags) {
        flag(flags, underLock, false);
        flag(flags, deviceOrientationEvents, true);
        flag(flags, statusBarDisabled, true);
        flag(flags, enhancedWindowing, false);
    });
    changes.array("objects", [](Writer& objects) {
        number(objects, deactivationReasons, 0);
        number(objects, userInterfaceStyle, 1);
        number(objects, deviceOrientation, 1);
        number(objects, interfaceOrientationMode, 1);
        // The host supplies the drawable client area. There is no iOS
        // status bar or device cutout inside that rectangle.
        value4(objects, safeAreaPortrait, "{UIEdgeInsets=dddd}", {});
        decimal(objects, statusBarHeight, 0);
        decimal(objects, defaultStatusBarHeightPortrait, 0);
    });
}

inline void settings(Writer& diff, Geometry g) {
    diff.text("settingsClass", "UIApplicationSceneSettings");
    diff.object("mainDiff", "BSKeyedSettingsDiff", [&](Writer& main) {
        main.object("_changes", "BSKeyedSettings", [&](Writer& w) { mainSettings(w, g); });
    });
    diff.object("otherDiff", "BSSettingsDiff", [](Writer& other) {
        other.object("_changes", "BSSettings", uiSettings);
    });
}
} // namespace detail

// The Windows window forwards committed text. No HID keyboard devices
// are attached to the guest, so the synchronous device snapshot is empty.
inline std::vector<uint8_t> keyboardDevices(uint64_t cid) {
    std::vector<uint8_t> body;
    detail::Writer writer{body};
    writer.word(detail::wire::magic);
    writer.word(detail::wire::version);
    writer.container({}, detail::wire::dictionary, [&](detail::Writer& root) {
        root.unsignedInteger("bsxpc_CID", cid);
        root.boolean("bsxpc_CIDr", true);
        root.array("BSXPCReturnValue", [](detail::Writer&) {});
    });
    return body;
}

inline std::vector<uint8_t> invalidate(uint64_t cid) {
    std::vector<uint8_t> body;
    detail::Writer writer{body};
    writer.word(detail::wire::magic);
    writer.word(detail::wire::version);
    writer.container({}, detail::wire::dictionary, [&](detail::Writer& root) {
        root.text("bsxpc", "invalidate");
        root.unsignedInteger("bsxpc_CID", cid);
        root.boolean("bsxpc_CIDr", true);
    });
    return body;
}

// CPX@ v5, one-way on the original workspace child and callback port.
template<class Fill>
inline std::vector<uint8_t> callout(uint64_t cid, std::string_view bundleID,
                                    std::string_view selector, Fill fill) {
    constexpr std::string_view prefix = "sceneID:", suffix = "-default";
    constexpr size_t sceneIDCapacity = 192; // fakeboard.c g_fb_scene_id, including NUL
    if (bundleID.empty() || bundleID.size() >= sceneIDCapacity - prefix.size() - suffix.size() ||
        bundleID.find('\0') != std::string_view::npos) return {};
    std::string sceneID(prefix);
    sceneID.append(bundleID).append(suffix);
    std::vector<uint8_t> body;
    body.reserve(7168); // FB_CALLOUT_MAX_BODY
    detail::Writer writer{body};
    writer.word(detail::wire::magic);
    writer.word(detail::wire::version);
    writer.container({}, detail::wire::dictionary, [&](detail::Writer& root) {
        // No "bsxpc" kind on a method call. Positional arguments are root keys.
        root.text("bsxpc_SEL", selector);
        root.unsignedInteger("bsxpc_CID", cid);
        root.boolean("bsxpc_CIDr", true);
        root.object("1", "FBSSceneIdentity", [&](detail::Writer& identity) {
            identity.text("i", sceneID);
            identity.text("w", "default");
            identity.text("iw", sceneID);
        });
        fill(root);
        root.object("3", "UIApplicationSceneTransitionContext", [](detail::Writer&) {});
    });
    return body;
}

inline std::vector<uint8_t> create(uint64_t cid, std::string_view bundleID,
                                   double width, double height, double scale) {
    // FBSDisplayMode encodes pixel dimensions and the preferred scale as u64.
    if (!(scale > 0 && scale < 0x1p64 && width * scale >= 1 && width * scale < 0x1p64 &&
          height * scale >= 1 && height * scale < 0x1p64)) return {};
    return callout(cid, bundleID, "createSceneWithIdentity:parameters:transitionContext:completion:",
                   [&](detail::Writer& root) {
        root.object("2", "FBSSceneParameters", [&](detail::Writer& params) {
            params.text("specification", "UIApplicationSceneSpecification");
            params.object("settings", "FBSSceneSettingsDiff", [&](detail::Writer& diff) {
                detail::settings(diff, {width, height, scale});
            });
        });
    });
}

// ioswine fakeboard.c fb_build_scene_settings_diff, incremental variant.
// Removing the key is significant. A stored false is a different change.
inline std::vector<uint8_t> visibility(uint64_t cid, std::string_view bundleID, bool visible) {
    using detail::Writer;
    return callout(cid, bundleID, "sceneID:updateWithSettingsDiff:transitionContext:completion:",
                   [&](Writer& root) {
        root.object("2", "FBSSceneSettingsDiff", [&](Writer& diff) {
            diff.text("settingsClass", "UIApplicationSceneSettings");
            diff.object("mainDiff", "BSKeyedSettingsDiff", [&](Writer& main) {
                if (!visible) {
                    main.array("_flagRemovals", [](Writer& a) { a.text({}, "foreground"); });
                    return;
                }
                main.object("_changes", "BSMutableKeyedSettings", [](Writer& changes) {
                    changes.array("BSKeys", [](Writer& a) { a.text({}, "foreground"); });
                    changes.array("flags", [](Writer& a) { detail::flag(a, detail::foreground, true); });
                });
            });
        });
    });
}
} // namespace ioswine::scene
