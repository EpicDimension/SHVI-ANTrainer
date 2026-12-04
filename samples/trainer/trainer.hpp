// ScriptHook VI trainer: the mod-menu logic (no rendering, no D3D hook).
//
//   Trainer        a registry of features in categories (player, weapons, vehicle, teleport, time,
//                  weather, world, misc). Each feature names the natives it needs.
//   Refresh()      asks the host which of those natives are bound in the running build
//                  (ABI 1.5 native_exists) and enables only the features it can serve.
//   Tick()         once per frame from a script fiber: refreshes the player/vehicle context and
//                  re-applies the toggles that have to be held (every frame or every interval).
//   BuildMenu()    fills a shvi::ui::Menu; drawing is whatever ui::Backend the plugin picks.
//
// Natives are called through the generated NativeDB wrappers (shvi/natives_full.hpp). Every name has
// a confidence (shvi/natives_meta.inc). A feature is "experimental" when its weakest native is not at
// least corroborated by the code layout, or when the meaning of an argument is a guess; experimental
// features stay off until the user allows them (Settings).
//
// Story mode / offline only: the host's online guard still applies to every call made here.
#pragma once
#include <shvi/natives_full.hpp>
#include <shvi/shvi.hpp>
#include <shvi/ui.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace trainer {

namespace A = shvi::nativedb::all;
using shvi::nativedb::Vec3;
using Ref = shvi_entity_ref;

// ------------------------------------------------------------------ data
struct HashName {
    std::uint32_t hash;
    const char* name;
    int uses;
};
#include "trainer_data.inc"

// Reads and writes of script objects the trainer does not own (the experimental task features). On MSVC
// they run under SEH; elsewhere there is no portable fault guard yet, so they are refused (return false)
// and those features report "unreadable" instead of risking a crash.
namespace guarded {
#if defined(_MSC_VER)
inline bool Copy(void* dst, std::uintptr_t src, std::size_t n) {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    } __except (1) {
        return false;
    }
}
inline bool Bump16(std::uintptr_t at) {
    __try {
        ++*reinterpret_cast<std::uint16_t*>(at);
        return true;
    } __except (1) {
        return false;
    }
}
#else
inline bool Copy(void*, std::uintptr_t, std::size_t) { return false; }
inline bool Bump16(std::uintptr_t) { return false; }
#endif
}  // namespace guarded

enum class Conf : std::uint8_t { Verified = 0, Corroborated = 1, Inferred = 2, Guide = 3, Conflict = 4, Denied = 5, Unknown = 6 };

struct NativeMeta {
    const char* name;
    int conf;
};
inline constexpr NativeMeta kNativeMeta[] = {
#include <shvi/natives_meta.inc>
};

inline Conf ConfidenceOf(const char* name) {
    std::size_t lo = 0, hi = sizeof(kNativeMeta) / sizeof(kNativeMeta[0]);
    while (lo < hi) {
        std::size_t mid = (lo + hi) / 2;
        int c = std::strcmp(kNativeMeta[mid].name, name);
        if (c == 0) return static_cast<Conf>(kNativeMeta[mid].conf);
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return Conf::Unknown;
}
inline const char* ConfName(Conf c) {
    switch (c) {
        case Conf::Verified: return "verified";
        case Conf::Corroborated: return "corroborated";
        case Conf::Inferred: return "inferred";
        case Conf::Guide: return "guide";
        case Conf::Conflict: return "conflict";
        case Conf::Denied: return "denied";
        default: return "unknown";
    }
}

// ------------------------------------------------------------------ helpers
inline bool Valid(const Ref& r) { return r.lo != 0 || r.hi != 0; }
inline bool Same(const Ref& a, const Ref& b) { return a.lo == b.lo && a.hi == b.hi; }
// Headings are radians in GTA VI: seen in game (3.8 for a forward vector at 219 degrees) and in the code of both natives.
inline constexpr float kRadToDeg = 57.29578f, kDegToRad = 0.017453292f;
inline Vec3 V(float x, float y, float z) { return Vec3{x, y, z, 0.0f}; }
inline Vec3 Add(const Vec3& a, const Vec3& b) { return V(a.x + b.x, a.y + b.y, a.z + b.z); }
inline Vec3 Mul(const Vec3& a, float s) { return V(a.x * s, a.y * s, a.z * s); }
inline float Dist2(const Vec3& a, const Vec3& b) {
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return dx * dx + dy * dy + dz * dz;
}

// joaat of a lower-cased name: how the game hashes entity sets, rooms, weapons, and text labels.
inline std::uint32_t HashName32(std::string_view s) {
    std::uint32_t h = 0;
    for (char ch : s) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        h += static_cast<std::uint8_t>(ch); h += h << 10; h ^= h >> 6;
    }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}
// MurmurHash3_x64_128 (low 64 bits, seed 0) of a lower-cased ASCII name: GTA VI 64-bit model, IPL, and type keys.
inline std::uint64_t HashName64(std::string_view s) {
    auto lower = [](std::uint8_t c) -> std::uint64_t {
        return (c >= 'A' && c <= 'Z') ? static_cast<std::uint64_t>(c - 'A' + 'a') : static_cast<std::uint64_t>(c);
    };
    auto rotl64 = [](std::uint64_t x, int r) -> std::uint64_t { return (x << r) | (x >> (64 - r)); };
    auto fmix64 = [](std::uint64_t k) -> std::uint64_t {
        k ^= k >> 33;
        k *= 0xFF51AFD7ED558CCDuLL;
        k ^= k >> 33;
        k *= 0xC4CEB9FE1A85EC53uLL;
        k ^= k >> 33;
        return k;
    };
    constexpr std::uint64_t c1 = 0x87C37B91114253D5uLL;
    constexpr std::uint64_t c2 = 0x4CF5AD432745937FuLL;
    const std::size_t len = s.size();
    const std::size_t nblocks = len / 16u;
    std::uint64_t h1 = 0;
    std::uint64_t h2 = 0;
    for (std::size_t i = 0; i < nblocks; ++i) {
        std::uint64_t k1 = 0, k2 = 0;
        for (std::size_t j = 0; j < 8u; ++j) {
            k1 |= lower(static_cast<std::uint8_t>(s[i * 16u + j])) << (j * 8u);
            k2 |= lower(static_cast<std::uint8_t>(s[i * 16u + 8u + j])) << (j * 8u);
        }
        k1 *= c1; k1 = rotl64(k1, 31); k1 *= c2; h1 ^= k1;
        h1 = rotl64(h1, 27); h1 += h2; h1 = h1 * 5u + 0x52DCE729uLL;
        k2 *= c2; k2 = rotl64(k2, 33); k2 *= c1; h2 ^= k2;
        h2 = rotl64(h2, 31); h2 += h1; h2 = h2 * 5u + 0x38495AB5uLL;
    }
    const std::size_t tailOff = nblocks * 16u;
    const std::size_t rem = len - tailOff;
    std::uint64_t k1 = 0, k2 = 0;
    for (std::size_t idx = rem; idx > 0; --idx) {
        const std::size_t j = idx - 1u;
        const std::uint64_t b = lower(static_cast<std::uint8_t>(s[tailOff + j]));
        if (j >= 8u) k2 ^= b << ((j - 8u) * 8u);
        else k1 ^= b << (j * 8u);
    }
    if (rem > 8u) { k2 *= c2; k2 = rotl64(k2, 33); k2 *= c1; h2 ^= k2; }
    if (rem > 0u) { k1 *= c1; k1 = rotl64(k1, 31); k1 *= c2; h1 ^= k1; }
    h1 ^= static_cast<std::uint64_t>(len);
    h2 ^= static_cast<std::uint64_t>(len);
    h1 += h2;
    h2 += h1;
    h1 = fmix64(h1);
    h2 = fmix64(h2);
    return h1 + h2;
}
// "name", "0xHEX", "name  0xKEY", or "name=0xKEY" -> 64-bit model hash (a user list entry)
inline std::uint64_t ParseHashEntry(const std::string& e) {
    auto trim = [](std::string_view sv) {
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n'))
            sv.remove_prefix(1);
        while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n'))
            sv.remove_suffix(1);
        return sv;
    };
    const std::string s(trim(e));
    if (s.empty()) return 0;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) return std::strtoull(s.c_str() + 2, nullptr, 16);
    for (const char* sep : {" 0x", " 0X", "\t0x", "\t0X", "=0x", "=0X"}) {
        const std::size_t k = s.rfind(sep);
        if (k != std::string::npos) return std::strtoull(s.c_str() + k + 3, nullptr, 16);
    }
    return HashName64(s);
}
inline std::uint64_t PackXY(const Vec3& v) { return shvi_f2u(v.x) | (shvi_f2u(v.y) << 32); }

// GTA VI model keys are 64 bits and neither half is the name's joaat (model info +0x68 holds that) (seen in game
// 2026-11-26: the player's model is 0x6B13B6B43F959856; IS_MODEL_A_PED is 1 for it and 0 for 0x3F959856). The
// generated wrappers type models as a 32-bit Hash and drop the high half, so model natives go through these.
using ModelKey = std::uint64_t;
inline ModelKey ModelOf(const Ref& r) {
    return shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash("GET_ENTITY_MODEL"), r.lo, r.hi);
}
inline bool ModelQuery(std::string_view native, ModelKey m) {
    return (shvi::invoke<std::uint64_t>(shvi::sdk::EngineHash(native), m) & 0xFF) != 0;
}

// Async natives build a script Task before they do anything and take its type as their last argument:
// a token for Task<T> in the calling script program's type space. A plugin is not a script program.
// Both built-in types were tried in game on 2026-11-25 and neither works:
//   0x8000002F  System.Threading.Tasks.Task`1 (run 8): the native returned a task, and seconds later the
//               garbage collector crashed on it. An object of the open generic type has no runtime type.
//   0x8000002E  System.Threading.Tasks.Task (run 9): the native faulted inside task setup; the game exited.
// So these calls need a real instantiated Task<T> from a loaded program. The way to get one is to call the
// game's own script wrappers (module "native": func_018247 creates a ped, func_01BE38 an object) through
// the VM instead of the native. Until the hook can call script functions, the features are blocked.
inline constexpr std::int32_t kTaskTypeToken = static_cast<std::int32_t>(0x8000002Eu);
// Argument forms: where a native takes flags whose meaning is not known, the trainer passes the form shipped
// scripts use most (tally of literal call sites, 2026-11-25). SET_WEATHER_TYPE only worked in game in that form.
inline constexpr const char* kAsyncBlocked = "needs a script-side Task<T>: crashed the game in runs 8 and 9";
// Creation through the script wrappers (runs 10-15): with every flag zero the wrapper returns a task and
// nothing is created; with the flags a shipped script sets, the engine allocates a pooled object and
// faults in the allocator (0x1406728F0), because the per-thread table it registers objects in (script
// heap +0x17D8) is not valid on the worker thread at tick time. Entering the engine's script scope first
// is the likely fix; that path crashed on its first try and is now only fail-safe, not working.
inline constexpr const char* kSpawnBlocked = "the ped is not created (flags zero) or the engine faults (script flags): runs 10-15";
// What unblocked it (2026-11-26): the native registers its task under a weak GC handle, so the task was reclaimed
// and the request died with it; ABI 1.7 script_object_pin holds a strong one. And the model must be the full
// 64-bit key: with the 32-bit hash the creation fails its model check and completes at once with no entity.
inline constexpr const char* kSpawnChecked = "2026-11-26: ped and object creation through the script wrappers completes with the new entity once the task is pinned (ABI 1.7) and the model is the full 64-bit key";

enum class Category { Player, Weapons, Vehicle, Spawn, Teleport, Time, Weather, World, Interiors, Misc, Count };
inline const char* CategoryName(Category c) {
    static const char* n[] = {"PLAYER", "WEAPONS", "VEHICLE", "SPAWN", "TELEPORT", "TIME", "WEATHER", "WORLD", "INTERIORS", "MISC"};
    return n[static_cast<int>(c)];
}

// What a feature sees each frame.
struct Ctx {
    Ref ped{};             // player ped
    Ref veh{};             // vehicle the player uses, or zero
    bool inVehicle = false;
    std::uint32_t nowMs = 0;
    float dt = 0.0f;
    Ref Target() const { return inVehicle ? veh : ped; }  // what "teleport me" moves
};

enum class Kind { Action, Toggle, Int, Float, Choice, Text };
enum class Hold { None, Interval, Frame };  // how a switched-on toggle is kept applied

struct Feature {
    std::string id, label;
    Category cat = Category::Misc;
    Kind kind = Kind::Action;
    Hold hold = Hold::None;
    std::vector<const char*> needs;  // every native the feature calls
    bool guess = false;              // an argument's meaning is assumed (GTA V analogy), not checked
    const char* blocked = nullptr;   // set when the feature is known not to work: never run, the label says why
    bool scriptCall = false;         // goes through a script function (ABI 1.6 script_function_call)
    const char* checked = nullptr;   // confirmed by read-back in the running game (which run, what it showed):
                                     // lifts "experimental" whatever the names' confidence
    // state
    bool on = false;
    int i = 0, imin = 0, imax = 0, istep = 1;
    float f = 0, fmin = 0, fmax = 0, fstep = 0.1f;
    std::vector<std::string> options;
    std::string s, promptTitle, placeholder;
    std::size_t maxLen = 128;
    std::function<shvi::ui::TextValidation(const std::string&)> validate;
    // behaviour
    std::function<void(Ctx&, Feature&)> run;   // Action: do it. Toggle: apply current `on`. Value: apply the value.
    std::function<void(Ctx&, Feature&)> tick;  // optional: every frame while on (Hold::Frame)
    // computed by Refresh()
    bool available = false, experimental = false;
    Conf weakest = Conf::Unknown;
    std::string missing;
    std::uint32_t lastApply = 0;
};

struct Settings {
    bool allowExperimental = false;  // run features whose natives are not corroborated
    int reapplyMs = 750;             // Hold::Interval period
    bool showStatus = true;
    bool pinTask = false;            // run-22 experiment, autorun step settings.pintask
    bool runBlocked = false;         // run features marked blocked anyway: for tests and for retrying them in a run, not in the menu
};

class Trainer {
public:
    using Exists = std::function<bool(const char*)>;
    using Clock = std::function<std::uint32_t()>;

    Trainer() {
        exists_ = [](const char* n) { return shvi::native_exists(std::string_view(n)); };
        canScriptCall_ = [] { return shvi::api() && SHVI_API_HAS(shvi::api(), script_function_call); };
        callScript_ = [](std::uint32_t prog, std::uint32_t off, const std::uint64_t* args, std::uint32_t argc, std::uint64_t* ret, std::uint32_t retc) {
            return shvi::script_function_call(prog, off, args, argc, ret, retc);
        };
        pinScript_ = [](std::uint64_t obj, std::uint64_t* pin) { return shvi::script_object_pin(obj, pin); };
        unpinScript_ = [](std::uint64_t pin) { return shvi::script_object_unpin(pin); };
        clock_ = [] {
            using namespace std::chrono;
            return static_cast<std::uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
        };
        Register();
    }
    // Test seams: replace how natives are probed and how time is read.
    void SetExists(Exists e) { exists_ = std::move(e); }
    void SetClock(Clock c) {
        clock_ = std::move(c);
        customClock_ = true;
    }
    using ScriptCall = std::function<int(std::uint32_t, std::uint32_t, const std::uint64_t*, std::uint32_t, std::uint64_t*, std::uint32_t)>;
    void SetScriptCall(std::function<bool()> can, ScriptCall call) { canScriptCall_ = std::move(can); callScript_ = std::move(call); }
    using PinFn = std::function<int(std::uint64_t, std::uint64_t*)>;
    using UnpinFn = std::function<int(std::uint64_t)>;
    void SetPin(PinFn pin, UnpinFn unpin) { pinScript_ = std::move(pin); unpinScript_ = std::move(unpin); }
    using ClipboardGet = std::function<std::string()>;
    using ClipboardSet = std::function<bool(const std::string&)>;
    void SetClipboard(ClipboardGet get, ClipboardSet set) {
        clipboardGet_ = std::move(get);
        clipboardSet_ = std::move(set);
    }
    std::string GetClipboardText() const { return clipboardGet_ ? clipboardGet_() : std::string{}; }
    bool SetClipboardText(const std::string& text) const { return clipboardSet_ ? clipboardSet_(text) : false; }

    Settings settings;
    std::vector<Feature>& Features() { return features_; }
    Feature* Find(const std::string& id) {
        for (auto& f : features_)
            if (f.id == id) return &f;
        return nullptr;
    }
    std::uint64_t MenuVersion() const { return menuVersion_; }
    const Ctx& Context() const { return ctx_; }
    const std::string& Status() const { return status_; }

    // Which features can run in this build. Call once the host has bound its native table, and again
    // whenever that may have changed (cheap: one lookup per needed native).
    void Refresh() {
        haveCore_ = exists_("PLAYER_PED_ID");
        for (auto& f : features_) {
            f.missing.clear();
            f.weakest = Conf::Verified;
            for (const char* n : f.needs) {
                if (!exists_(n)) {
                    if (!f.missing.empty()) f.missing += ", ";
                    f.missing += n;
                }
                Conf c = ConfidenceOf(n);
                if (static_cast<int>(c) > static_cast<int>(f.weakest)) f.weakest = c;
            }
            if (f.scriptCall && !canScriptCall_()) {
                if (!f.missing.empty()) f.missing += ", ";
                f.missing += "script_function_call (host ABI 1.6)";
            }
            f.available = f.missing.empty() && haveCore_ && f.weakest != Conf::Denied && (!f.blocked || settings.runBlocked);
            f.experimental = !f.checked && (f.guess || f.scriptCall || static_cast<int>(f.weakest) > static_cast<int>(Conf::Inferred));
        }
    }
    bool Usable(const Feature& f) const { return f.available && (!f.experimental || settings.allowExperimental); }

    // The label a menu shows: availability and confidence are visible, never silent.
    std::string Label(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return "[blocked] " + f.label;
        if (!f.available) return "[n/a] " + f.label;
        if (f.experimental) return (settings.allowExperimental ? "[exp] " : "[locked] ") + f.label;
        return f.label;
    }

    // Per frame, from a script fiber.
    void Tick() {
        std::uint32_t now = clock_();
        ctx_.dt = lastTick_ ? (now - lastTick_) / 1000.0f : 0.0f;
        ctx_.nowMs = now;
        lastTick_ = now;
        if (!haveCore_) return;
        ctx_.ped = A::PLAYER_PED_ID();
        ctx_.veh = Ref{};
        ctx_.inVehicle = false;
        if (Valid(ctx_.ped) && exists_("GET_VEHICLE_PED_IS_USING")) {
            ctx_.veh = A::GET_VEHICLE_PED_IS_USING(ctx_.ped, false);
            ctx_.inVehicle = Valid(ctx_.veh);
        }
        if (!Valid(ctx_.ped)) return;
        for (auto& f : features_) {
            if (f.kind != Kind::Toggle || !f.on || !Usable(f)) continue;
            if (f.hold == Hold::Frame) {
                if (f.tick) f.tick(ctx_, f);
                else if (f.run) f.run(ctx_, f);
            } else if (f.hold == Hold::Interval && now - f.lastApply >= static_cast<std::uint32_t>(settings.reapplyMs)) {
                f.lastApply = now;
                if (f.run) f.run(ctx_, f);
            }
        }
        if (settings.showStatus) UpdateStatus();
        CheckSpawnWatch();
        StepRetry();
        StepCollectionScan();
        StepFallGuard();
    }

    // Runs an action, or applies a toggle/value that the menu just changed.
    bool Activate(Feature& f) {
        if (!Usable(f)) {
            Log(f.blocked ? "blocked: " + f.label + " (" + f.blocked + ")"
                : f.available ? "locked (experimental natives are off): " + f.label
                              : "not available: " + f.label + " needs " + f.missing);
            if (f.kind == Kind::Toggle) f.on = false;
            return false;
        }
        if (!Valid(ctx_.ped)) return false;
        f.lastApply = ctx_.nowMs;
        if (f.run) f.run(ctx_, f);
        return true;
    }
    bool Activate(const std::string& id) {
        Feature* f = Find(id);
        return f && Activate(*f);
    }
    bool Set(const std::string& id, bool on) {
        Feature* f = Find(id);
        if (!f || f->kind != Kind::Toggle) return false;
        f->on = on;
        return Activate(*f);
    }

    // Menu order: each category's features under section headings (kSections), in that order; features the
    // table does not name follow at the end under "More". The pair's section is set on a group's first feature.
    std::vector<std::pair<const char*, Feature*>> Ordered(Category cat) {
        struct Group { Category cat; const char* title; std::vector<const char*> ids; };
        using C = Category;
        static const std::vector<Group> kSections = {
            {C::Player, "Health", {"player.god", "player.heal", "player.autoheal", "player.maxhealth", "player.regen", "player.vitals",
                                   "player.keepvitals", "player.vitalindex", "player.vitalvalue", "player.nodamage", "player.proofs",
                                   "player.onlyplayerdamage", "player.noragdoll", "player.suicide"}},
            {C::Player, "Wanted level", {"player.clearwanted", "player.neverwanted", "player.setwanted", "player.maxwanted",
                                         "player.wantedoff", "player.ignored", "player.policeignore"}},
            {C::Player, "Abilities", {"player.stamina", "player.breath", "player.ability", "player.abilitycharge", "player.abilityfull",
                                      "player.abilityreset", "player.abilityoff", "player.accuracy"}},
            {C::Player, "Movement", {"player.moverate", "player.fastrun", "player.autowalk", "player.jump", "player.launch", "player.freeze",
                                     "player.nogravity", "player.entitygravity", "player.nocollision"}},
            {C::Player, "Appearance", {"player.invisible", "player.alpha", "player.model", "player.sweat", "player.clean", "player.extinguish"}},
            {C::Player, "Story", {"player.bringsecond", "player.stoptasks"}},
            {C::Weapons, "Ammo", {"weapon.infclip", "weapon.refill", "weapon.autorefill", "weapon.fillclip", "weapon.ammotype",
                                  "weapon.setammo", "weapon.removeammo"}},
            {C::Weapons, "Weapons", {"weapon.collection", "weapon.bestcollection", "weapon.equip", "weapon.givecount", "weapon.give",
                                     "weapon.giveall", "weapon.drop", "weapon.hide", "weapon.keepdrop"}},
            {C::Vehicle, "Condition", {"veh.repair", "veh.autorepair", "veh.god", "veh.clean", "veh.fixtyres", "veh.bursttyres",
                                       "veh.extinguish", "veh.explode", "veh.delete"}},
            {C::Vehicle, "Driving", {"veh.engine", "veh.boostspeed", "veh.boost", "veh.stop", "veh.power", "veh.maxspeed", "veh.steerbias",
                                     "veh.handbrake", "veh.burnout", "veh.flip", "veh.launch", "veh.nogravity", "veh.seatbelt"}},
            {C::Vehicle, "Lights and doors", {"veh.lights", "veh.fullbeam", "veh.hazards", "veh.interiorlight", "veh.alarm", "veh.locks",
                                              "veh.opendoors", "veh.closedoors", "veh.breakdoors"}},
            {C::Spawn, "Story characters", {"spawn.character", "spawn.charspawn", "spawn.charlist", "spawn.charinfo", "spawn.charbring",
                                            "spawn.chardespawn"}},
            {C::Spawn, "Models", {"spawn.model", "spawn.distance", "spawn.vehicle", "spawn.vehiclecopy", "spawn.collectvehicles", "spawn.ped", "spawn.pedcopy",
                                  "spawn.clone", "spawn.object", "spawn.objectcopy"}},
            {C::Spawn, "Custom model", {"spawn.custom_model", "spawn.ped_custom", "spawn.object_custom", "spawn.vehicle_custom"}},
            {C::Spawn, "Clean up", {"spawn.deletepeds", "spawn.deletevehicles"}},
            {C::Teleport, "Freecam", {"tp.freecam", "tp.look_speed", "tp.fov", "tp.fov_reset", "tp.focus",
                                      "tp.freeze_clock", "tp.pause_world", "tp.light", "tp.light_range",
                                      "tp.light_intensity", "tp.loadsphere", "tp.loadspherestop"}},
            {C::Teleport, "Quick", {"teleport.tosecond", "tp.waypoint", "tp.clearwaypoint", "tp.step", "tp.forward",
                                    "tp.up", "tp.down", "tp.noclip", "tp.heading"}},
            {C::Teleport, "Saved positions", {"tp.slot", "tp.save", "tp.load", "tp.reload"}},
            {C::Teleport, "Bookmarks", {"tp.bookmark", "tp.bookmark_go", "tp.bookmark_add", "tp.bookmark_reload"}},
            {C::Teleport, "Coordinates", {"tp.coords_text", "tp.paste_go", "tp.copy_coords", "tp.x", "tp.y", "tp.z",
                                          "tp.fill", "tp.go", "tp.streamed", "tp.streamedstop", "tp.logcoords"}},
            {C::World, "Population", {"world.traffic", "world.holdtraffic", "world.peds", "world.holdpeds", "world.holdambient",
                                      "world.flee", "world.nocops", "world.notrains", "world.noboats"}},
            {C::World, "Nearby", {"world.radius", "world.cleararea", "world.killpeds", "world.freezepeds", "world.deletepeds",
                                  "world.deletevehicles", "world.explodevehicles", "world.repairvehicles", "world.launchvehicles",
                                  "world.stopfires"}},
            {C::World, "Physics", {"world.explosiontype", "world.explosion", "world.gravity", "world.pause"}},
            {C::World, "Water", {"world.calmwater", "world.waterstrength"}},
            {C::Interiors, "Current interior", {"int.info", "int.pin", "int.unpin", "int.type_key", "int.find_type"}},
            {C::Interiors, "Entity sets", {"int.es_name", "int.es_activate", "int.es_deactivate", "int.es_check"}},
            {C::Interiors, "Rooms", {"int.room_name", "int.room_force", "int.room_clear", "int.retain"}},
            {C::Interiors, "IPL / World states", {"int.ipl_list", "int.ipl_name", "int.ipl_check",
                                                 "int.ipl_request", "int.ipl_remove", "int.ipl_reload"}},
            {C::Misc, "Screen and sound", {"misc.camshake", "misc.stopshake", "misc.clearfx", "misc.tcstrength", "misc.radionext"}},
            {C::Misc, "Logging", {"misc.logpos", "misc.logmodel", "misc.character", "misc.inspectaim", "misc.probe", "misc.counts"}},
        };
        std::vector<std::pair<const char*, Feature*>> out;
        std::vector<const Feature*> placed;
        bool anyGroup = false;
        for (const Group& g : kSections) {
            if (g.cat != cat) continue;
            const char* head = g.title;
            for (const char* id : g.ids) {
                Feature* f = Find(id);
                if (!f || f->cat != cat) continue;
                out.emplace_back(head, f);
                placed.push_back(f);
                head = nullptr;
                anyGroup = true;
            }
        }
        const char* head = anyGroup ? "More" : nullptr;
        for (auto& f : features_) {
            if (f.cat != cat || std::find(placed.begin(), placed.end(), &f) != placed.end()) continue;
            out.emplace_back(head, &f);
            head = nullptr;
        }
        return out;
    }

    // The badge a menu row shows for a feature that is not plain usable, and its colour.
    static constexpr shvi::ui::Color kTagExp{217, 119, 6, 235}, kTagLocked{120, 85, 20, 235}, kTagBlocked{200, 40, 50, 235},
        kTagNa{70, 70, 80, 235}, kTagCount{255, 255, 255, 34};
    std::string Tag(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return "BLOCKED";
        if (!f.available) return "N/A";
        if (f.experimental) return settings.allowExperimental ? "EXP" : "LOCKED";
        return {};
    }
    shvi::ui::Color TagColor(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return kTagBlocked;
        if (!f.available) return kTagNa;
        return settings.allowExperimental ? kTagExp : kTagLocked;
    }
    // The footer line for a feature: why it is unavailable, or what to expect.
    std::string Hint(const Feature& f) const {
        if (f.blocked && !settings.runBlocked) return std::string("Blocked: ") + f.blocked;
        if (!f.available) return f.missing.empty() ? "Not available in this build" : "Needs " + f.missing;
        if (f.experimental && !settings.allowExperimental) return "Experimental: allow it in Settings";
        if (f.experimental) return std::string("Experimental: ") + (f.guess ? "an argument is assumed" : "native names are unconfirmed");
        return {};
    }

    // One page per category plus settings. Call after Refresh(); call again to rebuild labels.
    void BuildMenu(shvi::ui::Menu& menu) {
        using shvi::ui::Page;
        static const char* const kTitles[] = {"Player", "Weapons", "Vehicle", "Spawn", "Teleport", "Time", "Weather", "World", "Interiors", "Misc"};
        static const char* const kHints[] = {"Health, wanted level, abilities, movement",
                                             "Ammo, weapon collections, equip",
                                             "The vehicle you are in: repair, handling, lights, doors",
                                             "Story characters, models, nearby entities",
                                             "Waypoint, slots, coordinates, no-clip",
                                             "Clock, presets, game speed",
                                             "Weather type, rain and wind",
                                             "Traffic, pedestrians, nearby actions, gravity",
                                             "Pin interiors, entity sets, rooms, and IPL world states",
                                             "Camera, screen effects, radio, logging"};
        Page* pages[static_cast<int>(Category::Count)] = {};
        for (int c = 0; c < static_cast<int>(Category::Count); ++c) pages[c] = &menu.AddPage(CategoryName(static_cast<Category>(c)));
        Page& set = menu.AddPage("SETTINGS");
        for (int c = 0; c < static_cast<int>(Category::Count); ++c) {
            int total = 0, usable = 0;
            for (auto& f : features_)
                if (static_cast<int>(f.cat) == c) { ++total; usable += Usable(f) ? 1 : 0; }
            char count[32];
            std::snprintf(count, sizeof(count), "%d/%d", usable, total);
            menu.Root().Submenu(kTitles[c], *pages[c]).Tag(count, kTagCount).Hint(kHints[c]);
        }
        menu.Root().Submenu("Settings", set).Hint("Experimental features, re-apply interval, status line");
        for (int c = 0; c < static_cast<int>(Category::Count); ++c)
        for (const auto& entry : Ordered(static_cast<Category>(c))) {
            Page& p = *pages[c];
            if (entry.first) p.Section(entry.first);
            Feature* fp = entry.second;
            Feature& f = *fp;
            std::function<void()> onApply;
            if (f.run) onApply = [this, fp] { Activate(*fp); };
            switch (f.kind) {
                case Kind::Action: p.Button(f.label, [this, fp] { Activate(*fp); }); break;
                case Kind::Toggle: p.Toggle(f.label, &f.on, [this, fp] { Activate(*fp); }); break;
                case Kind::Int: p.Int(f.label, &f.i, f.imin, f.imax, f.istep, std::move(onApply)); break;
                case Kind::Float: p.Float(f.label, &f.f, f.fmin, f.fmax, f.fstep, 2, std::move(onApply)); break;
                case Kind::Choice: p.Choice(f.label, &f.i, f.options, std::move(onApply)); break;
                case Kind::Text: {
                    shvi::ui::TextPrompt pr{f.promptTitle.empty() ? f.label : f.promptTitle, f.placeholder, f.maxLen, f.validate, {}};
                    p.TextInput(f.label, &f.s, std::move(pr), [this, fp] { Activate(*fp); });
                    break;
                }
            }
            std::string tag = Tag(f);
            if (!tag.empty()) p.Tag(tag, TagColor(f));
            p.Hint(Hint(f)).Dim(!Usable(f));
        }
        set.Toggle("Allow experimental features", &settings.allowExperimental)
            .Hint("Runs features whose natives or arguments are not confirmed yet")
            .Int("Re-apply interval (ms)", &settings.reapplyMs, 100, 5000, 50)
            .Hint("How often held toggles are applied again")
            .Toggle("Status line", &settings.showStatus)
            .Hint("Position, heading and speed at the top left")
            .Button("Log feature availability", [this] { LogAvailability(); })
            .Hint("Writes every feature's state to shvi.log");
    }

    void LogAvailability() {
        int n = 0, ok = 0, exp = 0;
        for (auto& f : features_) {
            ++n;
            ok += f.available ? 1 : 0;
            exp += (f.available && f.experimental) ? 1 : 0;
            char line[512];
            std::snprintf(line, sizeof(line), "trainer: %-28s %s%s%s%s", f.id.c_str(), f.available ? "ok" : "n/a",
                          f.experimental ? " experimental" : "", f.available ? " weakest=" : " missing=",
                          f.available ? ConfName(f.weakest) : f.missing.c_str());
            Log(line);
        }
        char sum[128];
        std::snprintf(sum, sizeof(sum), "trainer: %d features, %d available, %d of them experimental", n, ok, exp);
        Log(sum);
    }

    static void Log(const std::string& s) {
        if (shvi::api() && shvi::api()->log) shvi::api()->log(s.c_str());
    }

private:
    // ---------------------------------------------------------------- registration
    Feature& Make(Category cat, Kind kind, const char* id, const char* label, std::vector<const char*> needs) {
        Feature f;
        f.cat = cat;
        f.kind = kind;
        f.id = id;
        f.label = label;
        f.needs = std::move(needs);
        features_.push_back(std::move(f));
        return features_.back();
    }
    Feature& Action(Category c, const char* id, const char* label, std::vector<const char*> needs,
                    std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Action, id, label, std::move(needs));
        f.run = std::move(run);
        return f;
    }
    Feature& Toggle(Category c, const char* id, const char* label, std::vector<const char*> needs, Hold hold,
                    std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Toggle, id, label, std::move(needs));
        f.hold = hold;
        f.run = std::move(run);
        return f;
    }
    Feature& Int(Category c, const char* id, const char* label, std::vector<const char*> needs, int v, int mn, int mx,
                 int step, std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Int, id, label, std::move(needs));
        f.i = v; f.imin = mn; f.imax = mx; f.istep = step;
        f.run = std::move(run);
        return f;
    }
    Feature& Float(Category c, const char* id, const char* label, std::vector<const char*> needs, float v, float mn,
                   float mx, float step, std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Float, id, label, std::move(needs));
        f.f = v; f.fmin = mn; f.fmax = mx; f.fstep = step;
        f.run = std::move(run);
        return f;
    }
    template <std::size_t N>
    Feature& Choice(Category c, const char* id, const char* label, std::vector<const char*> needs, const HashName (&tbl)[N],
                    std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Choice, id, label, std::move(needs));
        for (const auto& h : tbl)
            if (h.hash) f.options.emplace_back(h.name);
        if (f.options.empty()) f.options.emplace_back("(none)");
        f.run = std::move(run);
        return f;
    }
    Feature& ChoiceList(Category c, const char* id, const char* label, std::vector<const char*> needs,
                        std::vector<std::string> options, std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Choice, id, label, std::move(needs));
        f.options = std::move(options);
        f.run = std::move(run);
        return f;
    }
    Feature& Text(Category c, const char* id, const char* label, std::vector<const char*> needs,
                  std::string initial, std::string promptTitle, std::string placeholder,
                  std::function<shvi::ui::TextValidation(const std::string&)> validate,
                  std::function<void(Ctx&, Feature&)> run) {
        Feature& f = Make(c, Kind::Text, id, label, std::move(needs));
        f.s = std::move(initial);
        f.promptTitle = std::move(promptTitle);
        f.placeholder = std::move(placeholder);
        f.validate = std::move(validate);
        f.run = std::move(run);
        return f;
    }
    template <std::size_t N>
    static std::uint32_t HashAt(const HashName (&tbl)[N], int index) {
        int k = 0;
        for (const auto& h : tbl)
            if (h.hash && k++ == index) return h.hash;
        return 0;
    }

    // Entities of one kind around the player, nearest first.
    static std::vector<Ref> Nearby(const Ctx& c, std::uint32_t kind, float radius, bool skipOwn) {
        std::vector<Ref> buf(512);
        int n = shvi::world_get_all(kind, buf.data(), static_cast<int>(buf.size()));
        if (n < 0) n = 0;
        buf.resize(static_cast<std::size_t>(std::min<int>(n, static_cast<int>(buf.size()))));
        Vec3 me = A::GET_ENTITY_COORDS(c.ped, true);
        std::vector<std::pair<float, Ref>> out;
        for (const Ref& r : buf) {
            if (!Valid(r) || (skipOwn && (Same(r, c.ped) || Same(r, c.veh)))) continue;
            float d = Dist2(A::GET_ENTITY_COORDS(r, false), me);
            if (d <= radius * radius) out.emplace_back(d, r);
        }
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<Ref> refs;
        for (auto& p : out) refs.push_back(p.second);
        return refs;
    }

    static constexpr float kWorldMinXY = -20000.0f, kWorldMaxXY = 20000.0f;
    static constexpr float kWorldMinZ = -500.0f, kWorldMaxZ = 5000.0f;
    static Vec3 ClampWorld(Vec3 p) {
        p.x = std::clamp(p.x, kWorldMinXY, kWorldMaxXY);
        p.y = std::clamp(p.y, kWorldMinXY, kWorldMaxXY);
        p.z = std::clamp(p.z, kWorldMinZ, kWorldMaxZ);
        return p;
    }
    Vec3 ActiveViewPos(const Ctx& c) const {
        if (freecamWasOn_) return freecamPos_;
        return exists_("GET_ENTITY_COORDS") ? A::GET_ENTITY_COORDS(c.Target(), true) : V(0.0f, 0.0f, 0.0f);
    }

    void MoveTo(const Ctx& c, const Vec3& p) {
        if (freecamWasOn_) {
            const Vec3 dest = ClampWorld(p);
            freecamPos_ = dest;
            freecamPedPos_ = dest;
            freecamGlide_.active = false;
            freecamLand_.pending = false;
            freecamLastPedSyncMs_ = c.nowMs;
            if (exists_("SET_ENTITY_COORDS_NO_OFFSET"))
                A::SET_ENTITY_COORDS_NO_OFFSET(c.Target(), dest, false, false, false, std::numeric_limits<float>::max());
            else
                A::SET_ENTITY_COORDS(c.Target(), dest, false, false, false, false, -1.0f);
            if (freecamUsesScriptCam_ && freecamHandle_ >= 0) A::SET_CAM_COORD(freecamHandle_, freecamPos_, true);
            if (exists_("REQUEST_COLLISION_AT_COORD")) A::REQUEST_COLLISION_AT_COORD(dest);
            return;
        }
        // SET_ENTITY_COORDS(entity, pos, 4 flags, float): layout verified; the script-typical call passes
        // the flags false and -1.0f.
        A::SET_ENTITY_COORDS(c.Target(), p, false, false, false, false, -1.0f);
    }

    static constexpr int kVitals = 6;  // the engine accepts index 0..5
    static void RestoreVitals(const Ref& ped) {
        for (int i = 0; i < kVitals; ++i) {
            float mx = A::VI_GET_PED_VITAL_MAX(ped, i);
            if (mx > 0.0f) A::VI_SET_PED_VITAL(ped, mx, i);
        }
    }
    // The 48-byte item block as scripts fill it: item hash +0x10, count +0x18, -1 +0x1C,
    // reason 0xE4DF46D5 +0x24, flag +0x28. Then the cancellation token (none) and the Task type.
    static void GiveItem(const Ref& ped, std::uint32_t item, int count) {
        std::uint64_t b[6] = {};
        b[2] = item;
        b[3] = static_cast<std::uint32_t>(count) | (0xFFFFFFFFull << 32);
        b[4] = 0xE4DF46D5ull << 32;
        b[5] = 1;
        std::uint64_t task = A::VI_GIVE_ITEM_TO_PED_ASYNC(ped, b[0], b[1], b[2], b[3], b[4], b[5], 0, kTaskTypeToken);
        LogTask("item give", item, task);
    }
    // What an async native handed back: a task object, or 0 when the call did nothing (unbound, faulted, refused).
    static void LogTask(const char* what, std::uint32_t key, std::uint64_t task) {
        char m[128];
        std::snprintf(m, sizeof(m), "trainer: %s 0x%08X -> task 0x%llX", what, key, static_cast<unsigned long long>(task));
        Log(m);
    }
    Vec3 Ahead(const Ctx& c) {
        return Add(A::GET_ENTITY_COORDS(c.ped, true), Mul(A::GET_ENTITY_FORWARD_VECTOR(c.ped), Find("spawn.distance")->f));
    }
    ModelKey SelectedModel() {
        Feature* m = Find("spawn.model");
        if (models_.empty() || m->i < 0 || m->i >= static_cast<int>(models_.size())) return 0;
        return models_[static_cast<std::size_t>(m->i)];
    }
    ModelKey CustomModel() {
        const Feature* m = Find("spawn.custom_model");
        if (!m) return 0;
        std::uint64_t hash = 0;
        return ParseNameOrHash64(m->s, &hash) ? hash : 0;
    }
    // The 12-cell block exactly as the game's own initializer (native.func_00D151) and its caller leave it:
    // model +0x00, -1 +0x1C, position +0x20, heading +0x30, byte +0x3A = 1, byte +0x45 = 1, -1.0f +0x54.
    void SpawnVehicle(const Ctx& c, ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        Vec3 p = Ahead(c);
        std::uint64_t b[12] = {};
        b[0] = model;
        b[3] = 0xFFFFFFFFull << 32;
        b[4] = PackXY(p);
        b[5] = shvi_f2u(p.z);
        b[6] = shvi_f2u(A::GET_ENTITY_HEADING(c.ped));
        b[7] = 1ull << 16;
        b[8] = 1ull << 40;
        b[10] = static_cast<std::uint64_t>(shvi_f2u(-1.0f)) << 32;
        const char* experiment = std::getenv("SHVI_EXPERIMENTAL_VEHICLE");
        if (!experiment || std::strcmp(experiment, "1") || !shvi::api() ||
            !SHVI_API_HAS(shvi::api(), script_object_pin) || !SHVI_API_HAS(shvi::api(), script_object_unpin) ||
            !shvi::api()->script_object_pin || !shvi::api()->script_object_unpin) {
            Log("trainer: vehicle experiment requires opt-in and task pin support");
            return;
        }
        std::uint64_t args[13] = {};
        std::copy(std::begin(b), std::end(b), args);
        retry_.active = false;
        StartSpawnWatch(SHVI_ENTITY_VEHICLE, model, p);
        std::uint64_t task = 0;
        const int rc = callScript_(0x48391B87u, 0xFFFFFF01u, args, 13, &task, 1);
        LogScriptCall("experimental vehicle creation", model, rc, task);
        watch_.task = rc == SHVI_OK ? task : 0;
        if (!watch_.task) { EndWatch(); return; }
        PinWatchedTask();
        if (!watch_.pin) {
            Log("trainer: vehicle task could not be pinned; no further attempt will be made");
            EndWatch();
        }
    }
    // Peds and objects are created through the game's own script wrappers in module "native"
    // (program 0x48391B87), which pass a valid Task<T> type themselves:
    //   func_018247(model, pos (2 cells), heading, 3 flags, 2 cells, int, flag, 2 cells) -> task   (ped)
    //   func_01BE38(model, pos (2 cells), 2 flags, 1 cell, 2 flags, int, cancellation token) -> task (object)
    // The offsets are for build 1794606036. The flags' meaning is not known; they are left false.
    static constexpr std::uint32_t kNativeModule = 0x48391B87u, kCreatePedWrapper = 0x18247u, kCreateObjectWrapper = 0x1BE38u;
    void LogScriptCall(const char* what, ModelKey model, int rc, std::uint64_t task) {
        char m[160];
        std::snprintf(m, sizeof(m), "trainer: %s 0x%llX -> status %d, task 0x%llX", what, static_cast<unsigned long long>(model), rc, static_cast<unsigned long long>(task));
        Log(m);
        if (rc == SHVI_OK && task) DumpTask(task, "at return");
    }
    static void BumpWord(std::uint64_t at) { guarded::Bump16(static_cast<std::uintptr_t>(at)); }
    static bool ReadWordsAt(std::uint64_t at, std::uint64_t* q, int n) {
        return guarded::Copy(q, static_cast<std::uintptr_t>(at), static_cast<std::size_t>(n) * 8);
    }
    void DumpTask(std::uint64_t task, const char* when) {  // the 24-byte object header sits before the reference
        std::uint64_t q[12] = {};
        char d[360];
        if (!ReadWordsAt(task - 0x20, q, 12)) { Log("trainer: task unreadable"); return; }
        std::snprintf(d, sizeof(d), "trainer: task %s -0x20 %llX %llX %llX %llX | +0x00 %llX %llX %llX %llX | +0x20 %llX %llX %llX %llX", when,
                      (unsigned long long)q[0], (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3],
                      (unsigned long long)q[4], (unsigned long long)q[5], (unsigned long long)q[6], (unsigned long long)q[7],
                      (unsigned long long)q[8], (unsigned long long)q[9], (unsigned long long)q[10], (unsigned long long)q[11]);
        Log(d);
    }
    // After a creation request: look for a new entity of that model near the requested point, for 90 s.
    struct CollectionScan {
        bool active = false;
        int index = -1, best = -1, bestCount = -1;
        std::uint32_t next = 0;
    };
    CollectionScan scan_;
    int CountListedWeapons(const Ref& ped) {
        int n = 0;
        for (const HashName& w : kWeapons) n += A::HAS_PED_GOT_WEAPON(ped, w.hash, 0, false) ? 1 : 0;
        return n;
    }
    void StepCollectionScan() {
        if (!scan_.active || ctx_.nowMs < scan_.next || !Valid(ctx_.ped)) return;
        const int total = static_cast<int>(std::size(kWeaponCollections));
        char b[160];
        if (scan_.index >= 0 && scan_.index < total) {  // result of the collection applied last time
            int n = CountListedWeapons(ctx_.ped);
            std::snprintf(b, sizeof(b), "trainer: collection %d %s (0x%08X): %d listed weapons", scan_.index, kWeaponCollections[scan_.index].name,
                          kWeaponCollections[scan_.index].hash, n);
            Log(b);
            if (n > scan_.bestCount) { scan_.bestCount = n; scan_.best = scan_.index; }
        }
        ++scan_.index;
        while (scan_.index < total && kWeaponCollections[scan_.index].hash == 0x066532DDu) ++scan_.index;  // the type constant, not a collection
        if (scan_.index < total) {
            A::_GIVE_WEAPON_COLLECTION_TO_PED(ctx_.ped, kWeaponCollections[scan_.index].hash, 0x066532DDu);
            scan_.next = ctx_.nowMs + 5000;  // the weapons arrive some seconds after the call (0.5 s read nothing, run 48)
            return;
        }
        scan_.active = false;
        if (scan_.best >= 0) {
            A::_GIVE_WEAPON_COLLECTION_TO_PED(ctx_.ped, kWeaponCollections[scan_.best].hash, 0x066532DDu);
            std::snprintf(b, sizeof(b), "trainer: largest collection is %d %s with %d listed weapons; applied", scan_.best,
                          kWeaponCollections[scan_.best].name, scan_.bestCount);
            Log(b);
        }
    }
    struct SpawnWatch {
        bool active = false;
        std::uint32_t kind = 0;
        ModelKey model = 0;
        std::uint32_t until = 0, next = 0;
        Vec3 pos{};
        int before = 0;
        std::uint64_t task = 0;  // the Task the wrapper returned; scripts read its result at +0x28 (native.func_00F428)
        std::uint64_t pin = 0;   // ABI 1.7 pin that keeps the task alive while it is watched
        std::vector<Ref> known;  // every entity of that kind that existed before the request
        int newLogged = 0;
        int dumps = 0, changes = 0;
        std::uint64_t last[12] = {};
    };
    static bool ReadTaskWords(std::uint64_t task, std::uint64_t* q) {
        return guarded::Copy(q, static_cast<std::uintptr_t>(task), 64);
    }
    // The task is a script object we do not own; it may be gone. Read it under SEH.
    static bool ReadTaskResult(std::uint64_t task, Ref* out) {
        return guarded::Copy(out, static_cast<std::uintptr_t>(task) + 0x28, sizeof(Ref));
    }
    SpawnWatch watch_;
    Ref lastSpawned_{};
    Ref lastCharacter_{};
    int CountModelNear(std::uint32_t kind, ModelKey model, const Vec3& pos, float radius) {
        if (!exists_("GET_ENTITY_MODEL") || !exists_("GET_ENTITY_COORDS")) return -1;
        std::vector<Ref> buf(512);
        int n = shvi::world_get_all(kind, buf.data(), static_cast<int>(buf.size()));
        int hits = 0;
        for (int i = 0; i < n && i < static_cast<int>(buf.size()); ++i) {
            const Ref& r = buf[static_cast<std::size_t>(i)];
            if (!Valid(r) || ModelOf(r) != model) continue;
            if (Dist2(A::GET_ENTITY_COORDS(r, false), pos) <= radius * radius) ++hits;
        }
        return hits;
    }
    void StartSpawnWatch(std::uint32_t kind, ModelKey model, const Vec3& pos) {
        if (watch_.active) EndWatch();
        watch_ = SpawnWatch{true, kind, model, ctx_.nowMs + 90000, ctx_.nowMs + 1000, pos, CountModelNear(kind, model, pos, 30.0f)};
        watch_.known.resize(1024);
        int n = shvi::world_get_all(kind, watch_.known.data(), 1024);
        watch_.known.resize(static_cast<std::size_t>(n < 0 ? 0 : (n > 1024 ? 1024 : n)));
    }
    // Any entity of the watched kind that did not exist before the request, wherever it is.
    void LogNewEntities() {
        if (!watch_.active || watch_.newLogged >= 12) return;
        std::vector<Ref> all(1024);
        int n = shvi::world_get_all(watch_.kind, all.data(), static_cast<int>(all.size()));
        for (int i = 0; i < n && i < static_cast<int>(all.size()); ++i) {
            const Ref& r = all[static_cast<std::size_t>(i)];
            if (!Valid(r)) continue;
            bool old = false;
            for (const Ref& k : watch_.known)
                if (k.lo == r.lo && k.hi == r.hi) { old = true; break; }
            if (old) continue;
            watch_.known.push_back(r);
            ModelKey mdl = ModelOf(r);
            if (mdl != watch_.model) continue;  // ambient entities come and go; only our model matters
            Vec3 at = A::GET_ENTITY_COORDS(r, true);
            char b[220];
            std::snprintf(b, sizeof(b), "trainer: NEW entity with the requested model 0x%llX: %llX:%llX at %.1f %.1f %.1f (%.1f m from the request point)", static_cast<unsigned long long>(mdl),
                          (unsigned long long)r.lo, (unsigned long long)r.hi, at.x, at.y, at.z, std::sqrt(Dist2(at, watch_.pos)));
            Log(b);
            lastSpawned_ = r;
            ++watch_.newLogged;
        }
    }
    void CheckSpawnWatch() {
        LogNewEntities();
        if (watch_.active && watch_.task && watch_.changes < 14) {  // every tick: log the task whenever it changes
            std::uint64_t q[12] = {};
            if (ReadWordsAt(watch_.task - 0x20, q, 12) && std::memcmp(q, watch_.last, sizeof(q)) != 0) {
                std::memcpy(watch_.last, q, sizeof(q));
                ++watch_.changes;
                DumpTask(watch_.task, "changed");
                Ref made{q[9], q[10]};  // +0x28
                if (Valid(made)) {
                    char d[200];
                    Vec3 at = A::GET_ENTITY_COORDS(made, false);
                    std::snprintf(d, sizeof(d), "trainer: task result %llX:%llX, model 0x%llX, at %.1f %.1f %.1f", (unsigned long long)made.lo,
                                  (unsigned long long)made.hi, static_cast<unsigned long long>(ModelOf(made)), at.x, at.y, at.z);
                    Log(d);
                    lastSpawned_ = made;
                }
            }
        }
        if (!watch_.active || ctx_.nowMs < watch_.next) return;
        watch_.next = ctx_.nowMs + 1000;
        int now = CountModelNear(watch_.kind, watch_.model, watch_.pos, 30.0f);
        char m[200];
        Ref made{};
        if (watch_.task && ReadTaskResult(watch_.task, &made) && Valid(made)) {
            ModelKey mdl = ModelOf(made);
            Vec3 at = A::GET_ENTITY_COORDS(made, false);
            std::snprintf(m, sizeof(m), "trainer: spawn confirmed by the task: reference %llX:%llX, model 0x%llX, at %.1f %.1f %.1f",
                          static_cast<unsigned long long>(made.lo), static_cast<unsigned long long>(made.hi), static_cast<unsigned long long>(mdl), at.x, at.y, at.z);
            Log(m);
            lastSpawned_ = made;
            EndWatch();
            return;
        }
        if (watch_.task && (watch_.dumps < 3 || watch_.dumps % 10 == 0)) {
            DumpTask(watch_.task, "later");
            std::vector<Ref> all(512);
            char d[96];
            std::snprintf(d, sizeof(d), "trainer: %d entities of that kind in the world", shvi::world_get_all(watch_.kind, all.data(), 512));
            Log(d);
        }
        ++watch_.dumps;
        if (now > watch_.before) {
            std::snprintf(m, sizeof(m), "trainer: spawn confirmed: %d entit%s of model 0x%llX near the spawn point (was %d)", now, now == 1 ? "y" : "ies",
                          static_cast<unsigned long long>(watch_.model), watch_.before);
            Log(m);
            EndWatch();
        } else if (ctx_.nowMs >= watch_.until) {
            std::snprintf(m, sizeof(m), "trainer: spawn not seen after 90 s: %d of model 0x%llX near the spawn point (was %d)", now, static_cast<unsigned long long>(watch_.model), watch_.before);
            Log(m);
            EndWatch();
        }
    }
    void SpawnPed(const Ctx& c, ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        Vec3 p = Ahead(c);
        StartSpawnWatch(SHVI_ENTITY_PED, model, p);
        std::uint64_t a[13] = {};
        a[0] = model;
        a[1] = PackXY(p);
        a[2] = shvi_f2u(p.z);
        a[3] = shvi_f2u(A::GET_ENTITY_HEADING(c.ped));
        a[6] = 1;   // the third flag and the one after the int are 1 where a shipped script calls the native
        a[10] = 1;  // directly (lib_C3607FD5 func_06F906); the two cells and the int between them stay 0
        std::uint64_t task = 0;
        int rc = callScript_(kNativeModule, kCreatePedWrapper, a, 13, &task, 1);
        LogScriptCall("ped creation", model, rc, task);
        watch_.task = rc == SHVI_OK ? task : 0;
        if (FailedAtOnce(watch_.task)) { ScheduleRetry(true, model); return; }
        retry_.active = false;
        PinWatchedTask();
    }
    // A creation that fails one of the engine's gates (0x14115B2F0: no script instance that may own entities on
    // this thread, model, pool) hands back a task that is already complete (status 5) with no entity. The owner
    // depends on the script thread the tick borrowed, so the same request on a later tick can pass.
    static bool FailedAtOnce(std::uint64_t task) {
        std::uint64_t q[4] = {};
        if (!task || !ReadWordsAt(task, q, 4)) return false;
        Ref made{};
        ReadTaskResult(task, &made);
        return ((q[2] >> 16) & 0xFF) == 5 && !Valid(made);
    }
    struct Retry {
        bool active = false, ped = true;
        ModelKey model = 0;
        int attempts = 0;
        std::uint32_t next = 0;
    };
    Retry retry_;
    void ScheduleRetry(bool ped, ModelKey model) {
        if (!retry_.active || retry_.model != model || retry_.ped != ped) retry_ = Retry{true, ped, model, 0, 0};
        if (++retry_.attempts > 30) {
            Log("trainer: creation still refused after 30 tries (model, position or no owning script on any thread)");
            retry_.active = false;
            EndWatch();
            return;
        }
        retry_.next = ctx_.nowMs + 100;
        watch_.task = 0;
        if (retry_.attempts == 1 || retry_.attempts % 10 == 0) {
            char m[128];
            std::snprintf(m, sizeof(m), "trainer: creation refused at once (try %d); trying again on a later tick", retry_.attempts);
            Log(m);
        }
    }
    void StepRetry() {
        if (!retry_.active || ctx_.nowMs < retry_.next || !Valid(ctx_.ped)) return;
        if (retry_.ped) SpawnPed(ctx_, retry_.model);
        else SpawnObject(ctx_, retry_.model);
    }
    // The async native registers its task under a weak handle, so the runtime reclaims it within frames and the
    // request dies with it (runs 18-22, 58). A strong, script-owned pin (ABI 1.7) keeps it until the watch ends.
    void PinWatchedTask() {
        if (!watch_.task) return;
        std::uint64_t pin = 0;
        int rc = pinScript_(watch_.task, &pin);
        watch_.pin = rc == SHVI_OK ? pin : 0;
        char m[128];
        std::snprintf(m, sizeof(m), "trainer: task 0x%llX pinned: status %d, pin %llu", static_cast<unsigned long long>(watch_.task), rc,
                      static_cast<unsigned long long>(pin));
        Log(m);
    }
    void EndWatch() {
        watch_.active = false;
        if (watch_.pin) {
            int rc = unpinScript_(watch_.pin);
            char m[96];
            std::snprintf(m, sizeof(m), "trainer: task unpinned: status %d", rc);
            Log(m);
            watch_.pin = 0;
        }
    }
    void SpawnObject(const Ctx& c, ModelKey model) {
        if (!model) { Log("trainer: no model selected"); return; }
        Vec3 p = Ahead(c);
        StartSpawnWatch(SHVI_ENTITY_OBJECT, model, p);
        std::uint64_t a[10] = {};
        a[0] = model;
        a[1] = PackXY(p);
        a[2] = shvi_f2u(p.z);
        std::uint64_t task = 0;
        int rc = callScript_(kNativeModule, kCreateObjectWrapper, a, 10, &task, 1);
        LogScriptCall("object creation", model, rc, task);
        watch_.task = rc == SHVI_OK ? task : 0;
        if (FailedAtOnce(watch_.task)) { ScheduleRetry(false, model); return; }
        retry_.active = false;
        PinWatchedTask();
    }

    void UpdateStatus() {
        if (!exists_("GET_ENTITY_COORDS")) return;
        Vec3 p = A::GET_ENTITY_COORDS(ctx_.Target(), true);
        float h = exists_("GET_ENTITY_HEADING") ? A::GET_ENTITY_HEADING(ctx_.Target()) : 0.0f;
        float s = exists_("GET_ENTITY_SPEED") ? A::GET_ENTITY_SPEED(ctx_.Target()) : 0.0f;
        Feature* fc = Find("tp.freecam");
        char fcTag[48] = {};
        if (fc && fc->on && freecamWasOn_) {
            std::snprintf(fcTag, sizeof(fcTag), "  [FREECAM %.3gx]", freecamInput_.speedMul);
        }
        char intTag[48] = {};
        if (exists_("IS_VALID_INTERIOR") &&
            (exists_("GET_INTERIOR_FROM_PRIMARY_VIEW") || exists_("GET_INTERIOR_FROM_ENTITY") ||
             pinnedInterior_ != 0)) {
            std::int32_t intId = exists_("GET_INTERIOR_FROM_PRIMARY_VIEW") ? A::GET_INTERIOR_FROM_PRIMARY_VIEW() : 0;
            bool isPinnedFallback = false;
            if ((intId == 0 || !A::IS_VALID_INTERIOR(intId)) && exists_("GET_INTERIOR_FROM_ENTITY")) {
                intId = A::GET_INTERIOR_FROM_ENTITY(ctx_.ped);
            }
            if ((intId == 0 || !A::IS_VALID_INTERIOR(intId)) && pinnedInterior_ != 0 &&
                A::IS_VALID_INTERIOR(pinnedInterior_)) {
                intId = pinnedInterior_;
                isPinnedFallback = true;
            }
            if (intId != 0 && A::IS_VALID_INTERIOR(intId)) {
                const std::uint32_t rkey =
                    exists_("GET_ROOM_KEY_FROM_ENTITY") ? A::GET_ROOM_KEY_FROM_ENTITY(ctx_.Target()) : 0u;
                const char* pinMark = isPinnedFallback ? "*" : "";
                if (rkey != 0u) std::snprintf(intTag, sizeof(intTag), "  [INT %d%s R:%X]", intId, pinMark, rkey);
                else std::snprintf(intTag, sizeof(intTag), "  [INT %d%s]", intId, pinMark);
            }
        }
        char b[256];
        std::snprintf(b, sizeof(b), "X %.1f  Y %.1f  Z %.1f  H %.0f  %.0f km/h%s%s%s", p.x, p.y, p.z, h * kRadToDeg,
                      s * 3.6f, ctx_.inVehicle ? "  [vehicle]" : "", fcTag, intTag);
        status_ = b;
    }

    void Register() {
        using C = Category;
        const Ref none{};

        // ============================================================ PLAYER
        Toggle(C::Player, "player.god", "Invincible", {"SET_ENTITY_INVINCIBLE"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_INVINCIBLE(c.ped, f.on); });
        // The second story character's ped exists all the time, parked off-world (seen in game, run 23).
        Action(C::Player, "player.bringsecond", "Bring the second character here", {"VI_GET_SECONDARY_PLAYER_PED", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                   if (!Valid(o) || (o.lo == c.ped.lo && o.hi == c.ped.hi)) { Log("trainer: no second character ped"); return; }
                   A::SET_ENTITY_COORDS(o, Ahead(c), false, false, false, false, -1.0f);
               });
        Action(C::Teleport, "teleport.tosecond", "Teleport to the second character", {"VI_GET_SECONDARY_PLAYER_PED", "GET_ENTITY_COORDS", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                   if (!Valid(o) || (o.lo == c.ped.lo && o.hi == c.ped.hi)) { Log("trainer: no second character ped"); return; }
                   Vec3 q = A::GET_ENTITY_COORDS(o, false);
                   if (q.z > 2000.0f) { Log("trainer: the second character is parked off-world; bring it here instead"); return; }
                   A::SET_ENTITY_COORDS(c.Target(), Vec3{q.x + 1.0f, q.y, q.z}, false, false, false, false, -1.0f);
               });
        Action(C::Player, "player.heal", "Heal", {"SET_ENTITY_HEALTH", "GET_ENTITY_MAX_HEALTH"}, [none](Ctx& c, Feature&) {
            A::SET_ENTITY_HEALTH(c.ped, A::GET_ENTITY_MAX_HEALTH(c.ped, false), none, false, false);
        });
        Toggle(C::Player, "player.autoheal", "Keep health full", {"SET_ENTITY_HEALTH", "GET_ENTITY_MAX_HEALTH", "GET_ENTITY_HEALTH"},
               Hold::Interval, [none](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   int mx = A::GET_ENTITY_MAX_HEALTH(c.ped, false);
                   if (A::GET_ENTITY_HEALTH(c.ped) < mx) A::SET_ENTITY_HEALTH(c.ped, mx, none, false, false);
               });
        Action(C::Player, "player.vitals", "Restore all vitals (health, armour, ...)", {"VI_SET_PED_VITAL", "VI_GET_PED_VITAL_MAX"},
               [](Ctx& c, Feature&) { RestoreVitals(c.ped); });
        Toggle(C::Player, "player.keepvitals", "Keep all vitals full", {"VI_SET_PED_VITAL", "VI_GET_PED_VITAL_MAX", "VI_GET_PED_VITAL"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   for (int i = 0; i < kVitals; ++i) {
                       float mx = A::VI_GET_PED_VITAL_MAX(c.ped, i);
                       if (mx > 0.0f && A::VI_GET_PED_VITAL(c.ped, i) < mx) A::VI_SET_PED_VITAL(c.ped, mx, i);
                   }
               });
        Int(C::Player, "player.vitalindex", "Vital index", {}, 0, 0, kVitals - 1, 1, nullptr);
        Float(C::Player, "player.vitalvalue", "Set that vital (fraction of max)", {"VI_SET_PED_VITAL", "VI_GET_PED_VITAL_MAX"}, 1.0f, 0.0f, 1.0f, 0.1f,
              [this](Ctx& c, Feature& f) {
                  int i = Find("player.vitalindex")->i;
                  float mx = A::VI_GET_PED_VITAL_MAX(c.ped, i);
                  if (mx > 0.0f) A::VI_SET_PED_VITAL(c.ped, mx * f.f, i);
              });
        Int(C::Player, "player.maxhealth", "Max health", {"SET_PED_MAX_HEALTH", "SET_ENTITY_HEALTH"}, 200, 100, 10000, 100,
            [none](Ctx& c, Feature& f) {
                A::SET_PED_MAX_HEALTH(c.ped, f.i);
                A::SET_ENTITY_HEALTH(c.ped, f.i, none, false, false);
            });
        Float(C::Player, "player.regen", "Health recharge multiplier", {"SET_PLAYER_HEALTH_RECHARGE_MULTIPLIER", "GET_PLAYER_INDEX"},
              1.0f, 0.0f, 20.0f, 0.5f,
              [](Ctx&, Feature& f) { A::SET_PLAYER_HEALTH_RECHARGE_MULTIPLIER(A::GET_PLAYER_INDEX(), f.f); });
        Action(C::Player, "player.clearwanted", "Clear wanted level", {"CLEAR_PLAYER_WANTED_LEVEL"},
               [](Ctx& c, Feature&) { A::CLEAR_PLAYER_WANTED_LEVEL(c.ped); });
        Toggle(C::Player, "player.neverwanted", "Never wanted", {"CLEAR_PLAYER_WANTED_LEVEL", "SET_MAX_WANTED_LEVEL", "GET_PLAYER_WANTED_LEVEL"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (f.on) {
                       A::SET_MAX_WANTED_LEVEL(0);
                       if (A::GET_PLAYER_WANTED_LEVEL(c.ped) > 0) A::CLEAR_PLAYER_WANTED_LEVEL(c.ped);
                   } else {
                       A::SET_MAX_WANTED_LEVEL(5);  // the command clamps at 6; 5 is the stock story maximum
                   }
               });
        Int(C::Player, "player.setwanted", "Set wanted level", {"VI_RAISE_PLAYER_WANTED_LEVEL", "CLEAR_PLAYER_WANTED_LEVEL"}, 0, 0, 5, 1,
            [](Ctx& c, Feature& f) {
                // the raise native never lowers, so clear first
                A::CLEAR_PLAYER_WANTED_LEVEL(c.ped);
                if (f.i > 0) A::VI_RAISE_PLAYER_WANTED_LEVEL(c.ped, f.i);
            });
        Int(C::Player, "player.maxwanted", "Max wanted level", {"SET_MAX_WANTED_LEVEL"}, 5, 0, 6, 1,
            [](Ctx&, Feature& f) { A::SET_MAX_WANTED_LEVEL(f.i); });
        Toggle(C::Player, "player.wantedoff", "Disable wanted system", {"_SET_DISABLE_PLAYER_WANTED_LEVEL"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::_SET_DISABLE_PLAYER_WANTED_LEVEL(c.ped, f.on); });
        Toggle(C::Player, "player.ignored", "Everyone ignores player", {"SET_EVERYONE_IGNORE_PLAYER"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_EVERYONE_IGNORE_PLAYER(c.ped, f.on); });
        Toggle(C::Player, "player.policeignore", "Police ignore player", {"SET_POLICE_IGNORE_PLAYER"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_POLICE_IGNORE_PLAYER(c.ped, f.on); });
        Toggle(C::Player, "player.invisible", "Invisible", {"SET_ENTITY_VISIBLE"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_VISIBLE(c.ped, !f.on); });
        Int(C::Player, "player.alpha", "Opacity", {"SET_ENTITY_ALPHA"}, 255, 0, 255, 15,
            [](Ctx& c, Feature& f) { A::SET_ENTITY_ALPHA(c.ped, f.i, false); });
        Toggle(C::Player, "player.noragdoll", "No ragdoll", {"SET_PED_CAN_RAGDOLL"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_CAN_RAGDOLL(c.ped, !f.on); });
        Toggle(C::Player, "player.nodamage", "Cannot be damaged", {"SET_ENTITY_CAN_BE_DAMAGED"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_CAN_BE_DAMAGED(c.ped, !f.on); });
        Toggle(C::Player, "player.proofs", "All damage proofs", {"SET_ENTITY_PROOFS"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_PROOFS(c.ped, f.on ? 0x7FFFFFFF : 0, f.on); })
            .guess = true;  // VI takes a bit set here (GTA V took eight bools); which bit is which is not known
        Toggle(C::Player, "player.stamina", "Infinite stamina", {"_RESTORE_PED_STAMINA", "_GET_PED_MAX_STAMINA"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::_RESTORE_PED_STAMINA(c.ped, A::_GET_PED_MAX_STAMINA(c.ped));
               });
        Float(C::Player, "player.moverate", "Move rate", {"SET_PED_MOVE_RATE_OVERRIDE"}, 1.0f, 0.2f, 5.0f, 0.1f,
              [](Ctx& c, Feature& f) { A::SET_PED_MOVE_RATE_OVERRIDE(c.ped, f.f); });
        Toggle(C::Player, "player.fastrun", "Hold move rate", {"SET_PED_MOVE_RATE_OVERRIDE"}, Hold::Frame,
               [this](Ctx& c, Feature& f) {
                   Feature* r = Find("player.moverate");
                   if (f.on && r) A::SET_PED_MOVE_RATE_OVERRIDE(c.ped, r->f);
               });
        Toggle(C::Player, "player.freeze", "Freeze position", {"FREEZE_ENTITY_POSITION"}, Hold::None,
               [](Ctx& c, Feature& f) { A::FREEZE_ENTITY_POSITION(c.ped, f.on); });
        Toggle(C::Player, "player.nogravity", "No gravity", {"SET_PED_GRAVITY"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_GRAVITY(c.ped, !f.on); });
        Toggle(C::Player, "player.nocollision", "No collision", {"SET_ENTITY_COLLISION"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_COLLISION(c.ped, !f.on, false, false); })
            .checked = "2026-11-26: GET_ENTITY_COLLISION_DISABLED read 1 on, 0 off";  // VI added a second bool; both are set alike here
        Action(C::Player, "player.clean", "Clean blood and water", {"CLEAR_PED_BLOOD_DAMAGE", "CLEAR_PED_WETNESS"},
               [](Ctx& c, Feature&) {
                   A::CLEAR_PED_BLOOD_DAMAGE(c.ped);
                   A::CLEAR_PED_WETNESS(c.ped);
               });
        // Risky on the player while a script is driving it: in the game's first scene this killed the game in
        // 3 of 7 uses (runs 35, 36 and 45; a fatal write on an engine thread at image+0x2215C35), with either
        // value of the last flag. It is also what frees the ped from the scripted action there. Experimental.
        Action(C::Player, "player.stoptasks", "Stop current action (can crash in scripted scenes)", {"CLEAR_PED_TASKS_IMMEDIATELY"},
               [](Ctx& c, Feature&) { A::CLEAR_PED_TASKS_IMMEDIATELY(c.ped, false, false); }).guess = true;
        Action(C::Player, "player.suicide", "Suicide", {"SET_ENTITY_HEALTH"},
               [none](Ctx& c, Feature&) { A::SET_ENTITY_HEALTH(c.ped, 0, none, false, false); });

        Action(C::Player, "player.launch", "Launch upwards", {"SET_ENTITY_VELOCITY"},
               [](Ctx& c, Feature&) { A::SET_ENTITY_VELOCITY(c.ped, V(0, 0, 18.0f)); });
        Toggle(C::Player, "player.entitygravity", "No gravity (entity)", {"SET_ENTITY_HAS_GRAVITY"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_HAS_GRAVITY(c.ped, !f.on); });
        Int(C::Player, "player.accuracy", "Accuracy", {"SET_PED_ACCURACY"}, 100, 0, 100, 10,
            [](Ctx& c, Feature& f) { A::SET_PED_ACCURACY(c.ped, f.i); });
        Float(C::Player, "player.sweat", "Sweat", {"SET_PED_SWEAT"}, 0.0f, 0.0f, 100.0f, 10.0f,
              [](Ctx& c, Feature& f) { A::SET_PED_SWEAT(c.ped, f.f); });
        Action(C::Player, "player.extinguish", "Put out fire on player", {"STOP_ENTITY_FIRE"},
               [](Ctx& c, Feature&) { A::STOP_ENTITY_FIRE(c.ped, false, true); });
        Toggle(C::Player, "player.onlyplayerdamage", "Only damaged by player", {"SET_ENTITY_ONLY_DAMAGED_BY_PLAYER"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_ENTITY_ONLY_DAMAGED_BY_PLAYER(c.ped, f.on); });

        Action(C::Player, "player.model", "Change player model: model selected in SPAWN",
               {"SET_PLAYER_MODEL", "GET_PLAYER_INDEX", "REQUEST_MODEL", "HAS_MODEL_LOADED", "IS_MODEL_VALID", "SET_MODEL_AS_NO_LONGER_NEEDED"},
               [this](Ctx&, Feature&) {
                   ModelKey model = SelectedModel();
                   using shvi::invoke;
                   using shvi::sdk::EngineHash;
                   if (!model || !ModelQuery("IS_MODEL_VALID", model)) { Log("trainer: model not valid (models are 64-bit keys)"); return; }
                   invoke<void>(EngineHash("REQUEST_MODEL"), model, false);
                   for (int i = 0; i < 200 && !ModelQuery("HAS_MODEL_LOADED", model); ++i) shvi::wait(0);
                   if (ModelQuery("HAS_MODEL_LOADED", model)) invoke<void>(EngineHash("SET_PLAYER_MODEL"), A::GET_PLAYER_INDEX(), model, false);
                   invoke<void>(EngineHash("SET_MODEL_AS_NO_LONGER_NEEDED"), model);
               }).guess = true;  // GTA V's sequence; VI's extra flag arguments are left false

        Toggle(C::Player, "player.breath", "Unlimited breath underwater", {"SET_PED_MAX_TIME_UNDERWATER", "SET_PED_MAX_TIME_IN_WATER"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   // seconds; scripts pass values of this order to lift the limit. Off restores a short default.
                   A::SET_PED_MAX_TIME_UNDERWATER(c.ped, f.on ? 100000.0f : 30.0f);
                   A::SET_PED_MAX_TIME_IN_WATER(c.ped, f.on ? 100000.0f : 30.0f);
               }).guess = true;  // the stock limits are not known, so "off" is an assumed 30 s
        Action(C::Player, "player.jump", "Jump", {"TASK_JUMP"}, [](Ctx& c, Feature&) { A::TASK_JUMP(c.ped, true); });
        Action(C::Player, "player.ability", "Activate special ability", {"_SPECIAL_ABILITY_SET_ACTIVATE"},
               [](Ctx& c, Feature&) { A::_SPECIAL_ABILITY_SET_ACTIVATE(c.ped, 0); });
        // The ability meter (types 0 and 1 are the only ones scripts use). Names read from the code, not yet
        // confirmed in game: experimental through their confidence.
        Action(C::Player, "player.abilitycharge", "Charge special ability", {"VI_CHARGE_SPECIAL_ABILITY"}, [](Ctx& c, Feature&) {
            A::VI_CHARGE_SPECIAL_ABILITY(c.ped, 0, 1.0f, false, false);  // the form scripts use
            A::VI_CHARGE_SPECIAL_ABILITY(c.ped, 1, 1.0f, false, false);
        });
        // The amount getter is not a 0..1 fraction (read 10.0 in game), so this charges on every interval.
        Toggle(C::Player, "player.abilityfull", "Keep special ability charged", {"VI_CHARGE_SPECIAL_ABILITY"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   for (int t = 0; t < 2; ++t) A::VI_CHARGE_SPECIAL_ABILITY(c.ped, t, 1.0f, false, false);
               });
        Action(C::Player, "player.abilityreset", "Reset special ability", {"VI_RESET_PLAYER_SPECIAL_ABILITY"},
               [](Ctx& c, Feature&) { A::VI_RESET_PLAYER_SPECIAL_ABILITY(c.ped, 0); });
        Toggle(C::Player, "player.abilityoff", "Disable special ability", {"_SPECIAL_ABILITY_SET_DISABLED"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::_SPECIAL_ABILITY_SET_DISABLED(c.ped, 0, f.on); });
        Toggle(C::Player, "player.autowalk", "Auto-walk forward", {"SIMULATE_PLAYER_INPUT_GAIT", "GET_PLAYER_INDEX"}, Hold::Interval,
               [](Ctx&, Feature& f) {
                   // as most scripts call it: speed 1.0, a duration in ms, heading 0, both flags false
                   if (f.on) A::SIMULATE_PLAYER_INPUT_GAIT(A::GET_PLAYER_INDEX(), 1.0f, 1000, 0.0f, false, false);
               });

        // ============================================================ WEAPONS
        Toggle(C::Weapons, "weapon.infclip", "Infinite ammo (no reload)", {"SET_PED_INFINITE_AMMO_CLIP"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_INFINITE_AMMO_CLIP(c.ped, f.on); });
        Action(C::Weapons, "weapon.refill", "Refill current weapon", {"_REFILL_AMMO_IN_CURRENT_PED_WEAPON"},
               [](Ctx& c, Feature&) { A::_REFILL_AMMO_IN_CURRENT_PED_WEAPON(c.ped); });
        Toggle(C::Weapons, "weapon.autorefill", "Keep current weapon full", {"_REFILL_AMMO_IN_CURRENT_PED_WEAPON"}, Hold::Interval,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::_REFILL_AMMO_IN_CURRENT_PED_WEAPON(c.ped);
               });
        Action(C::Weapons, "weapon.fillclip", "Fill clip of best weapon",
               {"GET_BEST_PED_WEAPON", "GET_MAX_AMMO_IN_CLIP", "SET_AMMO_IN_CLIP"}, [](Ctx& c, Feature&) {
                   std::uint32_t w = A::GET_BEST_PED_WEAPON(c.ped, false, true);
                   if (w) A::SET_AMMO_IN_CLIP(c.ped, w, A::GET_MAX_AMMO_IN_CLIP(c.ped, w));
               });
        Choice(C::Weapons, "weapon.collection", "Give weapon collection", {"_GIVE_WEAPON_COLLECTION_TO_PED"}, kWeaponCollections,
               [](Ctx& c, Feature& f) {
                   // scripts call it as (ped, collection, 0x066532DD "LoadOut")
                   std::uint32_t h = HashAt(kWeaponCollections, f.i);
                   if (h) A::_GIVE_WEAPON_COLLECTION_TO_PED(c.ped, h, 0x066532DDu);
               }).checked = "runs 47, 50 and 2026-11-26: the listed weapons change with each collection (1 to 4)";
        // A collection replaces the ped's weapons (seen in game, run 47: 1 -> 2 -> 4 -> 2 listed weapons). This
        // applies each collection in turn, counts the listed weapons the ped then has,
        // logs the table and ends on the largest one. Five seconds apart: the weapons arrive late.
        Action(C::Weapons, "weapon.bestcollection", "Give the largest weapon collection",
               {"_GIVE_WEAPON_COLLECTION_TO_PED", "HAS_PED_GOT_WEAPON"}, [this](Ctx&, Feature&) {
                   scan_ = CollectionScan{};
                   scan_.active = true;
                   Log("trainer: trying every weapon collection");
               }).checked = "2026-11-26: scanned all collections, applied the largest (4 listed weapons)";
        Choice(C::Weapons, "weapon.equip", "Equip weapon", {"SET_CURRENT_PED_WEAPON"}, kWeapons, [](Ctx& c, Feature& f) {
            std::uint32_t h = HashAt(kWeapons, f.i);
            if (h) A::SET_CURRENT_PED_WEAPON(c.ped, h, true, 0, false, false, 4);
        });
        Int(C::Weapons, "weapon.givecount", "Give: count", {}, 1, 1, 10, 1, nullptr);
        Action(C::Weapons, "weapon.give", "Give the weapon selected above (async)", {"VI_GIVE_ITEM_TO_PED_ASYNC"}, [this](Ctx& c, Feature&) {
            std::uint32_t h = HashAt(kWeapons, Find("weapon.equip")->i);
            if (h) GiveItem(c.ped, h, Find("weapon.givecount")->i);
        }).blocked = kAsyncBlocked;
        Action(C::Weapons, "weapon.giveall", "Give every listed weapon (async)", {"VI_GIVE_ITEM_TO_PED_ASYNC"}, [](Ctx& c, Feature&) {
            for (const auto& w : kWeapons)
                if (w.hash) GiveItem(c.ped, w.hash, 1);
        }).blocked = kAsyncBlocked;
        Choice(C::Weapons, "weapon.ammotype", "Ammo type", {}, kAmmoTypes, nullptr);
        // In game the native only raises the count and stops at the type's maximum: 0 -> 37 -> 60 took, 60 -> 10
        // did not, 250 gave 100. To lower, remove all ammo first.
        Int(C::Weapons, "weapon.setammo", "Raise ammo of that type to", {"SET_PED_AMMO_BY_TYPE"}, 250, 0, 9999, 50,
            [this](Ctx& c, Feature& f) {
                Feature* t = Find("weapon.ammotype");
                std::uint32_t h = t ? HashAt(kAmmoTypes, t->i) : 0;
                if (h) A::SET_PED_AMMO_BY_TYPE(c.ped, h, f.i, 0);
            })
            .checked = "2026-11-26: pistol ammo 0 -> 37 -> 60 by read-back; never lowers, capped at 100";
        Action(C::Weapons, "weapon.drop", "Drop current weapon", {"MAKE_PED_DROP_WEAPON"},
               [](Ctx& c, Feature&) { A::MAKE_PED_DROP_WEAPON(c.ped, true, 0, false, false); });
        Action(C::Weapons, "weapon.removeammo", "Remove all ammo", {"_REMOVE_ALL_PED_AMMO"},
               [](Ctx& c, Feature&) { A::_REMOVE_ALL_PED_AMMO(c.ped); })
            .checked = "2026-11-26: pistol 100 and a second type 12 -> none left by read-back";
        Toggle(C::Weapons, "weapon.hide", "Hide carried weapons", {"_HIDE_PED_WEAPONS"}, Hold::None,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::_HIDE_PED_WEAPONS(c.ped, 2, true);
               });
        Toggle(C::Weapons, "weapon.keepdrop", "Keep weapons when dead", {"SET_PED_DROPS_WEAPONS_WHEN_DEAD"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_DROPS_WEAPONS_WHEN_DEAD(c.ped, 0, !f.on); });

        // ============================================================ VEHICLE
        Action(C::Vehicle, "veh.repair", "Repair",
               {"SET_VEHICLE_FIXED", "SET_VEHICLE_ENGINE_HEALTH", "SET_VEHICLE_BODY_HEALTH", "SET_VEHICLE_PETROL_TANK_HEALTH"},
               [](Ctx& c, Feature&) {
                   if (!c.inVehicle) return;
                   A::SET_VEHICLE_FIXED(c.veh);
                   // VI healths are 0..1, not GTA V's 0..1000: an untouched vehicle read 1 / 1 / 1 in game (run 25).
                   A::SET_VEHICLE_ENGINE_HEALTH(c.veh, 1.0f);
                   A::SET_VEHICLE_BODY_HEALTH(c.veh, 1.0f);
                   A::SET_VEHICLE_PETROL_TANK_HEALTH(c.veh, 1.0f);
               });
        Action(C::Vehicle, "veh.clean", "Wash", {"SET_VEHICLE_DIRT_LEVEL"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_DIRT_LEVEL(c.veh, 0.0f);
        });
        Toggle(C::Vehicle, "veh.god", "Indestructible",
               {"SET_ENTITY_INVINCIBLE", "SET_VEHICLE_STRONG", "SET_VEHICLE_TYRES_CAN_BURST", "SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (!c.inVehicle) return;
                   A::SET_ENTITY_INVINCIBLE(c.veh, f.on);
                   A::SET_VEHICLE_STRONG(c.veh, f.on);
                   A::SET_VEHICLE_TYRES_CAN_BURST(c.veh, !f.on);
                   A::SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED(c.veh, !f.on);
               });
        Toggle(C::Vehicle, "veh.autorepair", "Auto repair", {"SET_VEHICLE_FIXED", "GET_VEHICLE_ENGINE_HEALTH", "GET_VEHICLE_BODY_HEALTH"},
               Hold::Interval, [](Ctx& c, Feature& f) {
                   if (!f.on || !c.inVehicle) return;
                   if (A::GET_VEHICLE_ENGINE_HEALTH(c.veh) < 900.0f || A::GET_VEHICLE_BODY_HEALTH(c.veh) < 900.0f) A::SET_VEHICLE_FIXED(c.veh);
               });
        Toggle(C::Vehicle, "veh.engine", "Engine running", {"SET_VEHICLE_ENGINE_ON"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_ENGINE_ON(c.veh, f.on, true, false);
        });
        Float(C::Vehicle, "veh.boostspeed", "Boost speed (m/s)", {}, 40.0f, 5.0f, 150.0f, 5.0f, nullptr);
        Action(C::Vehicle, "veh.boost", "Boost", {"SET_VEHICLE_FORWARD_SPEED"}, [this](Ctx& c, Feature&) {
            Feature* s = Find("veh.boostspeed");
            if (c.inVehicle) A::SET_VEHICLE_FORWARD_SPEED(c.veh, s ? s->f : 40.0f, false);
        });
        Action(C::Vehicle, "veh.stop", "Stop dead", {"SET_VEHICLE_FORWARD_SPEED"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_FORWARD_SPEED(c.veh, 0.0f, false);
        });
        Action(C::Vehicle, "veh.flip", "Set on wheels", {"SET_VEHICLE_ON_GROUND_PROPERLY"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_ON_GROUND_PROPERLY(c.veh, true, 0, false);
        });
        ChoiceList(C::Vehicle, "veh.lights", "Lights", {"SET_VEHICLE_LIGHTS"}, {"Normal", "Off", "On", "On (3)"},
                   [](Ctx& c, Feature& f) {
                       if (c.inVehicle) A::SET_VEHICLE_LIGHTS(c.veh, f.i);
                   });
        ChoiceList(C::Vehicle, "veh.locks", "Door locks", {"SET_VEHICLE_DOORS_LOCKED"},
                   {"None", "Unlocked", "Locked", "Locked for player", "Locked (player inside)"}, [](Ctx& c, Feature& f) {
                       if (c.inVehicle) A::SET_VEHICLE_DOORS_LOCKED(c.veh, f.i);
                   });
        Action(C::Vehicle, "veh.opendoors", "Open all doors", {"SET_VEHICLE_DOOR_OPEN"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int d = 0; d < 6; ++d) A::SET_VEHICLE_DOOR_OPEN(c.veh, d, false, true);
        });
        Action(C::Vehicle, "veh.closedoors", "Close all doors", {"SET_VEHICLE_DOORS_SHUT"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_VEHICLE_DOORS_SHUT(c.veh, true);
        });
        Toggle(C::Vehicle, "veh.seatbelt", "Never fall off or fly out", {"SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE"}, Hold::Interval,
               [](Ctx& c, Feature& f) { A::SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE(c.ped, f.on ? 1 : 0); });
        Toggle(C::Vehicle, "veh.nogravity", "No gravity", {"SET_VEHICLE_GRAVITY"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_GRAVITY(c.veh, !f.on);
        });
        Toggle(C::Vehicle, "veh.invisible", "Invisible vehicle", {"SET_ENTITY_VISIBLE"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_ENTITY_VISIBLE(c.veh, !f.on);
        });
        Action(C::Vehicle, "veh.bursttyres", "Burst tyres", {"SET_VEHICLE_TYRE_BURST"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int t = 0; t < 8; ++t) A::SET_VEHICLE_TYRE_BURST(c.veh, t, true, 1000.0f);
        });
        Action(C::Vehicle, "veh.warpnearest", "Enter nearest vehicle", {"SET_PED_INTO_VEHICLE", "GET_ENTITY_COORDS"},
               [](Ctx& c, Feature&) {
                   auto v = Nearby(c, SHVI_ENTITY_VEHICLE, 80.0f, true);
                   if (!v.empty()) A::SET_PED_INTO_VEHICLE(c.ped, v.front(), -1);
               });
        Action(C::Vehicle, "veh.explode", "Explode", {"EXPLODE_VEHICLE"}, [none](Ctx& c, Feature&) {
            if (c.inVehicle) A::EXPLODE_VEHICLE(c.veh, true, false, none);
        });
        Action(C::Vehicle, "veh.delete", "Delete", {"DELETE_VEHICLE", "SET_ENTITY_AS_MISSION_ENTITY"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            Ref v = c.veh;
            A::SET_ENTITY_AS_MISSION_ENTITY(v, true, true);
            A::DELETE_VEHICLE(shvi_p2u(&v));  // takes the address of the script's reference and clears it
        }).guess = true;  // the by-reference argument is assumed to be a pointer to the 16-byte reference

        Toggle(C::Vehicle, "veh.handbrake", "Handbrake", {"SET_VEHICLE_HANDBRAKE"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_HANDBRAKE(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.interiorlight", "Interior light", {"SET_VEHICLE_INTERIORLIGHT"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_INTERIORLIGHT(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.fullbeam", "Full beam", {"SET_VEHICLE_FULLBEAM"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_FULLBEAM(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.hazards", "Hazard lights", {"SET_VEHICLE_INDICATOR_LIGHTS"}, Hold::None, [](Ctx& c, Feature& f) {
            if (!c.inVehicle) return;
            A::SET_VEHICLE_INDICATOR_LIGHTS(c.veh, false, f.on);
            A::SET_VEHICLE_INDICATOR_LIGHTS(c.veh, true, f.on);
        });
        Toggle(C::Vehicle, "veh.alarm", "Alarm", {"SET_VEHICLE_ALARM"}, Hold::None, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_ALARM(c.veh, f.on);
        });
        Toggle(C::Vehicle, "veh.burnout", "Burnout", {"SET_VEHICLE_BURNOUT"}, Hold::Interval, [](Ctx& c, Feature& f) {
            if (c.inVehicle) A::SET_VEHICLE_BURNOUT(c.veh, f.on);
        });
        Action(C::Vehicle, "veh.fixtyres", "Fix tyres", {"SET_VEHICLE_TYRE_FIXED"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int t = 0; t < 8; ++t) A::SET_VEHICLE_TYRE_FIXED(c.veh, t);
        });
        Action(C::Vehicle, "veh.breakdoors", "Break off doors", {"SET_VEHICLE_DOOR_BROKEN"}, [](Ctx& c, Feature&) {
            if (!c.inVehicle) return;
            for (int d = 0; d < 6; ++d) A::SET_VEHICLE_DOOR_BROKEN(c.veh, d, false);
        });
        Float(C::Vehicle, "veh.power", "Engine power boost", {"SET_VEHICLE_CHEAT_POWER_INCREASE"}, 1.0f, 0.5f, 10.0f, 0.5f,
              [](Ctx& c, Feature& f) {
                  if (c.inVehicle) A::SET_VEHICLE_CHEAT_POWER_INCREASE(c.veh, f.f);
              });
        Float(C::Vehicle, "veh.maxspeed", "Top speed limit (m/s)", {"SET_VEHICLE_MAX_SPEED"}, 80.0f, 5.0f, 300.0f, 5.0f,
              [](Ctx& c, Feature& f) {
                  if (c.inVehicle) A::SET_VEHICLE_MAX_SPEED(c.veh, f.f);
              });
        Float(C::Vehicle, "veh.steerbias", "Steering bias", {"SET_VEHICLE_STEER_BIAS"}, 0.0f, -1.0f, 1.0f, 0.1f,
              [](Ctx& c, Feature& f) {
                  if (c.inVehicle) A::SET_VEHICLE_STEER_BIAS(c.veh, f.f);
              });
        Action(C::Vehicle, "veh.own", "Mark as owned, not stolen", {"SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER", "SET_VEHICLE_IS_STOLEN"},
               [](Ctx& c, Feature&) {
                   if (!c.inVehicle) return;
                   A::SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER(c.veh, true);
                   A::SET_VEHICLE_IS_STOLEN(c.veh, false);
               });
        Action(C::Vehicle, "veh.launch", "Launch upwards", {"SET_ENTITY_VELOCITY"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::SET_ENTITY_VELOCITY(c.veh, V(0, 0, 25.0f));
        });
        Action(C::Vehicle, "veh.extinguish", "Put out fire on vehicle", {"STOP_ENTITY_FIRE"}, [](Ctx& c, Feature&) {
            if (c.inVehicle) A::STOP_ENTITY_FIRE(c.veh, false, true);
        });

        // ============================================================ SPAWN
        // Creation is asynchronous in GTA VI (docs/NATIVEDB.md, section 7): the natives return a task, and
        // the entity shows up in its pool some frames later. Nothing here reads the task.
        Feature& model = ChoiceList(C::Spawn, "spawn.model", "Model (shvi\\trainer_models.txt)", {}, {"(list is empty)"}, nullptr);
        (void)model;
        Float(C::Spawn, "spawn.distance", "Distance ahead (m)", {}, 6.0f, 1.0f, 50.0f, 1.0f, nullptr);
        const char* vehicleExperiment = std::getenv("SHVI_EXPERIMENTAL_VEHICLE");
        const bool experimentalVehicle = vehicleExperiment && !std::strcmp(vehicleExperiment, "1");
        { Feature& vf = Action(C::Spawn, "spawn.vehicle", "Spawn vehicle: listed model", {"VI_CREATE_VEHICLE_ASYNC", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) { SpawnVehicle(c, SelectedModel()); });
          vf.blocked = experimentalVehicle ? nullptr : kAsyncBlocked; vf.scriptCall = true; vf.guess = true; }
        { Feature& vf = Action(C::Spawn, "spawn.vehiclecopy", "Spawn vehicle: same model as mine or nearest",
               {"VI_CREATE_VEHICLE_ASYNC", "GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   Ref src = c.veh;
                   if (!c.inVehicle) {
                       auto v = Nearby(c, SHVI_ENTITY_VEHICLE, 100.0f, true);
                       if (!v.empty()) src = v.front();
                   }
                   if (Valid(src)) SpawnVehicle(c, ModelOf(src));
                   else Log("trainer: no vehicle to copy");
               });
          vf.blocked = experimentalVehicle ? nullptr : kAsyncBlocked; vf.scriptCall = true; vf.guess = true; }
        Action(C::Spawn, "spawn.collectvehicles", "Add nearby vehicle models to the list", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) { CollectVehicleModels(c); });
        { Feature& sf = Action(C::Spawn, "spawn.ped", "Spawn ped: listed model", {"GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) { SpawnPed(c, SelectedModel()); }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.pedcopy", "Spawn ped: same model as nearest",
               {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   auto v = Nearby(c, SHVI_ENTITY_PED, 100.0f, true);
                   if (!v.empty()) SpawnPed(c, ModelOf(v.front()));
                   else Log("trainer: no ped to copy");
               }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        // Story characters ("persistent characters") have synchronous natives: no Task, so none of the async
        // spawn problems. Flow as in shipped scripts: handle by character hash, force the spawn, take the ped.
        // The names are the guide's (RDR2-style) and unverified: experimental through their confidence.
        Choice(C::Spawn, "spawn.character", "Story character", {"_CREATE_PERSISTENT_CHARACTER"}, kCharacters, nullptr);
        Action(C::Spawn, "spawn.charspawn", "Spawn that story character here",
               {"_CREATE_PERSISTENT_CHARACTER", "_FORCE_SPAWN_PERSCHAR", "_GET_PERSCHAR_PED_INDEX", "_IS_PERSISTENT_CHARACTER_VALID",
                "SET_ENTITY_COORDS", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   std::uint32_t h = HashAt(kCharacters, Find("spawn.character")->i);
                   if (!h) { Log("trainer: no character selected"); return; }
                   char b[220];
                   Ref pc = A::_CREATE_PERSISTENT_CHARACTER(h);
                   bool valid = Valid(pc) && A::_IS_PERSISTENT_CHARACTER_VALID(pc);
                   std::snprintf(b, sizeof(b), "trainer: character 0x%08X -> handle %llX:%llX, valid %d", h, (unsigned long long)pc.lo,
                                 (unsigned long long)pc.hi, valid ? 1 : 0);
                   Log(b);
                   if (!valid) return;
                   Ref before = A::_GET_PERSCHAR_PED_INDEX(pc);
                   A::_FORCE_SPAWN_PERSCHAR(pc);
                   Ref ped = A::_GET_PERSCHAR_PED_INDEX(pc);
                   std::snprintf(b, sizeof(b), "trainer: character ped before the spawn %llX:%llX, after %llX:%llX", (unsigned long long)before.lo,
                                 (unsigned long long)before.hi, (unsigned long long)ped.lo, (unsigned long long)ped.hi);
                   Log(b);
                   lastCharacter_ = pc;
                   if (!Valid(ped)) return;
                   A::SET_ENTITY_COORDS(ped, Ahead(c), false, false, false, false, -1.0f);
                   lastSpawned_ = ped;
               });
        // A handle comes back only for characters whose definition is registered at that point of the game
        // (0x144FCD1C0); the others return zero. This lists which ones are, and whether they have a ped.
        Action(C::Spawn, "spawn.charlist", "Log which story characters are available",
               {"_CREATE_PERSISTENT_CHARACTER", "_GET_PERSCHAR_PED_INDEX", "_IS_PERSISTENT_CHARACTER_VALID"}, [this](Ctx&, Feature&) {
                   int ok = 0, n = 0;
                   for (const HashName& hn : kCharacters) {
                       ++n;
                       Ref pc = A::_CREATE_PERSISTENT_CHARACTER(hn.hash);
                       if (!Valid(pc)) continue;
                       ++ok;
                       Ref ped = A::_GET_PERSCHAR_PED_INDEX(pc);
                       char b[200];
                       std::snprintf(b, sizeof(b), "trainer: character %s (0x%08X): handle %llX:%llX valid %d, ped %s", hn.name, hn.hash,
                                     (unsigned long long)pc.lo, (unsigned long long)pc.hi, A::_IS_PERSISTENT_CHARACTER_VALID(pc) ? 1 : 0,
                                     Valid(ped) ? "exists" : "none");
                       Log(b);
                   }
                   char b[96];
                   std::snprintf(b, sizeof(b), "trainer: %d of %d story characters have a handle here", ok, n);
                   Log(b);
               });
        Action(C::Spawn, "spawn.charinfo", "Log the spawned character", {"_GET_PERSCHAR_PED_INDEX", "GET_ENTITY_COORDS", "GET_ENTITY_MODEL"},
               [this](Ctx& c, Feature&) {
                   char b[220];
                   Ref ped = Valid(lastCharacter_) ? A::_GET_PERSCHAR_PED_INDEX(lastCharacter_) : Ref{};
                   if (!Valid(ped)) { Log("trainer: character ped: none"); return; }
                   Vec3 q = A::GET_ENTITY_COORDS(ped, false), me = A::GET_ENTITY_COORDS(c.ped, false);
                   std::snprintf(b, sizeof(b), "trainer: character ped %llX:%llX model 0x%08X at %.1f %.1f %.1f, %.1f m from the player",
                                 (unsigned long long)ped.lo, (unsigned long long)ped.hi, A::GET_ENTITY_MODEL(ped), q.x, q.y, q.z,
                                 std::sqrt(Dist2(q, me)));
                   Log(b);
               });
        Action(C::Spawn, "spawn.charbring", "Bring the spawned character here", {"_GET_PERSCHAR_PED_INDEX", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Ref ped = Valid(lastCharacter_) ? A::_GET_PERSCHAR_PED_INDEX(lastCharacter_) : Ref{};
                   if (Valid(ped)) A::SET_ENTITY_COORDS(ped, Ahead(c), false, false, false, false, -1.0f);
               });
        Action(C::Spawn, "spawn.chardespawn", "Despawn the spawned character", {"_FORCE_DESPAWN_PERSCHAR"}, [this](Ctx&, Feature&) {
            if (Valid(lastCharacter_)) A::_FORCE_DESPAWN_PERSCHAR(lastCharacter_);
        });
        { Feature& sf = Action(C::Spawn, "spawn.clone", "Spawn ped: same model as player", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) { SpawnPed(c, ModelOf(c.ped)); }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.object", "Spawn object: listed model", {"GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) { SpawnObject(c, SelectedModel()); }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.objectcopy", "Spawn object: same model as nearest", {"GET_ENTITY_MODEL", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) {
                   auto v = Nearby(c, SHVI_ENTITY_OBJECT, 60.0f, true);
                   if (!v.empty()) SpawnObject(c, ModelOf(v.front()));
                   else Log("trainer: no object to copy");
               }); sf.scriptCall = true; sf.checked = kSpawnChecked; }
        Text(C::Spawn, "spawn.custom_model", "Custom model (name or 0xHASH)", {}, "",
             "SPAWN MODEL (NAME OR 0xHEX)", "e.g. a_c_alligator_01 or 0xE16499EB1B7A6734",
             [](const std::string& input) -> shvi::ui::TextValidation {
                 std::uint64_t hash = 0;
                 bool wasHex = false;
                 if (!ParseNameOrHash64(input, &hash, &wasHex) || !hash)
                     return {false, "Enter a model name (e.g. a_c_alligator_01) or 0xHASH"};
                 char msg[96];
                 std::snprintf(msg, sizeof(msg), "%s -> 0x%016llX", wasHex ? "Hex hash" : "MM3-64",
                               static_cast<unsigned long long>(hash));
                 return {true, msg};
             },
             [this](Ctx&, Feature& f) {
                 std::uint64_t hash = 0;
                 bool wasHex = false;
                 if (!ParseNameOrHash64(f.s, &hash, &wasHex) || !hash) return;
                 char b[160];
                 std::snprintf(b, sizeof(b), "trainer: custom model '%s' (%s 0x%016llX)",
                               TrimCopy(f.s).c_str(), wasHex ? "hex" : "mm3_64",
                               static_cast<unsigned long long>(hash));
                 Log(b);
                 SetFreecamToast("MODEL READY", 1200u);
             });
        { Feature& sf = Action(C::Spawn, "spawn.ped_custom", "Spawn ped: custom model",
               {"GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) { SpawnPed(c, CustomModel()); });
          sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& sf = Action(C::Spawn, "spawn.object_custom", "Spawn object: custom model",
               {"GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) { SpawnObject(c, CustomModel()); });
          sf.scriptCall = true; sf.checked = kSpawnChecked; }
        { Feature& vf = Action(C::Spawn, "spawn.vehicle_custom", "Spawn vehicle: custom model",
               {"VI_CREATE_VEHICLE_ASYNC", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) { SpawnVehicle(c, CustomModel()); });
          vf.blocked = experimentalVehicle ? nullptr : kAsyncBlocked; vf.scriptCall = true; vf.guess = true; }
        Action(C::Spawn, "spawn.deletepeds", "Delete nearby peds", {"DELETE_PED", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (Ref p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) {
                A::SET_ENTITY_AS_MISSION_ENTITY(p, true, true);
                A::DELETE_PED(shvi_p2u(&p));
            }
        }).guess = true;
        Action(C::Spawn, "spawn.deletevehicles", "Delete nearby vehicles", {"DELETE_VEHICLE", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (Ref v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)) {
                A::SET_ENTITY_AS_MISSION_ENTITY(v, true, true);
                A::DELETE_VEHICLE(shvi_p2u(&v));
            }
        }).guess = true;

        // ============================================================ TELEPORT
        Action(C::Teleport, "tp.waypoint", "To map waypoint", {"IS_WAYPOINT_ACTIVE", "_GET_WAYPOINT_COORDS", "SET_ENTITY_COORDS", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   if (!A::IS_WAYPOINT_ACTIVE()) { Log("trainer: no waypoint set"); return; }
                   Vec3 w = A::_GET_WAYPOINT_COORDS();
                   Vec3 me = A::GET_ENTITY_COORDS(c.Target(), true);
                   MoveTo(c, V(w.x, w.y, w.z != 0.0f ? w.z : me.z));
               });
        Action(C::Teleport, "tp.clearwaypoint", "Remove map waypoint", {"SET_WAYPOINT_OFF"}, [](Ctx&, Feature&) { A::SET_WAYPOINT_OFF(); });
        Float(C::Teleport, "tp.step", "Step (m)", {}, 5.0f, 1.0f, 500.0f, 1.0f, nullptr);
        Action(C::Teleport, "tp.forward", "Step forward", {"GET_ENTITY_FORWARD_VECTOR", "GET_ENTITY_COORDS", "SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   float d = Find("tp.step")->f;
                   MoveTo(c, Add(A::GET_ENTITY_COORDS(c.Target(), true), Mul(A::GET_ENTITY_FORWARD_VECTOR(c.Target()), d)));
               });
        Action(C::Teleport, "tp.up", "Step up", {"GET_ENTITY_COORDS", "SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            MoveTo(c, Add(A::GET_ENTITY_COORDS(c.Target(), true), V(0, 0, Find("tp.step")->f)));
        });
        Action(C::Teleport, "tp.down", "Step down", {"GET_ENTITY_COORDS", "SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            MoveTo(c, Add(A::GET_ENTITY_COORDS(c.Target(), true), V(0, 0, -Find("tp.step")->f)));
        });
        Int(C::Teleport, "tp.slot", "Slot", {}, 1, 1, kSlots, 1, nullptr);
        Action(C::Teleport, "tp.save", "Save position to slot", {"GET_ENTITY_COORDS", "GET_ENTITY_HEADING"}, [this](Ctx& c, Feature&) {
            const int idx = Find("tp.slot")->i;
            Slot& s = slots_[idx - 1];
            s.pos = A::GET_ENTITY_COORDS(c.Target(), true);
            s.heading = A::GET_ENTITY_HEADING(c.Target());
            s.used = true;
            if (s.label.empty()) s.label = "Slot " + std::to_string(idx);
            const bool saved = SaveTeleports();
            char b[180];
            std::snprintf(b, sizeof(b), "trainer: saved slot %d -> %.3f, %.3f, %.3f (heading %.1f deg)%s", idx,
                          s.pos.x, s.pos.y, s.pos.z, s.heading * kRadToDeg,
                          saved ? " [teleports.ini]" : "");
            Log(b);
        });
        Action(C::Teleport, "tp.load", "Go to slot", {"SET_ENTITY_COORDS", "SET_ENTITY_HEADING"}, [this](Ctx& c, Feature&) {
            const int idx = Find("tp.slot")->i;
            const Slot& s = slots_[idx - 1];
            if (!s.used) { Log("trainer: slot is empty"); return; }
            MoveTo(c, s.pos);
            A::SET_ENTITY_HEADING(c.Target(), s.heading);
            char b[160];
            std::snprintf(b, sizeof(b), "trainer: loaded slot %d -> %.3f, %.3f, %.3f", idx, s.pos.x, s.pos.y, s.pos.z);
            Log(b);
        });
        Action(C::Teleport, "tp.reload", "Reload teleports.ini", {}, [this](Ctx&, Feature&) {
            const int loaded = LoadTeleports();
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: reloaded %d teleport slot(s) from teleports.ini", loaded);
            Log(b);
        });
        Float(C::Teleport, "tp.x", "X", {}, 0.0f, -20000.0f, 20000.0f, 10.0f, nullptr);
        Float(C::Teleport, "tp.y", "Y", {}, 0.0f, -20000.0f, 20000.0f, 10.0f, nullptr);
        Float(C::Teleport, "tp.z", "Z", {}, 50.0f, -500.0f, 5000.0f, 5.0f, nullptr);
        Text(C::Teleport, "tp.coords_text", "Enter X, Y, Z (teleport)", {"SET_ENTITY_COORDS"}, "",
             "TELEPORT TO COORDS (X, Y, Z [, H])", "e.g. -2639.1, -4149.2, -5.3",
             [](const std::string& input) -> shvi::ui::TextValidation {
                 Vec3 p{};
                 float hd = 0.0f;
                 bool hasH = false;
                 if (!ParseCoords(input, &p, &hd, &hasH)) {
                     return {false, "Enter 3 numbers: X, Y, Z (commas or spaces)"};
                 }
                 char b[96];
                 if (hasH) std::snprintf(b, sizeof(b), "TP -> X %.2f  Y %.2f  Z %.2f  H %.0f", p.x, p.y, p.z, hd);
                 else std::snprintf(b, sizeof(b), "TP -> X %.2f  Y %.2f  Z %.2f", p.x, p.y, p.z);
                 return {true, b};
             },
             [this](Ctx& c, Feature& f) { TeleportFromString(c, f.s, "typed coords"); });
        Action(C::Teleport, "tp.paste_go", "Paste coords from clipboard & go", {"SET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   std::string clip = GetClipboardText();
                   if (clip.empty()) {
                       Log("trainer: clipboard is empty");
                       SetFreecamToast("CLIPBOARD EMPTY", 1400u);
                       return;
                   }
                   if (TeleportFromString(c, clip, "clipboard")) {
                       if (Feature* ct = Find("tp.coords_text")) ct->s = clip;
                   } else {
                       SetFreecamToast("BAD CLIPBOARD COORDS", 1500u);
                   }
               });
        Action(C::Teleport, "tp.copy_coords", "Copy current coords to clipboard", {"GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Vec3 p = ActiveViewPos(c);
                   char buf[96];
                   std::snprintf(buf, sizeof(buf), "%.2f, %.2f, %.2f", p.x, p.y, p.z);
                   const bool copied = SetClipboardText(buf);
                   char msg[144];
                   std::snprintf(msg, sizeof(msg), "trainer: coords %s%s", buf, copied ? " [copied]" : "");
                   Log(msg);
                   SetFreecamToast(copied ? "COORDS COPIED" : "COPY FAILED", 1400u);
               });
        ChoiceList(C::Teleport, "tp.bookmark", "Bookmark (bookmarks.ini)", {}, {"(no bookmarks)"}, nullptr);
        Action(C::Teleport, "tp.bookmark_go", "Go to selected bookmark", {"SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            Feature* bmChoice = Find("tp.bookmark");
            if (bookmarks_.empty() || !bmChoice || bmChoice->i < 0 || bmChoice->i >= static_cast<int>(bookmarks_.size())) {
                Log("trainer: no bookmark selected");
                SetFreecamToast("NO BOOKMARK", 1200u);
                return;
            }
            const Bookmark& bm = bookmarks_[static_cast<std::size_t>(bmChoice->i)];
            if (Feature* x = Find("tp.x")) x->f = bm.pos.x;
            if (Feature* y = Find("tp.y")) y->f = bm.pos.y;
            if (Feature* z = Find("tp.z")) z->f = bm.pos.z;
            MoveTo(c, bm.pos);
            if (bm.hasHeading && exists_("SET_ENTITY_HEADING")) {
                if (freecamWasOn_) freecamYaw_ = bm.heading;
                A::SET_ENTITY_HEADING(c.Target(), bm.heading);
            }
            if (freecamWasOn_) {
                if (bm.hasPitch) freecamPitch_ = std::clamp(bm.pitch, -1.50f, 1.50f);
                if (bm.hasFov) {
                    freecamFov_ = std::clamp(bm.fov, 15.0f, 120.0f);
                    freecamFovCustom_ = true;
                    if (Feature* fov = Find("tp.fov")) fov->f = freecamFov_;
                }
                if (freecamUsesScriptCam_ && freecamHandle_ >= 0) {
                    if (bm.hasHeading || bm.hasPitch)
                        A::SET_CAM_ROT(freecamHandle_, V(freecamPitch_, 0.0f, freecamYaw_), 2, false);
                    if (bm.hasFov)
                        A::SET_CAM_FOV(freecamHandle_, freecamFov_);
                }
            } else if (bm.hasFov) {
                freecamFov_ = std::clamp(bm.fov, 15.0f, 120.0f);
                freecamFovCustom_ = true;
                if (Feature* fov = Find("tp.fov")) fov->f = freecamFov_;
            }
            ++menuVersion_;
            char b[180];
            std::snprintf(b, sizeof(b), "trainer: bookmark '%s' -> %.2f, %.2f, %.2f", bm.name.c_str(), bm.pos.x,
                          bm.pos.y, bm.pos.z);
            Log(b);
            SetFreecamToast("BM: " + bm.name, 1500u);
        });
        Text(C::Teleport, "tp.bookmark_add", "Save current pos as bookmark", {"GET_ENTITY_COORDS"}, "",
             "SAVE BOOKMARK (NAME)", "e.g. Troposcatter_Bunker",
             [](const std::string& input) -> shvi::ui::TextValidation {
                 std::string t = TrimCopy(input);
                 if (t.empty()) return {false, "Enter a name for this bookmark"};
                 return {true, "Save as: " + t};
             },
             [this](Ctx& c, Feature& f) {
                 std::string name = TrimCopy(f.s);
                 if (name.empty()) return;
                 for (char& ch : name)
                     if (ch == '=' || ch == '\r' || ch == '\n') ch = '_';
                 Bookmark bm;
                 bm.name = name;
                 bm.pos = ActiveViewPos(c);
                 bm.heading = freecamWasOn_ ? freecamYaw_
                                            : (exists_("GET_ENTITY_HEADING") ? A::GET_ENTITY_HEADING(c.Target()) : 0.0f);
                 bm.hasHeading = true;
                 if (freecamWasOn_) {
                     bm.pitch = std::clamp(freecamPitch_, -1.50f, 1.50f);
                     bm.hasPitch = true;
                     if (freecamFovCustom_) {
                         bm.fov = std::clamp(freecamFov_, 15.0f, 120.0f);
                         bm.hasFov = true;
                     }
                 } else if (exists_("GET_GAMEPLAY_CAM_ROT")) {
                     Vec3 rot = A::GET_GAMEPLAY_CAM_ROT(2);
                     if (std::isfinite(rot.x)) {
                         bm.pitch = std::clamp(rot.x, -1.50f, 1.50f);
                         bm.hasPitch = true;
                     }
                 }
                 const bool ok = AppendBookmark(bm);
                 char b[192];
                 std::snprintf(b, sizeof(b), "trainer: bookmark '%s' (%.2f, %.2f, %.2f) -> %s", bm.name.c_str(),
                               bm.pos.x, bm.pos.y, bm.pos.z, ok ? "saved [bookmarks.ini]" : "added in memory");
                 Log(b);
                 SetFreecamToast("SAVED BOOKMARK", 1500u);
             });
        Action(C::Teleport, "tp.bookmark_reload", "Reload bookmarks.ini", {}, [this](Ctx&, Feature&) {
            const int loaded = LoadBookmarks();
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: reloaded %d bookmark(s) from bookmarks.ini", loaded);
            Log(b);
            SetFreecamToast("BOOKMARKS: " + std::to_string(loaded), 1300u);
        });
        Action(C::Teleport, "tp.go", "Go to X Y Z", {"SET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            MoveTo(c, V(Find("tp.x")->f, Find("tp.y")->f, Find("tp.z")->f));
        });
        Action(C::Teleport, "tp.fill", "Copy current position to X Y Z", {"GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            Vec3 p = A::GET_ENTITY_COORDS(c.Target(), true);
            Find("tp.x")->f = p.x; Find("tp.y")->f = p.y; Find("tp.z")->f = p.z;
        });
        Action(C::Teleport, "tp.logcoords", "Log coords (teleports.ini format)", {"GET_ENTITY_COORDS", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   const int idx = Find("tp.slot")->i;
                   Vec3 p = A::GET_ENTITY_COORDS(c.Target(), true);
                   float hDeg = A::GET_ENTITY_HEADING(c.Target()) * kRadToDeg;
                   char b[200];
                   std::snprintf(b, sizeof(b), "trainer: coords %d=%.4f,%.4f,%.4f,%.2f,Slot %d", idx, p.x, p.y, p.z,
                                 hDeg, idx);
                   Log(b);
                   Feature* fc = Find("tp.freecam");
                   if (fc && fc->on && freecamWasOn_) {
                       float fyDeg = freecamYaw_ * kRadToDeg;
                       std::snprintf(b, sizeof(b), "trainer: freecam %d=%.4f,%.4f,%.4f,%.2f,Freecam %d", idx,
                                     freecamPos_.x, freecamPos_.y, freecamPos_.z, fyDeg, idx);
                       Log(b);
                   }
               });
        Action(C::Teleport, "tp.streamed", "Go to X Y Z (engine teleport, loads the area)", {"START_PLAYER_TELEPORT", "GET_PLAYER_INDEX", "GET_ENTITY_HEADING"},
               [this](Ctx& c, Feature&) {
                   A::START_PLAYER_TELEPORT(A::GET_PLAYER_INDEX(), V(Find("tp.x")->f, Find("tp.y")->f, Find("tp.z")->f),
                                            A::GET_ENTITY_HEADING(c.ped), false, false, false, false, false, false);
               }).guess = true;  // six flags, their meaning is not known; all false
        Action(C::Teleport, "tp.streamedstop", "Cancel engine teleport", {"STOP_PLAYER_TELEPORT"}, [](Ctx&, Feature&) { A::STOP_PLAYER_TELEPORT(); });
        Float(C::Teleport, "tp.heading", "Heading (degrees)", {"SET_ENTITY_HEADING"}, 0.0f, 0.0f, 359.0f, 15.0f,
              [](Ctx& c, Feature& f) { A::SET_ENTITY_HEADING(c.Target(), f.f * kDegToRad); });  // radians on both sides: the getter is atan2 folded into [0, 2pi) (0x142084FA0), the setter wraps with pi and 2pi (0x143C27550)
        Toggle(C::Teleport, "tp.freecam", "Freecam (Xbox / F6)",
               {"FREEZE_ENTITY_POSITION", "SET_ENTITY_VISIBLE", "SET_ENTITY_COLLISION", "SET_ENTITY_INVINCIBLE",
                "SET_ENTITY_COORDS_NO_OFFSET", "SET_ENTITY_HEADING", "GET_ENTITY_COORDS", "GET_GAMEPLAY_CAM_COORD",
                "GET_GAMEPLAY_CAM_ROT", "SET_CAM_COORD", "SET_CAM_ROT", "SET_CAM_FOV", "SET_CAM_ACTIVE",
                "RENDER_SCRIPT_CAMS"},
               Hold::Frame,
               [this](Ctx& c, Feature& f) {
                   Ref t = c.Target();
                   auto finite3 = [](const Vec3& v) {
                       return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
                   };
                   constexpr float kPi = 3.14159265358979f;
                   auto wrapHeading = [](float yaw) {
                       float h = std::fmod(yaw, 2.0f * kPi);
                       if (h < 0.0f) h += 2.0f * kPi;
                       return h;
                   };
                   auto renderScriptCams = [this](bool render) {
                       if (exists_("VI_RENDER_SCRIPT_CAMS"))
                           shvi::invoke<void>(shvi::sdk::EngineHash("VI_RENDER_SCRIPT_CAMS"), render ? 1 : 0);
                       else
                           A::RENDER_SCRIPT_CAMS(render, false, 0, true, false, 0);
                   };
                   auto syncPedHeading = [&](float yaw) {
                       float dy = yaw - freecamPedYaw_;
                       while (dy > kPi) dy -= 2.0f * kPi;
                       while (dy < -kPi) dy += 2.0f * kPi;
                       if (std::fabs(dy) >= 0.12f && (c.nowMs - freecamLastHeadingSyncMs_) >= 200) {
                           freecamPedYaw_ = yaw;
                           freecamLastHeadingSyncMs_ = c.nowMs;
                           A::SET_ENTITY_HEADING(t, wrapHeading(yaw));
                       }
                   };
                   auto finishExit = [&](bool safeLanding) {
                       DisableWeaponWheel();
                       freecamWasOn_ = false;
                       freecamFovCustom_ = false;
                       freecamGlide_ = FreecamGlide{};
                       freecamLand_ = FreecamLanding{};
                       freecamHud_.active = false;
                       freecamHud_.r1Held = false;
                       freecamHud_.hasAimHit = false;
                       freecamHud_.aimDist = 0.0f;
                       freecamHud_.hasAimEntity = false;
                       freecamHud_.aimModel = 0;
                       freecamHud_.aimEntityType = 0;
                       freecamHud_.aimPos = Vec3{};
                       freecamHud_.gliding = false;
                       freecamHud_.landingPending = false;
                       Ref restore = Valid(freecamTarget_) ? freecamTarget_ : t;
                       if (finite3(freecamPos_)) {
                           A::SET_ENTITY_COORDS_NO_OFFSET(restore, freecamPos_, false, false, false,
                                                          std::numeric_limits<float>::max());
                       }
                       if (exists_("SET_ENTITY_VELOCITY"))
                           A::SET_ENTITY_VELOCITY(restore, V(0.0f, 0.0f, 0.0f));
                       A::SET_ENTITY_HEADING(restore, wrapHeading(freecamYaw_));
                       if (freecamUsesScriptCam_ && freecamHandle_ >= 0) {
                           renderScriptCams(false);
                           A::SET_CAM_ACTIVE(freecamHandle_, false);
                           if (exists_("VI_DESTROY_CAM"))
                               shvi::invoke<void>(shvi::sdk::EngineHash("VI_DESTROY_CAM"), freecamHandle_);
                       }
                       if (exists_("VI_SET_MINIMAP_VISIBLE"))
                           shvi::invoke<void>(shvi::sdk::EngineHash("VI_SET_MINIMAP_VISIBLE"), 1);
                       freecamHandle_ = -1;
                       freecamUsesScriptCam_ = false;
                       A::FREEZE_ENTITY_POSITION(restore, false);
                       Feature* inv = Find("player.invisible");
                       if (!inv || !inv->on) {
                           A::SET_ENTITY_VISIBLE(c.ped, true);
                           if (c.inVehicle) A::SET_ENTITY_VISIBLE(c.veh, true);
                       }
                       Feature* nc = Find("player.nocollision");
                       if (!nc || !nc->on) A::SET_ENTITY_COLLISION(restore, true, true, false);
                       if (safeLanding) {
                           freecamFallGuardUntilMs_ = c.nowMs + 1500u;
                       } else {
                           freecamFallGuardUntilMs_ = 0;
                           RestorePlayerProtection(c.ped);
                       }
                       if (Feature* foc = Find("tp.focus"); foc && foc->on && Usable(*foc)) {
                           foc->on = false;
                           lastHdAreaMs_ = 0;
                           A::CLEAR_FOCUS();
                           if (exists_("CLEAR_HD_AREA")) A::CLEAR_HD_AREA();
                       }
                       freecamTarget_ = Ref{};
                       freecamInitMs_ = 0;
                       freecamLastReassertMs_ = 0;
                       freecamLoggedPostInit_ = false;
                       freecamLastMaintainMs_ = 0;
                       freecamLastPedSyncMs_ = 0;
                       freecamLastHeadingSyncMs_ = 0;
                       freecamLastLogMs_ = 0;
                       freecamLastPreviewMs_ = 0;
                       freecamLastTickUs_ = 0;
                       freecamSmoothDt_ = 0.033f;
                   };
                   if (!f.on) {
                       if (freecamWasOn_) finishExit(false);
                       return;
                   }
                   if (Feature* noclip = Find("tp.noclip"); noclip && noclip->on) noclip->on = false;
                   if (!freecamWasOn_ || !Same(freecamTarget_, t)) {
                       freecamWasOn_ = true;
                       freecamTarget_ = t;
                       freecamGlide_ = FreecamGlide{};
                       freecamLand_ = FreecamLanding{};
                       freecamFallGuardUntilMs_ = 0;
                       freecamHud_ = FreecamHudState{};
                       freecamHud_.active = true;
                       freecamPedPos_ = A::GET_ENTITY_COORDS(t, true);
                       Vec3 camPos = A::GET_GAMEPLAY_CAM_COORD();
                       if (!finite3(camPos) || (camPos.x == 0.0f && camPos.y == 0.0f && camPos.z == 0.0f))
                           camPos = Add(freecamPedPos_, V(0.0f, 0.0f, 1.5f));
                       freecamPos_ = camPos;
                       Vec3 rot = A::GET_GAMEPLAY_CAM_ROT(2);
                       // GET_GAMEPLAY_CAM_ROT and SET_CAM_ROT take radians in GTA VI (0x141B4F1D0 / 0x141B3AEA0)
                       freecamPitch_ = std::isfinite(rot.x) ? std::clamp(rot.x, -1.50f, 1.50f) : 0.0f;
                       freecamYaw_ = std::isfinite(rot.z) ? rot.z : 0.0f;
                       freecamDefaultFov_ = exists_("GET_GAMEPLAY_CAM_FOV") ? std::clamp(A::GET_GAMEPLAY_CAM_FOV(), 15.0f, 120.0f) : 55.0f;
                       if (!std::isfinite(freecamDefaultFov_)) freecamDefaultFov_ = 55.0f;
                       if (Feature* fov = Find("tp.fov")) {
                           if (freecamFovCustom_) {
                               freecamFov_ = std::clamp(fov->f, 15.0f, 120.0f);
                           } else {
                               freecamFov_ = freecamDefaultFov_;
                           }
                           fov->f = freecamFov_;
                       } else {
                           freecamFov_ = freecamDefaultFov_;
                       }
                       ++menuVersion_;
                       freecamInitMs_ = c.nowMs;
                       freecamLastReassertMs_ = 0;
                       freecamLoggedPostInit_ = false;
                       freecamLastMaintainMs_ = c.nowMs;
                       freecamLastPedSyncMs_ = c.nowMs;
                       freecamLastHeadingSyncMs_ = c.nowMs;
                       freecamLastLogMs_ = c.nowMs;
                       freecamLastPreviewMs_ = 0;
                       freecamPedYaw_ = freecamYaw_;
                       freecamLastTickUs_ = 0;
                       freecamSmoothDt_ = 0.033f;

                       freecamHandle_ = -1;
                       freecamUsesScriptCam_ = false;
                       if (exists_("VI_CREATE_CAM")) {
                           freecamHandle_ = shvi::invoke<std::int32_t>(shvi::sdk::EngineHash("VI_CREATE_CAM"), 0x019286A9u);
                           if (freecamHandle_ >= 0) {
                               A::SET_CAM_COORD(freecamHandle_, freecamPos_, true);
                               A::SET_CAM_ROT(freecamHandle_, V(freecamPitch_, 0.0f, freecamYaw_), 2, true);
                               A::SET_CAM_FOV(freecamHandle_, freecamFov_);
                               A::SET_CAM_ACTIVE(freecamHandle_, true);
                               renderScriptCams(true);
                               freecamUsesScriptCam_ = true;
                           }
                       }
                       if (exists_("VI_SET_MINIMAP_VISIBLE"))
                           shvi::invoke<void>(shvi::sdk::EngineHash("VI_SET_MINIMAP_VISIBLE"), 0);

                       // Ghost the ped: frozen, invisible, collision-off (keepPhysics=true skips vtable teardown), invincible
                       A::FREEZE_ENTITY_POSITION(t, true);
                       A::SET_ENTITY_HEADING(t, wrapHeading(freecamYaw_));
                       A::SET_ENTITY_VISIBLE(c.ped, false);
                       if (c.inVehicle) A::SET_ENTITY_VISIBLE(c.veh, false);
                       A::SET_ENTITY_COLLISION(t, false, true, false);
                       A::SET_ENTITY_INVINCIBLE(c.ped, true);
                       if (exists_("SET_ENTITY_CAN_BE_DAMAGED")) A::SET_ENTITY_CAN_BE_DAMAGED(c.ped, false);
                       if (exists_("SET_PED_CAN_RAGDOLL")) A::SET_PED_CAN_RAGDOLL(c.ped, false);

                       int rendering = (freecamHandle_ >= 0 && exists_("IS_CAM_RENDERING"))
                                           ? (A::IS_CAM_RENDERING(freecamHandle_) ? 1 : 0)
                                           : -1;
                       char b[180];
                       std::snprintf(b, sizeof(b),
                                     "trainer: freecam init pos (%.2f, %.2f, %.2f) rot (%.2f, %.2f) cam=%d rendering=%d",
                                     freecamPos_.x, freecamPos_.y, freecamPos_.z, freecamPitch_, freecamYaw_,
                                     freecamHandle_, rendering);
                       Log(b);
                   } else if (c.nowMs - freecamLastMaintainMs_ >= 500) {
                       freecamLastMaintainMs_ = c.nowMs;
                       A::SET_ENTITY_VISIBLE(c.ped, false);
                       if (c.inVehicle) A::SET_ENTITY_VISIBLE(c.veh, false);
                       A::SET_ENTITY_INVINCIBLE(c.ped, true);
                       if (exists_("SET_ENTITY_CAN_BE_DAMAGED")) A::SET_ENTITY_CAN_BE_DAMAGED(c.ped, false);
                       if (exists_("SET_PED_CAN_RAGDOLL")) A::SET_PED_CAN_RAGDOLL(c.ped, false);
                   }

                   if (exists_("VI_DISABLE_FREECAM_CONTROLS"))
                       shvi::invoke<void>(shvi::sdk::EngineHash("VI_DISABLE_FREECAM_CONTROLS"),
                                          static_cast<std::int32_t>(freecamUsesScriptCam_ ? 1 : 0));

                   float rawDt = (c.dt > 0.0f && c.dt < 0.25f) ? c.dt : 0.033f;
                   if (!customClock_) {
                       using namespace std::chrono;
                       const std::int64_t nowUs =
                           duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
                       if (freecamLastTickUs_ > 0 && nowUs > freecamLastTickUs_) {
                           const float measured = static_cast<float>(nowUs - freecamLastTickUs_) * 1e-6f;
                           if (measured > 0.001f && measured < 0.25f) rawDt = measured;
                       }
                       freecamLastTickUs_ = nowUs;
                   }
                   const float clampedDt = std::clamp(rawDt, 0.008f, 0.080f);
                   // Smooth dt via EMA to eliminate anti-correlated phase-beating speed vibration
                   // when frame times oscillate (e.g. 22 ms / 70 ms at ~25 FPS), without adding stick lag.
                   freecamSmoothDt_ += 0.12f * (clampedDt - freecamSmoothDt_);
                   const float dt = freecamSmoothDt_;

                   const bool manualMove = std::fabs(freecamInput_.forward) > 0.05f ||
                                           std::fabs(freecamInput_.right) > 0.05f ||
                                           std::fabs(freecamInput_.up) > 0.05f;
                   if (manualMove) {
                       freecamGlide_.active = false;
                       freecamLand_.pending = false;
                   }

                   if (freecamUsesScriptCam_ && freecamHandle_ >= 0) {
                       const Feature* ls = Find("tp.look_speed");
                       const float lookSpeed = ls ? ls->f : 1.45f;  // rad/s (~2/3 of 2.2)
                       freecamYaw_ -= freecamInput_.lookYaw * lookSpeed * dt;
                       if (freecamYaw_ > kPi) freecamYaw_ -= 2.0f * kPi;
                       else if (freecamYaw_ < -kPi) freecamYaw_ += 2.0f * kPi;
                       freecamPitch_ = std::clamp(freecamPitch_ + freecamInput_.lookPitch * lookSpeed * dt, -1.50f, 1.50f);

                       const Vec3 aimDir = FreecamAimDir(freecamPitch_, freecamYaw_);

                       if (freecamInput_.zipRequested) {
                           freecamInput_.zipRequested = false;
                           freecamLand_.pending = false;
                           Vec3 hitPos{}, hitNorm{};
                           if (CastRay(Add(freecamPos_, Mul(aimDir, 0.5f)), Add(freecamPos_, Mul(aimDir, 650.0f)), 19, t, 4,
                                       &hitPos, &hitNorm)) {
                               Vec3 zipDest{};
                               float travel = 0.0f;
                               if (ComputeZipTarget(freecamPos_, aimDir, hitPos, hitNorm, 2.0f, &zipDest, &travel)) {
                                   freecamGlide_.active = true;
                                   freecamGlide_.start = freecamPos_;
                                   freecamGlide_.target = zipDest;
                                   freecamGlide_.elapsed = 0.0f;
                                   freecamGlide_.duration = std::clamp(0.18f + travel * 0.0005f, 0.20f, 0.38f);
                                   if (exists_("REQUEST_COLLISION_AT_COORD"))
                                       A::REQUEST_COLLISION_AT_COORD(zipDest);
                                   char toast[32], logb[160];
                                   std::snprintf(toast, sizeof(toast), "ZIP %dm", static_cast<int>(travel + 0.5f));
                                   SetFreecamToast(toast, 1200u);
                                   std::snprintf(logb, sizeof(logb),
                                                 "trainer: freecam zip -> (%.1f, %.1f, %.1f) travel=%.1fm",
                                                 zipDest.x, zipDest.y, zipDest.z, travel);
                                   Log(logb);
                               } else {
                                   SetFreecamToast("ALREADY CLOSE", 1000u);
                               }
                           } else {
                               SetFreecamToast("NO SURFACE", 1000u);
                           }
                       }

                       if (freecamGlide_.active) {
                           freecamGlide_.elapsed += dt;
                           const float u = std::clamp(freecamGlide_.elapsed / freecamGlide_.duration, 0.0f, 1.0f);
                           const float inv = 1.0f - u;
                           const float ease = 1.0f - inv * inv * inv;
                           const Vec3 span = Add(freecamGlide_.target, Mul(freecamGlide_.start, -1.0f));
                           freecamPos_ = Add(freecamGlide_.start, Mul(span, ease));
                           if (u >= 1.0f) {
                               freecamGlide_.active = false;
                               freecamPos_ = freecamGlide_.target;
                               freecamPedPos_ = freecamPos_;
                               freecamLastPedSyncMs_ = c.nowMs;
                               A::SET_ENTITY_COORDS_NO_OFFSET(t, freecamPedPos_, false, false, false,
                                                              std::numeric_limits<float>::max());
                           }
                       } else {
                           const float cy = std::cos(freecamYaw_), sy = std::sin(freecamYaw_);
                           Vec3 fwd = V(-sy, cy, 0.0f);  // horizontal only, ignores pitch
                           Vec3 rightVec = V(cy, sy, 0.0f);
                           constexpr float kBaseSpeed = 24.0f;  // m/s at 1x
                           float speed = kBaseSpeed * freecamInput_.speedMul;
                           Vec3 delta = Add(Add(Mul(fwd, freecamInput_.forward), Mul(rightVec, freecamInput_.right)),
                                            V(0.0f, 0.0f, freecamInput_.up));
                           if (delta.x != 0.0f || delta.y != 0.0f || delta.z != 0.0f) {
                               freecamPos_ = ClampWorld(Add(freecamPos_, Mul(delta, speed * dt)));
                           }
                       }

                       if (freecamInput_.landRequested) {
                           freecamInput_.landRequested = false;
                           freecamGlide_.active = false;
                           freecamLand_ = FreecamLanding{true, c.nowMs, 0u};
                       }

                       if (freecamLand_.pending &&
                           (freecamLand_.lastProbeMs == 0 || (c.nowMs - freecamLand_.lastProbeMs) >= 90u)) {
                           freecamLand_.lastProbeMs = c.nowMs;
                           if (exists_("REQUEST_COLLISION_AT_COORD")) {
                               A::REQUEST_COLLISION_AT_COORD(freecamPos_);
                               if (exists_("GET_APPROX_HEIGHT_FOR_POINT")) {
                                   const float approxZ = A::GET_APPROX_HEIGHT_FOR_POINT(freecamPos_.x, freecamPos_.y);
                                   if (std::isfinite(approxZ) && approxZ > -100.0f)
                                       A::REQUEST_COLLISION_AT_COORD(V(freecamPos_.x, freecamPos_.y, approxZ));
                               }
                           }
                           bool hasGround = false;
                           float groundZ = -1000.0f;
                           Vec3 gHit{}, gNorm{};
                           if (CastRay(V(freecamPos_.x, freecamPos_.y, freecamPos_.z + 0.4f),
                                       V(freecamPos_.x, freecamPos_.y, freecamPos_.z - 500.0f), 17, t, 4, &gHit,
                                       &gNorm) &&
                               gHit.z > -100.0f && gHit.z <= freecamPos_.z + 0.5f && gNorm.z >= 0.70f) {
                               hasGround = true;
                               groundZ = gHit.z;
                           }
                           if (exists_("GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD")) {
                               float gz = 0.0f;
                               alignas(16) Vec3 gn{};
                               if (A::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD(
                                       V(freecamPos_.x, freecamPos_.y, freecamPos_.z + 1.0f), shvi_p2u(&gz),
                                       shvi_p2u(&gn)) &&
                                   std::isfinite(gz) && gz > -100.0f && gz <= freecamPos_.z + 1.5f &&
                                   gn.z >= 0.70f && (!hasGround || gz > groundZ)) {
                                   hasGround = true;
                                   groundZ = gz;
                               }
                           }
                           if (hasGround) {
                               bool waterUnsafe = false;
                               if (exists_("GET_WATER_HEIGHT")) {
                                   float wz = -1000.0f;
                                   if (A::GET_WATER_HEIGHT(V(freecamPos_.x, freecamPos_.y, groundZ + 1.0f),
                                                           shvi_p2u(&wz)) &&
                                       std::isfinite(wz) && wz > groundZ + 0.6f) {
                                       waterUnsafe = true;
                                   }
                               }
                               if (waterUnsafe) {
                                   freecamLand_.pending = false;
                                   SetFreecamToast("UNSAFE: WATER", 1500u);
                                   Log("trainer: freecam safe landing aborted (water below)");
                               } else {
                                   auto hasHeadroom = [&](const Vec3& spot) {
                                       Vec3 o{}, on{};
                                       return !CastRay(V(spot.x, spot.y, spot.z + 0.35f),
                                                       V(spot.x, spot.y, spot.z + 1.95f), 19, t, 4, &o, &on);
                                   };
                                   auto hasWaistClearance = [&](const Vec3& spot) {
                                       Vec3 o{}, on{};
                                       if (CastRay(V(spot.x - 0.45f, spot.y, spot.z + 0.85f),
                                                   V(spot.x + 0.45f, spot.y, spot.z + 0.85f), 19, t, 4, &o, &on))
                                           return false;
                                       if (CastRay(V(spot.x, spot.y - 0.45f, spot.z + 0.85f),
                                                   V(spot.x, spot.y + 0.45f, spot.z + 0.85f), 19, t, 4, &o, &on))
                                           return false;
                                       return true;
                                   };
                                   Vec3 chosen = V(freecamPos_.x, freecamPos_.y, groundZ);
                                   bool safe = hasHeadroom(chosen) && hasWaistClearance(chosen);
                                   if (!safe && exists_("GET_SAFE_COORD_FOR_PED")) {
                                       for (std::int32_t sflags : {16, 0}) {
                                           alignas(16) Vec3 sp{};
                                           if (A::GET_SAFE_COORD_FOR_PED(chosen, true, shvi_p2u(&sp), sflags) &&
                                               finite3(sp) && sp.z > -100.0f) {
                                               const float dx = sp.x - chosen.x, dy = sp.y - chosen.y;
                                               if ((dx * dx + dy * dy) <= 64.0f && hasHeadroom(sp)) {
                                                   chosen = sp;
                                                   safe = true;
                                                   break;
                                               }
                                           }
                                       }
                                   }
                                   if (safe) {
                                       freecamPos_ = V(chosen.x, chosen.y, chosen.z + 1.05f);
                                       f.on = false;
                                       SetFreecamToast("LANDED", 1800u);
                                       char logb[160];
                                       std::snprintf(logb, sizeof(logb), "trainer: freecam landed safely at (%.2f, %.2f, %.2f)",
                                                     freecamPos_.x, freecamPos_.y, freecamPos_.z);
                                       Log(logb);
                                       finishExit(true);
                                       return;
                                   }
                                   freecamLand_.pending = false;
                                   SetFreecamToast("UNSAFE SPOT", 1500u);
                                   Log("trainer: freecam safe landing aborted (obstructed spot)");
                               }
                           } else if ((c.nowMs - freecamLand_.startMs) >= 700u) {
                               freecamLand_.pending = false;
                               SetFreecamToast("NO GROUND (USE R1+A)", 1800u);
                               Log("trainer: freecam safe landing timed out (no collision below)");
                           }
                       }

                       if (freecamInput_.r1Held && !freecamGlide_.active && !freecamLand_.pending) {
                           if (freecamLastPreviewMs_ == 0 || (c.nowMs - freecamLastPreviewMs_) >= 120u) {
                               freecamLastPreviewMs_ = c.nowMs;
                               Vec3 pHit{}, pNorm{};
                               Ref pEnt{};
                               if (CastRay(Add(freecamPos_, Mul(aimDir, 0.5f)), Add(freecamPos_, Mul(aimDir, 650.0f)),
                                           19, t, 4, &pHit, &pNorm, &pEnt)) {
                                   freecamHud_.hasAimHit = true;
                                   freecamHud_.aimDist = std::sqrt(Dist2(freecamPos_, pHit));
                                   freecamHud_.aimPos = pHit;
                                   if (Valid(pEnt)) {
                                       freecamHud_.hasAimEntity = true;
                                       freecamHud_.aimModel = exists_("GET_ENTITY_MODEL") ? ModelOf(pEnt) : 0ull;
                                       freecamHud_.aimEntityType = exists_("GET_ENTITY_TYPE") ? A::GET_ENTITY_TYPE(pEnt) : 0u;
                                   } else {
                                       freecamHud_.hasAimEntity = false;
                                       freecamHud_.aimModel = 0;
                                       freecamHud_.aimEntityType = 0;
                                   }
                               } else {
                                   freecamHud_.hasAimHit = false;
                                   freecamHud_.aimDist = 0.0f;
                                   freecamHud_.hasAimEntity = false;
                                   freecamHud_.aimModel = 0;
                                   freecamHud_.aimEntityType = 0;
                                   freecamHud_.aimPos = Vec3{};
                               }
                           }
                       } else if (!freecamInput_.r1Held) {
                           freecamHud_.hasAimHit = false;
                           freecamHud_.aimDist = 0.0f;
                           freecamHud_.hasAimEntity = false;
                           freecamHud_.aimModel = 0;
                           freecamHud_.aimEntityType = 0;
                           freecamHud_.aimPos = Vec3{};
                       }
                       freecamHud_.active = true;
                       freecamHud_.r1Held = freecamInput_.r1Held;
                       freecamHud_.gliding = freecamGlide_.active;
                       freecamHud_.landingPending = freecamLand_.pending;

                       A::SET_CAM_COORD(freecamHandle_, freecamPos_, false);
                       A::SET_CAM_ROT(freecamHandle_, V(freecamPitch_, 0.0f, freecamYaw_), 2, false);
                       if (Feature* fov = Find("tp.fov")) {
                           const float desired = std::clamp(fov->f, 15.0f, 120.0f);
                           if (std::fabs(desired - freecamFov_) > 0.01f) {
                               freecamFov_ = desired;
                               freecamFovCustom_ = true;
                               A::SET_CAM_FOV(freecamHandle_, freecamFov_);
                           }
                       }

                       if ((c.nowMs - freecamInitMs_) >= 150 && exists_("IS_CAM_RENDERING") &&
                           !A::IS_CAM_RENDERING(freecamHandle_) &&
                           (freecamLastReassertMs_ == 0 || (c.nowMs - freecamLastReassertMs_) >= 500)) {
                           freecamLastReassertMs_ = c.nowMs;
                           A::SET_CAM_ACTIVE(freecamHandle_, true);
                           renderScriptCams(true);
                           char b[128];
                           std::snprintf(b, sizeof(b), "trainer: freecam re-asserted script cam rendering (handle=%d)",
                                         freecamHandle_);
                           Log(b);
                       }

                       if (Dist2(freecamPedPos_, freecamPos_) >= 225.0f && (c.nowMs - freecamLastPedSyncMs_) >= 400) {
                           freecamPedPos_ = freecamPos_;
                           freecamLastPedSyncMs_ = c.nowMs;
                           A::SET_ENTITY_COORDS_NO_OFFSET(t, freecamPedPos_, false, false, false,
                                                          std::numeric_limits<float>::max());
                       }
                       syncPedHeading(freecamYaw_);
                       if ((!freecamLoggedPostInit_ && (c.nowMs - freecamInitMs_) >= 500) ||
                           (c.nowMs - freecamLastLogMs_) >= 5000) {
                           freecamLoggedPostInit_ = true;
                           freecamLastLogMs_ = c.nowMs;
                           int rend = exists_("IS_CAM_RENDERING") ? (A::IS_CAM_RENDERING(freecamHandle_) ? 1 : 0) : -1;
                           Vec3 finalPos = exists_("GET_FINAL_RENDERED_CAM_COORD") ? A::GET_FINAL_RENDERED_CAM_COORD()
                                                                                  : V(0.0f, 0.0f, 0.0f);
                           char b[220];
                           std::snprintf(b, sizeof(b),
                                         "trainer: freecam state rendering=%d pos=(%.1f, %.1f, %.1f) final=(%.1f, %.1f, %.1f) rot=(%.2f, %.2f) speed=%.3gx",
                                         rend, freecamPos_.x, freecamPos_.y, freecamPos_.z, finalPos.x, finalPos.y,
                                         finalPos.z, freecamPitch_, freecamYaw_, freecamInput_.speedMul);
                           Log(b);
                       }
                   } else {
                       // Fallback when scripted cam creation unavailable: horizontal gameplay cam follow
                       Vec3 rot = A::GET_GAMEPLAY_CAM_ROT(2);
                       if (!finite3(rot)) return;
                       float yaw = rot.z;
                       freecamYaw_ = yaw;
                       Vec3 fwd = V(-std::sin(yaw), std::cos(yaw), 0.0f);
                       Vec3 rightVec = V(std::cos(yaw), std::sin(yaw), 0.0f);
                       float speed = 24.0f * freecamInput_.speedMul;
                       Vec3 delta = Add(Add(Mul(fwd, freecamInput_.forward), Mul(rightVec, freecamInput_.right)),
                                        V(0.0f, 0.0f, freecamInput_.up));
                       if (delta.x != 0.0f || delta.y != 0.0f || delta.z != 0.0f) {
                           freecamPos_ = ClampWorld(Add(freecamPos_, Mul(delta, speed * dt)));
                           A::SET_ENTITY_COORDS_NO_OFFSET(t, freecamPos_, false, false, false,
                                                          std::numeric_limits<float>::max());
                           if (c.nowMs - freecamLastLogMs_ >= 5000) {
                               freecamLastLogMs_ = c.nowMs;
                               char b[128];
                               std::snprintf(b, sizeof(b), "trainer: freecam pos (%.1f, %.1f, %.1f)", freecamPos_.x,
                                             freecamPos_.y, freecamPos_.z);
                               Log(b);
                           }
                       }
                       syncPedHeading(yaw);
                   }
               })
            .checked = "2026-12-02: R1+L1 weapon-wheel suppression, crosshair aim raycast, R1+A zip, R1+B safe ground landing";
        Float(C::Teleport, "tp.look_speed", "Look speed (rad/s)", {}, 1.45f, 0.4f, 3.0f, 0.15f, nullptr);
        Float(C::Teleport, "tp.fov", "Freecam FOV (deg)", {"SET_CAM_FOV"}, 55.0f, 15.0f, 120.0f, 2.5f, nullptr);
        Action(C::Teleport, "tp.fov_reset", "Reset freecam FOV", {"SET_CAM_FOV"}, [this](Ctx&, Feature&) {
            const float resetFov = freecamWasOn_
                ? freecamDefaultFov_
                : (exists_("GET_GAMEPLAY_CAM_FOV") ? std::clamp(A::GET_GAMEPLAY_CAM_FOV(), 15.0f, 120.0f) : 55.0f);
            freecamFov_ = std::isfinite(resetFov) ? resetFov : 55.0f;
            freecamFovCustom_ = false;
            if (Feature* fov = Find("tp.fov")) fov->f = freecamFov_;
            if (freecamWasOn_ && freecamUsesScriptCam_ && freecamHandle_ >= 0)
                A::SET_CAM_FOV(freecamHandle_, freecamFov_);
            ++menuVersion_;
            char msg[64];
            std::snprintf(msg, sizeof(msg), "FOV %.1f", freecamFov_);
            SetFreecamToast(msg, 1200u);
        });
        Toggle(C::Teleport, "tp.freeze_clock", "Freeze clock", {"PAUSE_CLOCK"}, Hold::None,
               [this](Ctx&, Feature& f) {
                   if (Feature* t = Find("time.pause")) t->on = f.on;
                   A::PAUSE_CLOCK(f.on, false);
                   ++menuVersion_;
               });
        Toggle(C::Teleport, "tp.pause_world", "Pause world", {"SET_GAME_PAUSED"}, Hold::None,
               [this](Ctx&, Feature& f) {
                   if (Feature* w = Find("world.pause")) w->on = f.on;
                   A::SET_GAME_PAUSED(f.on);
                   ++menuVersion_;
               });

        Toggle(C::Teleport, "tp.focus", "Freecam streaming focus", {"SET_FOCUS_POS_AND_VEL", "CLEAR_FOCUS", "GET_ENTITY_COORDS"},
               Hold::Frame, [this](Ctx& c, Feature& f) {
                   if (f.on) {
                       Vec3 pos = ActiveViewPos(c);
                       A::SET_FOCUS_POS_AND_VEL(pos, V(0.0f, 0.0f, 0.0f));
                       if (exists_("SET_HD_AREA") && (lastHdAreaMs_ == 0 || (c.nowMs - lastHdAreaMs_) >= 250u)) {
                           lastHdAreaMs_ = c.nowMs;
                           A::SET_HD_AREA(pos, 75.0f);
                       }
                   } else {
                       lastHdAreaMs_ = 0;
                       A::CLEAR_FOCUS();
                       if (exists_("CLEAR_HD_AREA")) A::CLEAR_HD_AREA();
                   }
               });
        Action(C::Teleport, "tp.loadsphere", "Force load area sphere (80 m)", {"NEW_LOAD_SCENE_START_SPHERE", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   Vec3 pos = ActiveViewPos(c);
                   bool ok = A::NEW_LOAD_SCENE_START_SPHERE(pos, 80.0f, 0);
                   char b[160];
                   std::snprintf(b, sizeof(b), "trainer: load sphere at (%.1f, %.1f, %.1f) r=80 -> %s", pos.x, pos.y, pos.z,
                                 ok ? "started" : "returned false");
                   Log(b);
                   SetFreecamToast("LOAD SPHERE 80m", 1500u);
               });
        Action(C::Teleport, "tp.loadspherestop", "Stop load area sphere", {"NEW_LOAD_SCENE_STOP"}, [this](Ctx&, Feature&) {
            A::NEW_LOAD_SCENE_STOP();
            Log("trainer: load sphere stopped");
            SetFreecamToast("LOAD SPHERE OFF", 1200u);
        });
        Float(C::Teleport, "tp.light_range", "Light range (m)", {}, 45.0f, 5.0f, 200.0f, 5.0f, nullptr);
        Float(C::Teleport, "tp.light_intensity", "Light intensity", {}, 6.0f, 0.5f, 30.0f, 0.5f, nullptr);
        Toggle(C::Teleport, "tp.light", "Camera light (bunkers / sea)", {"DRAW_LIGHT_WITH_RANGE", "GET_ENTITY_COORDS"},
               Hold::Frame, [this](Ctx& c, Feature& f) {
                   if (!f.on) return;
                   Vec3 pos = freecamWasOn_ ? freecamPos_ : Add(A::GET_ENTITY_COORDS(c.Target(), true), V(0.0f, 0.0f, 1.2f));
                   const Feature* rf = Find("tp.light_range");
                   const Feature* inf = Find("tp.light_intensity");
                   A::DRAW_LIGHT_WITH_RANGE(pos, 255, 248, 235, rf ? rf->f : 45.0f, inf ? inf->f : 6.0f);
               });

        Toggle(C::Teleport, "tp.noclip", "No-clip (walk direction, frozen)", {"FREEZE_ENTITY_POSITION", "SET_ENTITY_COORDS", "GET_ENTITY_COORDS", "GET_GAMEPLAY_CAM_ROT"},
               Hold::Frame, [this](Ctx& c, Feature& f) {
                   Ref t = c.Target();
                   A::FREEZE_ENTITY_POSITION(t, f.on);
                   if (!f.on) return;
                   // glide along the camera direction at `tp.step` metres per second
                   Vec3 rot = A::GET_GAMEPLAY_CAM_ROT(2);
                   float yaw = rot.z * 0.0174532925f, pitch = rot.x * 0.0174532925f;
                   Vec3 dir = V(-std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), std::sin(pitch));
                   MoveTo(c, Add(A::GET_ENTITY_COORDS(t, true), Mul(dir, Find("tp.step")->f * c.dt * noclipInput_)));
               })
            .guess = true;  // camera rotation order 2 and the Euler convention are GTA V's

        // ============================================================ TIME
        Int(C::Time, "time.hour", "Hour", {"SET_CLOCK_TIME", "GET_CLOCK_MINUTES"}, 12, 0, 23, 1,
            [](Ctx&, Feature& f) { A::SET_CLOCK_TIME(f.i, A::GET_CLOCK_MINUTES(), 0, false); });
        Int(C::Time, "time.minute", "Minute", {"SET_CLOCK_TIME", "GET_CLOCK_HOURS"}, 0, 0, 59, 5,
            [](Ctx&, Feature& f) { A::SET_CLOCK_TIME(A::GET_CLOCK_HOURS(), f.i, 0, false); });
        Action(C::Time, "time.plus1", "Forward one hour", {"ADD_TO_CLOCK_TIME"}, [](Ctx&, Feature&) { A::ADD_TO_CLOCK_TIME(1, 0, 0); });
        Action(C::Time, "time.minus1", "Back one hour", {"SET_CLOCK_TIME", "GET_CLOCK_HOURS", "GET_CLOCK_MINUTES"}, [](Ctx&, Feature&) {
            A::SET_CLOCK_TIME((A::GET_CLOCK_HOURS() + 23) % 24, A::GET_CLOCK_MINUTES(), 0, false);
        });
        ChoiceList(C::Time, "time.preset", "Preset", {"SET_CLOCK_TIME"}, {"Dawn 06:00", "Morning 09:00", "Noon 12:00", "Afternoon 16:00", "Dusk 19:30", "Midnight 00:00"},
                   [](Ctx&, Feature& f) {
                       static const int hm[][2] = {{6, 0}, {9, 0}, {12, 0}, {16, 0}, {19, 30}, {0, 0}};
                       A::SET_CLOCK_TIME(hm[f.i][0], hm[f.i][1], 0, false);
                   });
        Toggle(C::Time, "time.pause", "Freeze clock", {"PAUSE_CLOCK"}, Hold::Interval,
               [this](Ctx&, Feature& f) {
                   if (Feature* q = Find("tp.freeze_clock")) q->on = f.on;
                   A::PAUSE_CLOCK(f.on, false);
               });
        Float(C::Time, "time.scale", "Game speed", {"SET_TIME_SCALE"}, 1.0f, 0.05f, 1.0f, 0.05f,
              [](Ctx&, Feature& f) { A::SET_TIME_SCALE(f.f); });
        Toggle(C::Time, "time.holdscale", "Hold game speed", {"SET_TIME_SCALE"}, Hold::Frame, [this](Ctx&, Feature& f) {
            A::SET_TIME_SCALE(f.on ? Find("time.scale")->f : 1.0f);
        });
        Toggle(C::Time, "time.sync", "Follow system clock", {"SET_CLOCK_TIME"}, Hold::Interval, [](Ctx&, Feature& f) {
            if (!f.on) return;
            std::time_t t = std::time(nullptr);
            std::tm lt{};
#if defined(_WIN32)
            localtime_s(&lt, &t);
#else
            localtime_r(&t, &lt);
#endif
            A::SET_CLOCK_TIME(lt.tm_hour, lt.tm_min, lt.tm_sec, false);
        });

        // ============================================================ WEATHER
        Choice(C::Weather, "weather.type", "Weather", {"SET_WEATHER_TYPE"}, kWeatherTypes, [](Ctx&, Feature& f) {
            // (hash, bool, bool, bool, transition seconds, bool, bool). (h, 1, 1, 0, 0, 0, 1) is the form scripts use most
            // (34 of 55 literal call sites); the earlier (1, 0, 1, 0, 0, 0) had no readable effect in game (run 33).
            std::uint32_t h = HashAt(kWeatherTypes, f.i);
            if (h) A::SET_WEATHER_TYPE(h, true, true, false, 0.0f, false, true);
        }).checked = "2026-11-26: each type gives its own weather read-back (SUNNY 0x57F53C65, OVERCAST 0x5EBC0DF0, FOG 0x9033FF87)";
        // The getter reports a different hash than the one set (above): it names the weather the game resolves to.
        Toggle(C::Weather, "weather.hold", "Hold selected weather", {"SET_WEATHER_TYPE"}, Hold::Interval, [this](Ctx&, Feature& f) {
            std::uint32_t h = HashAt(kWeatherTypes, Find("weather.type")->i);
            if (f.on && h) A::SET_WEATHER_TYPE(h, true, true, false, 0.0f, false, true);
        }).checked = "2026-11-26: same call as Weather, re-applied";
        Action(C::Weather, "weather.random", "Random weather", {"SET_RANDOM_WEATHER_TYPE"}, [](Ctx&, Feature&) { A::SET_RANDOM_WEATHER_TYPE(false, false); });
        Action(C::Weather, "weather.clear", "Clear weather override", {"CLEAR_OVERRIDE_WEATHER", "CLEAR_WEATHER_TYPE_PERSIST"}, [](Ctx&, Feature&) {
            A::CLEAR_OVERRIDE_WEATHER();
            A::CLEAR_WEATHER_TYPE_PERSIST();
        });
        Float(C::Weather, "weather.rain", "Rain level", {"SET_RAIN"}, 0.0f, 0.0f, 1.0f, 0.1f, [](Ctx&, Feature& f) { A::SET_RAIN(f.f); }).guess = true;  // no readable effect in game: GET_RAIN_LEVEL stayed 0 for 36 s (runs 33, 52)
        Float(C::Weather, "weather.wind", "Wind speed", {"SET_WIND_SPEED"}, 0.0f, 0.0f, 12.0f, 0.5f, [](Ctx&, Feature& f) { A::SET_WIND_SPEED(f.f); }).guess = true;  // no readable effect in game: GET_WIND_SPEED kept its own slow drift (runs 33, 52)
        Float(C::Weather, "weather.winddir", "Wind direction", {"SET_WIND_DIRECTION"}, 0.0f, 0.0f, 6.28f, 0.2f, [](Ctx&, Feature& f) { A::SET_WIND_DIRECTION(f.f); });

        // ============================================================ WORLD
        Float(C::World, "world.traffic", "Traffic density", {}, 1.0f, 0.0f, 3.0f, 0.1f, nullptr);
        Toggle(C::World, "world.holdtraffic", "Apply traffic density",
               {"SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME"},
               Hold::Frame, [this](Ctx&, Feature& f) {
                   if (!f.on) return;
                   float d = Find("world.traffic")->f;
                   A::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
                   A::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
                   A::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(d);
               });
        Float(C::World, "world.peds", "Pedestrian density", {}, 1.0f, 0.0f, 3.0f, 0.1f, nullptr);
        Toggle(C::World, "world.holdpeds", "Apply pedestrian density",
               {"SET_PED_DENSITY_MULTIPLIER_THIS_FRAME", "SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME"}, Hold::Frame,
               [this](Ctx&, Feature& f) {
                   if (!f.on) return;
                   float d = Find("world.peds")->f;
                   A::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME(d);
                   A::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME(d);
               });
        Toggle(C::World, "world.flee", "Everyone flees from player", {"SET_ALL_RANDOM_PEDS_FLEE_THIS_FRAME"}, Hold::Frame,
               [](Ctx& c, Feature& f) {
                   if (f.on) A::SET_ALL_RANDOM_PEDS_FLEE_THIS_FRAME(c.ped);
               });
        Toggle(C::World, "world.holdambient", "Apply pedestrian density to ambient peds too", {"_SET_AMBIENT_PED_DENSITY_MULTIPLIER_THIS_FRAME"}, Hold::Frame,
               [this](Ctx&, Feature& f) {
                   if (f.on) A::_SET_AMBIENT_PED_DENSITY_MULTIPLIER_THIS_FRAME(Find("world.peds")->f);
               });
        Float(C::World, "world.radius", "Radius (m)", {}, 30.0f, 5.0f, 300.0f, 5.0f, nullptr);
        Action(C::World, "world.cleararea", "Clear area", {"CLEAR_AREA", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            // The last argument is a bit mask of what to clear (0x145A9A300 hands it to the query): 0 clears nothing
            // (runs 33, 52). 0x0B5C0583 is the mask shipped scripts pass most often (44 of 150 literal call sites).
            A::CLEAR_AREA(A::GET_ENTITY_COORDS(c.ped, true), Find("world.radius")->f, 0x0B5C0583);
        });  // confirmed in game with this mask (run 54: 4 vehicles within 80 m -> 0); what each bit clears is not known
        Action(C::World, "world.killpeds", "Kill nearby pedestrians", {"SET_ENTITY_HEALTH", "GET_ENTITY_COORDS"}, [this, none](Ctx& c, Feature&) {
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) A::SET_ENTITY_HEALTH(p, 0, none, false, false);
        });
        // Deleting takes the address of a 16-byte reference and clears it (0x144AB70F0). The player's own
        // vehicle was not removed in run 55; these work on the entities around the player instead.
        Action(C::World, "world.deletevehicles", "Delete nearby vehicles", {"DELETE_VEHICLE", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   int n = 0;
                   for (Ref v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)) {
                       A::SET_ENTITY_AS_MISSION_ENTITY(v, true, true);
                       A::DELETE_VEHICLE(shvi_p2u(&v));
                       ++n;
                   }
                   char b[80];
                   std::snprintf(b, sizeof(b), "trainer: asked to delete %d vehicles", n);
                   Log(b);
               }).guess = true;  // no effect in game (run 56: 4 asked, 4 still there); the engine's delete may want a script that owns the entity
        { Feature& df = Action(C::World, "world.deletepeds", "Delete nearby pedestrians", {"DELETE_PED", "SET_ENTITY_AS_MISSION_ENTITY", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   int n = 0;
                   for (Ref p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) {
                       A::SET_ENTITY_AS_MISSION_ENTITY(p, true, true);
                       A::DELETE_PED(shvi_p2u(&p));
                       ++n;
                   }
                   char b[80];
                   std::snprintf(b, sizeof(b), "trainer: asked to delete %d pedestrians", n);
                   Log(b);
               });
          df.blocked = "faulted 56 times on 92 pedestrians and then crashed the game (run 56)"; }
        Action(C::World, "world.freezepeds", "Stop nearby pedestrians", {"CLEAR_PED_TASKS_IMMEDIATELY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (const Ref& p : Nearby(c, SHVI_ENTITY_PED, Find("world.radius")->f, true)) A::CLEAR_PED_TASKS_IMMEDIATELY(p, false, false);
        });
        Action(C::World, "world.explodevehicles", "Explode nearby vehicles", {"EXPLODE_VEHICLE", "GET_ENTITY_COORDS"}, [this, none](Ctx& c, Feature&) {
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)) A::EXPLODE_VEHICLE(v, true, false, none);
        });
        Action(C::World, "world.repairvehicles", "Repair nearby vehicles", {"SET_VEHICLE_FIXED", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, false)) A::SET_VEHICLE_FIXED(v);
        });
        Action(C::World, "world.launchvehicles", "Launch nearby vehicles", {"SET_ENTITY_VELOCITY", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            for (const Ref& v : Nearby(c, SHVI_ENTITY_VEHICLE, Find("world.radius")->f, true)) A::SET_ENTITY_VELOCITY(v, V(0, 0, 25.0f));
        });
        Int(C::World, "world.explosiontype", "Explosion type", {}, 0, 0, 80, 1, nullptr);
        Action(C::World, "world.explosion", "Explosion ahead", {"ADD_EXPLOSION", "GET_ENTITY_COORDS", "GET_ENTITY_FORWARD_VECTOR"},
               [this](Ctx& c, Feature&) {
                   Vec3 p = Add(A::GET_ENTITY_COORDS(c.ped, true), Mul(A::GET_ENTITY_FORWARD_VECTOR(c.ped), 12.0f));
                   A::ADD_EXPLOSION(p, Find("world.explosiontype")->i, 1.0f, true, false, 1.0f);
               });
        ChoiceList(C::World, "world.gravity", "Gravity level", {"SET_GRAVITY_LEVEL"}, {"Normal", "Low", "Very low", "None"},
                   [](Ctx&, Feature& f) { A::SET_GRAVITY_LEVEL(f.i); });
        Toggle(C::World, "world.pause", "Pause game", {"SET_GAME_PAUSED"}, Hold::None,
               [this](Ctx&, Feature& f) {
                   if (Feature* q = Find("tp.pause_world")) q->on = f.on;
                   A::SET_GAME_PAUSED(f.on);
                   ++menuVersion_;
               });

        Action(C::World, "world.stopfires", "Put out fires nearby", {"STOP_FIRE_IN_RANGE", "GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            A::STOP_FIRE_IN_RANGE(A::GET_ENTITY_COORDS(c.ped, true), Find("world.radius")->f);
        });
        Toggle(C::World, "world.nocops", "No random police", {"SET_CREATE_RANDOM_COPS"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_CREATE_RANDOM_COPS(!f.on); });
        Toggle(C::World, "world.notrains", "No random trains", {"SET_RANDOM_TRAINS"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_RANDOM_TRAINS(!f.on); });
        Toggle(C::World, "world.noboats", "No random boats", {"SET_RANDOM_BOATS"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_RANDOM_BOATS(!f.on); });
        Toggle(C::World, "world.calmwater", "Calm ocean waves", {"SET_CALMED_WAVE_HEIGHT_SCALER"}, Hold::Interval,
               [](Ctx&, Feature& f) { A::SET_CALMED_WAVE_HEIGHT_SCALER(f.on ? 0.0f : 1.0f); })
            .guess = true;  // inferred-medium native: gated experimental until validated in-game
        Float(C::World, "world.waterstrength", "Water wave strength", {"WATER_OVERRIDE_SET_STRENGTH"},
              1.0f, 0.0f, 3.0f, 0.1f, [](Ctx&, Feature& f) { A::WATER_OVERRIDE_SET_STRENGTH(f.f); })
            .guess = true;  // inferred-medium native: gated experimental until validated in-game

        // ============================================================ INTERIORS
        Action(C::Interiors, "int.info", "Inspect current interior",
               {"GET_INTERIOR_AT_COORDS", "IS_VALID_INTERIOR", "IS_INTERIOR_READY",
                "GET_INTERIOR_LOCATION_AND_NAMEHASH", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   const Vec3 pos = ActiveViewPos(c);
                   const std::int32_t rawPrim =
                       exists_("GET_INTERIOR_FROM_PRIMARY_VIEW") ? A::GET_INTERIOR_FROM_PRIMARY_VIEW() : 0;
                   const std::int32_t rawCoords = A::GET_INTERIOR_AT_COORDS(pos);
                   const std::int32_t rawColl =
                       exists_("GET_INTERIOR_FROM_COLLISION") ? A::GET_INTERIOR_FROM_COLLISION(pos) : 0;
                   const std::int32_t rawEnt =
                       exists_("GET_INTERIOR_FROM_ENTITY") ? A::GET_INTERIOR_FROM_ENTITY(c.ped) : 0;
                   char probe[220];
                   std::snprintf(
                       probe, sizeof(probe),
                       "trainer: interior probe pos=(%.1f,%.1f,%.1f) primary=%d atCoords=%d fromColl=%d fromEnt=%d pinned=%d",
                       pos.x, pos.y, pos.z, rawPrim, rawCoords, rawColl, rawEnt, pinnedInterior_);
                   Log(probe);

                   const std::int32_t id = ResolveCurrentInterior(c, true);
                   if (id == 0) {
                       Log("trainer: no active interior at current view/position");
                       SetFreecamToast("NO INTERIOR (0)", 1400u);
                       return;
                   }
                   const bool ready = A::IS_INTERIOR_READY(id);
                   alignas(16) Vec3 orig{};
                   alignas(8) std::uint32_t nameHash = 0;
                   A::GET_INTERIOR_LOCATION_AND_NAMEHASH(id, shvi_p2u(&orig), shvi_p2u(&nameHash));
                   const std::uint32_t roomKey = exists_("GET_ROOM_KEY_FROM_ENTITY") ? A::GET_ROOM_KEY_FROM_ENTITY(c.Target()) : 0u;
                   char b[220], toast[48];
                   std::snprintf(b, sizeof(b),
                                 "trainer: interior %d ready=%d nameHash=0x%08X origin=(%.2f, %.2f, %.2f) room=0x%08X",
                                 id, ready ? 1 : 0, nameHash, orig.x, orig.y, orig.z, roomKey);
                   Log(b);
                   std::snprintf(toast, sizeof(toast), "INT %d  0x%08X", id, nameHash);
                   SetFreecamToast(toast, 1800u);
               });
        Action(C::Interiors, "int.pin", "Pin current interior in memory",
               {"GET_INTERIOR_AT_COORDS", "IS_VALID_INTERIOR", "PIN_INTERIOR_IN_MEMORY", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   std::int32_t id = ResolveCurrentInterior(c, false);
                   if (id == 0 && pinnedInterior_ != 0 && A::IS_VALID_INTERIOR(pinnedInterior_)) {
                       id = pinnedInterior_;
                   }
                   if (id == 0) {
                       Log("trainer: no valid interior to pin");
                       SetFreecamToast("NO INTERIOR", 1200u);
                       return;
                   }
                   A::PIN_INTERIOR_IN_MEMORY(id);
                   pinnedInterior_ = id;
                   char b[128];
                   std::snprintf(b, sizeof(b), "trainer: pinned interior %d in memory", id);
                   Log(b);
                   SetFreecamToast("PINNED INT " + std::to_string(id), 1500u);
               });
        Action(C::Interiors, "int.unpin", "Unpin interior", {"UNPIN_INTERIOR", "IS_VALID_INTERIOR", "GET_INTERIOR_AT_COORDS", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   std::int32_t id = pinnedInterior_ != 0 ? pinnedInterior_ : ResolveCurrentInterior(c, false);
                   if (id == 0 || !A::IS_VALID_INTERIOR(id)) {
                       pinnedInterior_ = 0;
                       Log("trainer: no pinned interior to unpin");
                       SetFreecamToast("NONE PINNED", 1200u);
                       return;
                   }
                   A::UNPIN_INTERIOR(id);
                   if (id == pinnedInterior_) pinnedInterior_ = 0;
                   char b[96];
                   std::snprintf(b, sizeof(b), "trainer: unpinned interior %d", id);
                   Log(b);
                   SetFreecamToast("UNPINNED INT " + std::to_string(id), 1400u);
               });
        Text(C::Interiors, "int.type_key", "Interior type (64-bit 0xHASH)", {}, "",
             "INTERIOR TYPE KEY (64-BIT 0xHEX)", "e.g. 0x6AFCA55267D0977A (int_ufo_1)",
             [](const std::string& input) -> shvi::ui::TextValidation {
                 std::uint64_t h = 0;
                 bool hex = false;
                 if (!ParseNameOrHash64(input, &h, &hex) || h == 0) {
                     return {false, "Enter 64-bit 0xHEX key or name"};
                 }
                 char b[96];
                 if (hex) std::snprintf(b, sizeof(b), "Key64: 0x%016llX", static_cast<unsigned long long>(h));
                 else std::snprintf(b, sizeof(b), "MM3-64: 0x%016llX", static_cast<unsigned long long>(h));
                 return {true, b};
             },
             [this](Ctx&, Feature& f) {
                 std::uint64_t h = 0;
                 if (ParseNameOrHash64(f.s, &h) && h != 0) {
                     char b[140];
                     std::snprintf(b, sizeof(b), "trainer: interior type key '%s' (0x%llX)", f.s.c_str(),
                                   static_cast<unsigned long long>(h));
                     Log(b);
                 }
             });
        Action(C::Interiors, "int.find_type", "Find & pin interior by type",
               {"GET_INTERIOR_AT_COORDS_WITH_TYPE", "IS_VALID_INTERIOR", "PIN_INTERIOR_IN_MEMORY", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   std::uint64_t key = 0;
                   Feature* tf = Find("int.type_key");
                   if (!tf || !ParseNameOrHash64(tf->s, &key) || key == 0) {
                       Log("trainer: enter a 64-bit interior type key first");
                       SetFreecamToast("SET TYPE KEY FIRST", 1300u);
                       return;
                   }
                   const Vec3 pos = ActiveViewPos(c);
                   const std::int32_t id = A::GET_INTERIOR_AT_COORDS_WITH_TYPE(pos, key);
                   const bool valid = (id != 0) && A::IS_VALID_INTERIOR(id);
                   char b[200];
                   std::snprintf(b, sizeof(b),
                                 "trainer: GET_INTERIOR_AT_COORDS_WITH_TYPE(%.1f,%.1f,%.1f, 0x%016llX) -> id=%d valid=%d",
                                 pos.x, pos.y, pos.z, static_cast<unsigned long long>(key), id, valid ? 1 : 0);
                   Log(b);
                   if (!valid) {
                       SetFreecamToast("TYPE NOT FOUND", 1400u);
                       return;
                   }
                   A::PIN_INTERIOR_IN_MEMORY(id);
                   pinnedInterior_ = id;
                   if (exists_("IS_INTERIOR_READY")) {
                       std::snprintf(b, sizeof(b), "trainer: pinned interior %d by type (ready=%d)", id,
                                     A::IS_INTERIOR_READY(id) ? 1 : 0);
                   } else {
                       std::snprintf(b, sizeof(b), "trainer: pinned interior %d by type", id);
                   }
                   Log(b);
                   SetFreecamToast("PINNED INT " + std::to_string(id), 1600u);
               });
        Text(C::Interiors, "int.es_name", "Entity set (name or 0xHASH)", {}, "",
             "ENTITY SET NAME OR 0xHASH", "e.g. bunker_props or 0x1234ABCD",
             [](const std::string& input) -> shvi::ui::TextValidation {
                 std::uint32_t h = 0;
                 bool hex = false;
                 if (!ParseNameOrHash32(input, &h, &hex)) return {false, "Enter entity set name or 0xHEX hash"};
                 char b[96];
                 std::snprintf(b, sizeof(b), hex ? "Hex32: 0x%08X" : "JOAAT32: 0x%08X", h);
                 return {true, b};
             },
             [this](Ctx&, Feature& f) {
                 std::uint32_t h = 0;
                 if (ParseNameOrHash32(f.s, &h)) {
                     char b[128];
                     std::snprintf(b, sizeof(b), "trainer: entity set set to '%s' (0x%08X)", f.s.c_str(), h);
                     Log(b);
                 }
             });
        Action(C::Interiors, "int.es_activate", "Activate entity set",
               {"GET_INTERIOR_AT_COORDS", "IS_VALID_INTERIOR", "ACTIVATE_INTERIOR_ENTITY_SET", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   std::uint32_t h = 0;
                   Feature* nameFeat = Find("int.es_name");
                   if (!nameFeat || !ParseNameOrHash32(nameFeat->s, &h)) {
                       Log("trainer: enter an entity set name/hash first");
                       SetFreecamToast("SET NAME FIRST", 1300u);
                       return;
                   }
                   const std::int32_t id = ResolveCurrentInterior(c);
                   if (id == 0) {
                       Log("trainer: no valid interior at current view");
                       SetFreecamToast("NO INTERIOR", 1300u);
                       return;
                   }
                   A::ACTIVATE_INTERIOR_ENTITY_SET(id, static_cast<std::int32_t>(h), 0, true);
                   const int active = exists_("IS_INTERIOR_ENTITY_SET_ACTIVE")
                       ? (A::IS_INTERIOR_ENTITY_SET_ACTIVE(id, static_cast<std::int32_t>(h)) ? 1 : 0)
                       : -1;
                   char b[160], toast[48];
                   std::snprintf(b, sizeof(b), "trainer: ACTIVATE_INTERIOR_ENTITY_SET(int=%d, 0x%08X) active=%d", id, h, active);
                   Log(b);
                   std::snprintf(toast, sizeof(toast), "ES ON 0x%08X", h);
                   SetFreecamToast(toast, 1500u);
               });
        Action(C::Interiors, "int.es_deactivate", "Deactivate entity set",
               {"GET_INTERIOR_AT_COORDS", "IS_VALID_INTERIOR", "DEACTIVATE_INTERIOR_ENTITY_SET", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   std::uint32_t h = 0;
                   Feature* nameFeat = Find("int.es_name");
                   if (!nameFeat || !ParseNameOrHash32(nameFeat->s, &h)) {
                       SetFreecamToast("SET NAME FIRST", 1300u);
                       return;
                   }
                   const std::int32_t id = ResolveCurrentInterior(c);
                   if (id == 0) {
                       SetFreecamToast("NO INTERIOR", 1300u);
                       return;
                   }
                   A::DEACTIVATE_INTERIOR_ENTITY_SET(id, static_cast<std::int32_t>(h), true);
                   char b[140], toast[48];
                   std::snprintf(b, sizeof(b), "trainer: DEACTIVATE_INTERIOR_ENTITY_SET(int=%d, 0x%08X)", id, h);
                   Log(b);
                   std::snprintf(toast, sizeof(toast), "ES OFF 0x%08X", h);
                   SetFreecamToast(toast, 1500u);
               });
        Action(C::Interiors, "int.es_check", "Check entity set active",
               {"GET_INTERIOR_AT_COORDS", "IS_VALID_INTERIOR", "IS_INTERIOR_ENTITY_SET_ACTIVE", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   std::uint32_t h = 0;
                   Feature* nameFeat = Find("int.es_name");
                   if (!nameFeat || !ParseNameOrHash32(nameFeat->s, &h)) {
                       SetFreecamToast("SET NAME FIRST", 1300u);
                       return;
                   }
                   const std::int32_t id = ResolveCurrentInterior(c);
                   if (id == 0) {
                       SetFreecamToast("NO INTERIOR", 1300u);
                       return;
                   }
                   const bool on = A::IS_INTERIOR_ENTITY_SET_ACTIVE(id, static_cast<std::int32_t>(h));
                   char b[140];
                   std::snprintf(b, sizeof(b), "trainer: entity set 0x%08X in interior %d -> %s", h, id, on ? "ACTIVE" : "inactive");
                   Log(b);
                   SetFreecamToast(on ? "ES ACTIVE" : "ES INACTIVE", 1500u);
               });
        Text(C::Interiors, "int.room_name", "Room key (name or 0xHASH)", {}, "",
             "ROOM NAME OR 0xHASH", "e.g. main_room or 0xAABBCCDD",
             [](const std::string& input) -> shvi::ui::TextValidation {
                 std::uint32_t h = 0;
                 bool hex = false;
                 if (!ParseNameOrHash32(input, &h, &hex)) return {false, "Enter room name or 0xHEX hash"};
                 char b[96];
                 std::snprintf(b, sizeof(b), "Room hash: 0x%08X", h);
                 return {true, b};
             },
             [](Ctx&, Feature&) {});
        Action(C::Interiors, "int.room_force", "Force entity into room",
               {"GET_INTERIOR_AT_COORDS", "IS_VALID_INTERIOR", "FORCE_ROOM_FOR_ENTITY", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   std::uint32_t h = 0;
                   Feature* rf = Find("int.room_name");
                   if (!rf || !ParseNameOrHash32(rf->s, &h)) {
                       SetFreecamToast("SET ROOM FIRST", 1300u);
                       return;
                   }
                   const std::int32_t id = ResolveCurrentInterior(c);
                   if (id == 0) {
                       SetFreecamToast("NO INTERIOR", 1300u);
                       return;
                   }
                   A::FORCE_ROOM_FOR_ENTITY(c.Target(), id, h);
                   char b[128];
                   std::snprintf(b, sizeof(b), "trainer: FORCE_ROOM_FOR_ENTITY(int=%d, room=0x%08X)", id, h);
                   Log(b);
                   SetFreecamToast("ROOM FORCED", 1400u);
               });
        Action(C::Interiors, "int.room_clear", "Clear forced room", {"CLEAR_ROOM_FOR_ENTITY"}, [this](Ctx& c, Feature&) {
            A::CLEAR_ROOM_FOR_ENTITY(c.Target());
            Log("trainer: CLEAR_ROOM_FOR_ENTITY");
            SetFreecamToast("ROOM CLEARED", 1300u);
        });
        Action(C::Interiors, "int.retain", "Retain entity in interior",
               {"IS_VALID_INTERIOR", "RETAIN_ENTITY_IN_INTERIOR", "GET_ENTITY_COORDS"},
               [this](Ctx& c, Feature&) {
                   const std::int32_t id = ResolveCurrentInterior(c, true);
                   if (id == 0) {
                       SetFreecamToast("NO INTERIOR", 1300u);
                       return;
                   }
                   A::RETAIN_ENTITY_IN_INTERIOR(c.Target(), id);
                   char b[128];
                   std::snprintf(b, sizeof(b), "trainer: RETAIN_ENTITY_IN_INTERIOR(int=%d)", id);
                   Log(b);
                   SetFreecamToast("RETAINED INT " + std::to_string(id), 1400u);
               });

        ChoiceList(C::Interiors, "int.ipl_list", "IPL list (shvi\\ipls.txt)", {}, {"(list is empty)"},
                   [this](Ctx&, Feature& f) {
                       if (iplEntries_.empty() || f.i < 0 || f.i >= static_cast<int>(iplEntries_.size())) return;
                       const IplEntry& entry = iplEntries_[static_cast<std::size_t>(f.i)];
                       if (Feature* name = Find("int.ipl_name")) {
                           name->s = entry.target;
                           ++menuVersion_;
                       }
                       char b[160];
                       std::snprintf(b, sizeof(b), "trainer: selected IPL '%s' (%s)", entry.label.c_str(),
                                     entry.target.c_str());
                       Log(b);
                   });
        Text(C::Interiors, "int.ipl_name", "IPL name or 0xHASH", {}, "",
             "IPL / WORLD STATE (NAME OR 0xHASH)", "e.g. ma_mar02_bkr2b or 0xHASH",
             [](const std::string& input) -> shvi::ui::TextValidation {
                 std::uint64_t h = 0;
                 bool hex = false;
                 if (!ParseNameOrHash64(input, &h, &hex)) return {false, "Enter IPL name or 0xHEX hash"};
                 char b[96];
                 if (hex) std::snprintf(b, sizeof(b), "Hex: 0x%llX", static_cast<unsigned long long>(h));
                 else std::snprintf(b, sizeof(b), "MM3-64: 0x%016llX", static_cast<unsigned long long>(h));
                 return {true, b};
             },
             [this](Ctx&, Feature& f) {
                 std::uint64_t h = 0;
                 if (ParseNameOrHash64(f.s, &h)) {
                     char b[140];
                     std::snprintf(b, sizeof(b), "trainer: IPL target '%s' (0x%llX)", f.s.c_str(),
                                   static_cast<unsigned long long>(h));
                     Log(b);
                 }
             });
        Action(C::Interiors, "int.ipl_check", "Check if IPL is active", {"IS_IPL_ACTIVE_HASH"},
               [this](Ctx&, Feature&) {
                   std::uint64_t cell = 0;
                   if (!BuildIplCell(&cell)) {
                       SetFreecamToast("SET IPL FIRST", 1300u);
                       return;
                   }
                   const bool active = shvi::invoke<bool>(shvi::sdk::EngineHash("IS_IPL_ACTIVE_HASH"), cell);
                   char b[160];
                   std::snprintf(b, sizeof(b), "trainer: IS_IPL_ACTIVE_HASH(0x%llX) -> %s",
                                 static_cast<unsigned long long>(cell), active ? "ACTIVE" : "inactive");
                   Log(b);
                   SetFreecamToast(active ? "IPL ACTIVE" : "IPL INACTIVE", 1500u);
               });
        Action(C::Interiors, "int.ipl_request", "Request IPL", {"REQUEST_IPL_HASH"},
               [this](Ctx&, Feature&) {
                   std::string label;
                   std::uint64_t cell = 0;
                   if (!BuildIplCell(&cell, &label)) {
                       SetFreecamToast("SET IPL FIRST", 1300u);
                       return;
                   }
                   shvi::invoke<void>(shvi::sdk::EngineHash("REQUEST_IPL_HASH"), cell);
                   lastRequestedIplCell_ = cell;
                   lastRequestedIplLabel_ = label;
                   char b[160];
                   std::snprintf(b, sizeof(b), "trainer: REQUEST_IPL_HASH(0x%llX) '%s'",
                                 static_cast<unsigned long long>(cell), label.c_str());
                   Log(b);
                   SetFreecamToast("IPL REQUESTED", 1500u);
               });
        Action(C::Interiors, "int.ipl_remove", "Remove IPL", {"REMOVE_IPL"},
               [this](Ctx&, Feature&) {
                   std::string label;
                   std::uint64_t cell = 0;
                   if (!BuildIplCell(&cell, &label)) {
                       if (lastRequestedIplCell_ != 0) {
                           cell = lastRequestedIplCell_;
                           label = lastRequestedIplLabel_;
                       } else {
                           SetFreecamToast("SET IPL FIRST", 1300u);
                           return;
                       }
                   }
                   shvi::invoke<void>(shvi::sdk::EngineHash("REMOVE_IPL"), cell);
                   if (cell == lastRequestedIplCell_) {
                       lastRequestedIplCell_ = 0;
                       lastRequestedIplLabel_.clear();
                   }
                   char b[160];
                   std::snprintf(b, sizeof(b), "trainer: REMOVE_IPL(0x%llX) '%s'",
                                 static_cast<unsigned long long>(cell), label.c_str());
                   Log(b);
                   SetFreecamToast("IPL REMOVED", 1500u);
               });
        Action(C::Interiors, "int.ipl_reload", "Reload ipls.txt", {}, [this](Ctx&, Feature&) {
            const int loaded = LoadIplList();
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: reloaded %d IPL entry(s) from ipls.txt", loaded);
            Log(b);
            SetFreecamToast("IPLS: " + std::to_string(loaded), 1300u);
        });

        // ============================================================ MISC
        Float(C::Misc, "misc.camshake", "Camera shake", {"SET_GAMEPLAY_CAM_SHAKE_AMPLITUDE"}, 0.0f, 0.0f, 5.0f, 0.25f,
              [](Ctx&, Feature& f) { A::SET_GAMEPLAY_CAM_SHAKE_AMPLITUDE(f.f); });
        Action(C::Misc, "misc.stopshake", "Stop camera shake", {"STOP_GAMEPLAY_CAM_SHAKING"},
               [](Ctx&, Feature&) { A::STOP_GAMEPLAY_CAM_SHAKING(true); });
        Action(C::Misc, "misc.clearfx", "Clear screen effects", {"ANIMPOSTFX_STOP_ALL", "CLEAR_TIMECYCLE_MODIFIER"}, [](Ctx&, Feature&) {
            A::ANIMPOSTFX_STOP_ALL();
            A::CLEAR_TIMECYCLE_MODIFIER();
        });
        Float(C::Misc, "misc.tcstrength", "Colour filter strength", {"SET_TIMECYCLE_MODIFIER_STRENGTH"}, 1.0f, 0.0f, 2.0f, 0.1f,
              [](Ctx&, Feature& f) { A::SET_TIMECYCLE_MODIFIER_STRENGTH(f.f); });
        Action(C::Misc, "misc.radionext", "Next radio station", {"SKIP_RADIO_FORWARD"}, [](Ctx&, Feature&) { A::SKIP_RADIO_FORWARD(); });
        Action(C::Misc, "misc.logpos", "Log position", {"GET_ENTITY_COORDS", "GET_ENTITY_HEADING"}, [](Ctx& c, Feature&) {
            Vec3 p = A::GET_ENTITY_COORDS(c.Target(), true);
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: position %.3f, %.3f, %.3f heading %.1f deg", p.x, p.y, p.z, A::GET_ENTITY_HEADING(c.Target()) * kRadToDeg);
            Log(b);
        });
        Action(C::Misc, "misc.logmodel", "Log model of player and vehicle", {"GET_ENTITY_MODEL"}, [](Ctx& c, Feature&) {
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: ped model 0x%llX, vehicle model 0x%llX (64-bit keys: use these in trainer_models.txt)",
                          static_cast<unsigned long long>(ModelOf(c.ped)), static_cast<unsigned long long>(c.inVehicle ? ModelOf(c.veh) : 0));
            Log(b);
        });
        Action(C::Misc, "misc.character", "Log current character", {"VI_GET_PLAYER_CHARACTER_HASH", "GET_PLAYER_INDEX"}, [](Ctx&, Feature&) {
            std::uint32_t h = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(A::GET_PLAYER_INDEX()));
            const char* who = h == HashName32("jason") ? "jason" : h == HashName32("lucia") ? "lucia" : "other";
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: playing as %s (0x%08X)", who, h);
            Log(b);
        });
        Action(C::Misc, "misc.inspectaim", "Log aimed surface / entity",
               {"START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE", "GET_SHAPE_TEST_RESULT", "GET_GAMEPLAY_CAM_COORD",
                "GET_GAMEPLAY_CAM_ROT"},
               [this](Ctx& c, Feature&) {
                   Vec3 origin{}, dir{};
                   if (freecamWasOn_) {
                       origin = freecamPos_;
                       dir = FreecamAimDir(freecamPitch_, freecamYaw_);
                   } else {
                       origin = A::GET_GAMEPLAY_CAM_COORD();
                       Vec3 rot = A::GET_GAMEPLAY_CAM_ROT(2);
                       dir = FreecamAimDir(rot.x, rot.z);
                   }
                   Vec3 hit{}, norm{};
                   Ref ent{};
                   if (!CastRay(Add(origin, Mul(dir, 0.5f)), Add(origin, Mul(dir, 650.0f)), 19, c.Target(), 4, &hit,
                                &norm, &ent)) {
                       Log("trainer: aim inspect: no surface hit within 650 m");
                       SetFreecamToast("NO AIM HIT", 1200u);
                       return;
                   }
                   const float dist = std::sqrt(Dist2(origin, hit));
                   char b[256], toast[48];
                   if (Valid(ent)) {
                       const ModelKey mdl = exists_("GET_ENTITY_MODEL") ? ModelOf(ent) : 0ull;
                       const std::uint32_t etype = exists_("GET_ENTITY_TYPE") ? A::GET_ENTITY_TYPE(ent) : 0u;
                       const char* tname = EntityTypeName(etype);
                       std::snprintf(b, sizeof(b),
                                     "trainer: aim %s ref=%llX:%llX model=0x%llX at (%.2f, %.2f, %.2f) dist=%.1fm",
                                     tname, static_cast<unsigned long long>(ent.lo),
                                     static_cast<unsigned long long>(ent.hi), static_cast<unsigned long long>(mdl),
                                     hit.x, hit.y, hit.z, dist);
                       std::snprintf(toast, sizeof(toast), "%s 0x%llX", tname, static_cast<unsigned long long>(mdl));
                   } else {
                       std::snprintf(b, sizeof(b), "trainer: aim surface at (%.2f, %.2f, %.2f) dist=%.1fm", hit.x,
                                     hit.y, hit.z, dist);
                       std::snprintf(toast, sizeof(toast), "HIT %.0fm", dist);
                   }
                   Log(b);
                   SetFreecamToast(toast, 1800u);
               });
        // Read-only: logs what the getters return, each only if its native is bound. For checking names in a run.
        Action(C::Misc, "misc.probe", "Log a read-only probe of the player", {"GET_ENTITY_COORDS"}, [this](Ctx& c, Feature&) {
            auto has = [this](const char* n) { return exists_(n); };
            char b[256];
            Vec3 p = A::GET_ENTITY_COORDS(c.ped, true);
            std::snprintf(b, sizeof(b), "trainer: probe pos %.2f %.2f %.2f", p.x, p.y, p.z);
            Log(b);
            if (has("GET_ENTITY_HEALTH") && has("GET_ENTITY_MAX_HEALTH")) {
                std::snprintf(b, sizeof(b), "trainer: probe health %d / %d", A::GET_ENTITY_HEALTH(c.ped), A::GET_ENTITY_MAX_HEALTH(c.ped, false));
                Log(b);
            }
            if (has("VI_GET_SECONDARY_PLAYER_PED")) {
                Ref o = A::VI_GET_SECONDARY_PLAYER_PED();
                if (!Valid(o)) Log("trainer: probe second character: none");
                else {
                    Vec3 q = A::GET_ENTITY_COORDS(o, false);
                    std::snprintf(b, sizeof(b), "trainer: probe second character: %s the player ped, model 0x%08X, at %.1f %.1f %.1f",
                                  (o.lo == c.ped.lo && o.hi == c.ped.hi) ? "IS" : "is NOT", has("GET_ENTITY_MODEL") ? A::GET_ENTITY_MODEL(o) : 0, q.x, q.y, q.z);
                    Log(b);
                }
            }
            if (has("VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT") && has("IS_SPECIAL_ABILITY_ACTIVE") && has("IS_SPECIAL_ABILITY_ENABLED")) {
                std::snprintf(b, sizeof(b), "trainer: probe ability 0: amount %.3f enabled %d active %d | ability 1: amount %.3f enabled %d active %d",
                              A::VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT(c.ped, 0), A::IS_SPECIAL_ABILITY_ENABLED(c.ped, 0) ? 1 : 0,
                              A::IS_SPECIAL_ABILITY_ACTIVE(c.ped, 0) ? 1 : 0, A::VI_GET_PLAYER_SPECIAL_ABILITY_AMOUNT(c.ped, 1),
                              A::IS_SPECIAL_ABILITY_ENABLED(c.ped, 1) ? 1 : 0, A::IS_SPECIAL_ABILITY_ACTIVE(c.ped, 1) ? 1 : 0);
                Log(b);
            }
            if (has("VI_GET_PLAYER_CHARACTER_HASH")) {
                std::snprintf(b, sizeof(b), "trainer: probe player character 0x%08X, player model 0x%08X", A::VI_GET_PLAYER_CHARACTER_HASH(0),
                              has("GET_ENTITY_MODEL") ? A::GET_ENTITY_MODEL(c.ped) : 0);
                Log(b);
            }
            if (has("GET_PLAYER_WANTED_LEVEL")) {
                std::snprintf(b, sizeof(b), "trainer: probe wanted level %d", A::GET_PLAYER_WANTED_LEVEL(c.ped));
                Log(b);
            }
            if (has("GET_CLOCK_HOURS") && has("GET_CLOCK_MINUTES")) {
                std::snprintf(b, sizeof(b), "trainer: probe clock %02d:%02d", A::GET_CLOCK_HOURS(), A::GET_CLOCK_MINUTES());
                Log(b);
            }
            if (has("GET_ENTITY_HEADING") && has("GET_ENTITY_SPEED")) {
                float hd = A::GET_ENTITY_HEADING(c.ped);
                std::snprintf(b, sizeof(b), "trainer: probe heading %.3f rad (%.1f deg) speed %.2f", hd, hd * kRadToDeg, A::GET_ENTITY_SPEED(c.ped));
                Log(b);
            }
            if (has("GET_ENTITY_FORWARD_VECTOR")) {
                Vec3 f = A::GET_ENTITY_FORWARD_VECTOR(c.ped);
                std::snprintf(b, sizeof(b), "trainer: probe forward %.3f %.3f %.3f (length %.3f)", f.x, f.y, f.z, std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z));
                Log(b);
            }
            if (has("GET_ENTITY_MODEL")) {
                std::snprintf(b, sizeof(b), "trainer: probe ped model 0x%08X", A::GET_ENTITY_MODEL(c.ped));
                Log(b);
            }
            if (has("GET_PLAYER_INDEX")) {
                int idx = A::GET_PLAYER_INDEX();
                std::snprintf(b, sizeof(b), "trainer: probe player index %d", idx);
                Log(b);
                if (has("VI_GET_PLAYER_CHARACTER_HASH")) {
                    std::uint32_t h = static_cast<std::uint32_t>(A::VI_GET_PLAYER_CHARACTER_HASH(idx));
                    std::snprintf(b, sizeof(b), "trainer: probe character 0x%08X (%s)", h, h == HashName32("jason") ? "jason" : h == HashName32("lucia") ? "lucia" : "other");
                    Log(b);
                }
                if (has("GET_PLAYER_PED")) {
                    Ref pp = A::GET_PLAYER_PED(idx);
                    std::snprintf(b, sizeof(b), "trainer: probe GET_PLAYER_PED(index) %s PLAYER_PED_ID()", Same(pp, c.ped) ? "==" : "!=");
                    Log(b);
                }
            }
            if (has("VI_GET_PED_VITAL") && has("VI_GET_PED_VITAL_MAX"))
                for (int i = 0; i < kVitals; ++i) {
                    std::snprintf(b, sizeof(b), "trainer: probe vital %d = %.1f / %.1f", i, A::VI_GET_PED_VITAL(c.ped, i), A::VI_GET_PED_VITAL_MAX(c.ped, i));
                    Log(b);
                }
            if (has("IS_PED_IN_ANY_VEHICLE") && has("IS_PED_ON_FOOT") && has("IS_ENTITY_DEAD")) {
                std::snprintf(b, sizeof(b), "trainer: probe in vehicle %d, on foot %d, dead %d", A::IS_PED_IN_ANY_VEHICLE(c.ped, false, false, true) ? 1 : 0,
                              A::IS_PED_ON_FOOT(c.ped) ? 1 : 0, A::IS_ENTITY_DEAD(c.ped) ? 1 : 0);
                Log(b);
            }
            if (c.inVehicle && has("GET_ENTITY_SPEED")) {
                Vec3 vp = A::GET_ENTITY_COORDS(c.veh, false);
                std::snprintf(b, sizeof(b), "trainer: probe vehicle model 0x%08X at %.1f %.1f %.1f speed %.2f, engine %.0f body %.0f tank %.0f",
                              has("GET_ENTITY_MODEL") ? A::GET_ENTITY_MODEL(c.veh) : 0, vp.x, vp.y, vp.z, A::GET_ENTITY_SPEED(c.veh),
                              has("GET_VEHICLE_ENGINE_HEALTH") ? A::GET_VEHICLE_ENGINE_HEALTH(c.veh) : -1.0f,
                              has("GET_VEHICLE_BODY_HEALTH") ? A::GET_VEHICLE_BODY_HEALTH(c.veh) : -1.0f,
                              has("GET_VEHICLE_PETROL_TANK_HEALTH") ? A::GET_VEHICLE_PETROL_TANK_HEALTH(c.veh) : -1.0f);
                Log(b);
                if (has("GET_VEHICLE_DOOR_LOCK_STATUS") && has("IS_ENTITY_VISIBLE") && has("IS_ENTITY_DEAD")) {
                    std::snprintf(b, sizeof(b), "trainer: probe vehicle state lock %d visible %d dead %d", A::GET_VEHICLE_DOOR_LOCK_STATUS(c.veh),
                                  A::IS_ENTITY_VISIBLE(c.veh) ? 1 : 0, A::IS_ENTITY_DEAD(c.veh) ? 1 : 0);
                    Log(b);
                }
            } else {
                auto near = Nearby(c, SHVI_ENTITY_VEHICLE, 80.0f, true);
                auto nearPeds = Nearby(c, SHVI_ENTITY_PED, 80.0f, true);
                std::snprintf(b, sizeof(b), "trainer: probe not in a vehicle; %zu vehicles and %zu peds within 80 m", near.size(), nearPeds.size());
                Log(b);
            }
            if (has("IS_ENTITY_VISIBLE") && has("GET_ENTITY_ALPHA") && has("GET_ENTITY_COLLISION_DISABLED") && has("GET_ENTITY_CAN_BE_DAMAGED") &&
                has("GET_PED_ACCURACY")) {
                std::snprintf(b, sizeof(b), "trainer: probe state visible %d alpha %d collision-off %d can-be-damaged %d accuracy %d on-fire %d",
                              A::IS_ENTITY_VISIBLE(c.ped) ? 1 : 0, A::GET_ENTITY_ALPHA(c.ped), A::GET_ENTITY_COLLISION_DISABLED(c.ped) ? 1 : 0,
                              A::GET_ENTITY_CAN_BE_DAMAGED(c.ped) ? 1 : 0, A::GET_PED_ACCURACY(c.ped),
                              has("IS_ENTITY_ON_FIRE") && A::IS_ENTITY_ON_FIRE(c.ped) ? 1 : 0);
                Log(b);
            }
            if (has("GET_RAIN_LEVEL") && has("GET_WIND_SPEED") && has("GET_CLOCK_MINUTES") && has("GET_NEXT_WEATHER_TYPE_HASH_NAME") &&
                has("GET_PREV_WEATHER_TYPE_HASH_NAME")) {
                std::snprintf(b, sizeof(b), "trainer: probe world rain %.2f wind %.2f minutes %d weather prev 0x%08X next 0x%08X snow %.2f",
                              A::GET_RAIN_LEVEL(), A::GET_WIND_SPEED(), A::GET_CLOCK_MINUTES(), A::GET_PREV_WEATHER_TYPE_HASH_NAME(),
                              A::GET_NEXT_WEATHER_TYPE_HASH_NAME(), has("GET_SNOW_LEVEL") ? A::GET_SNOW_LEVEL() : -1.0f);
                Log(b);
            }
            if (has("GET_BEST_PED_WEAPON") && has("HAS_PED_GOT_WEAPON") && has("IS_PED_ARMED")) {
                int have = 0;
                std::uint32_t first = 0;
                for (const HashName& w : kWeapons)
                    if (A::HAS_PED_GOT_WEAPON(c.ped, w.hash, 0, false)) {
                        if (!have) first = w.hash;
                        ++have;
                    }
                std::snprintf(b, sizeof(b), "trainer: probe weapons best 0x%08X, has %d of %zu listed (first 0x%08X), armed %d",
                              A::GET_BEST_PED_WEAPON(c.ped, false, true), have, std::size(kWeapons), first, A::IS_PED_ARMED(c.ped, 7) ? 1 : 0);
                Log(b);
            }
            if (has("GET_GAMEPLAY_CAM_COORD") && has("GET_GAMEPLAY_CAM_FOV")) {
                Vec3 cam = A::GET_GAMEPLAY_CAM_COORD();
                std::snprintf(b, sizeof(b), "trainer: probe camera %.2f %.2f %.2f fov %.1f", cam.x, cam.y, cam.z, A::GET_GAMEPLAY_CAM_FOV());
                Log(b);
            }
            if (has("GET_FRAME_COUNT") && has("GET_GAME_TIMER") && has("GET_FRAME_TIME")) {
                std::snprintf(b, sizeof(b), "trainer: probe frame %d, game timer %d ms, frame time %.4f s", A::GET_FRAME_COUNT(), A::GET_GAME_TIMER(), A::GET_FRAME_TIME());
                Log(b);
            }
            if (has("IS_WAYPOINT_ACTIVE") && has("GET_MAX_WANTED_LEVEL") && has("IS_SCREEN_FADED_IN")) {
                std::snprintf(b, sizeof(b), "trainer: probe waypoint %d, max wanted %d, screen faded in %d", A::IS_WAYPOINT_ACTIVE() ? 1 : 0, A::GET_MAX_WANTED_LEVEL(),
                              A::IS_SCREEN_FADED_IN() ? 1 : 0);
                Log(b);
            }
            if (has("_GET_PED_STAMINA") && has("_GET_PED_MAX_STAMINA")) {
                std::snprintf(b, sizeof(b), "trainer: probe stamina %.1f / %.1f", A::_GET_PED_STAMINA(c.ped), A::_GET_PED_MAX_STAMINA(c.ped));
                Log(b);
            }
            // Read-backs for the experimental features (what each one should change).
            if (has("GET_WANTED_SCORE")) {
                std::snprintf(b, sizeof(b), "trainer: probe wanted score %d", A::GET_WANTED_SCORE(c.ped));
                Log(b);
            }
            if (has("_GET_CURRENT_PED_WEAPON_AMMO_TYPE") && has("GET_PED_AMMO_BY_TYPE")) {
                std::uint32_t at = A::_GET_CURRENT_PED_WEAPON_AMMO_TYPE(c.ped, Ref{});
                std::snprintf(b, sizeof(b), "trainer: probe current ammo type 0x%08X: %d rounds", at, at ? A::GET_PED_AMMO_BY_TYPE(c.ped, at) : -1);
                Log(b);
                int shown = 0;
                for (const HashName& a : kAmmoTypes) {
                    if (!a.hash || shown >= 6) continue;
                    int n = A::GET_PED_AMMO_BY_TYPE(c.ped, a.hash);
                    if (n <= 0) continue;
                    ++shown;
                    std::snprintf(b, sizeof(b), "trainer: probe ammo %s (0x%08X) %d", a.name, a.hash, n);
                    Log(b);
                }
            }
            if (has("IS_PLAYER_TELEPORT_ACTIVE") && has("IS_ENTITY_IN_WATER") && has("GET_ENTITY_HEIGHT_ABOVE_GROUND")) {
                std::snprintf(b, sizeof(b), "trainer: probe teleport active %d, in water %d, height above ground %.2f", A::IS_PLAYER_TELEPORT_ACTIVE() ? 1 : 0,
                              A::IS_ENTITY_IN_WATER(c.ped) ? 1 : 0, A::GET_ENTITY_HEIGHT_ABOVE_GROUND(c.ped, true));
                Log(b);
            }
            if (c.inVehicle && has("IS_VEHICLE_TYRE_BURST") && has("IS_VEHICLE_ALARM_ACTIVATED")) {
                int burst = 0;
                for (int w = 0; w < 8; ++w) burst += A::IS_VEHICLE_TYRE_BURST(c.veh, w, false) ? 1 : 0;
                std::snprintf(b, sizeof(b), "trainer: probe vehicle tyres burst %d, alarm %d, tyres can burst %d", burst, A::IS_VEHICLE_ALARM_ACTIVATED(c.veh) ? 1 : 0,
                              has("GET_VEHICLE_TYRES_CAN_BURST") && A::GET_VEHICLE_TYRES_CAN_BURST(c.veh) ? 1 : 0);
                Log(b);
            }
        });
        Action(C::Misc, "misc.counts", "Log entity counts", {}, [](Ctx&, Feature&) {
            char b[128];
            std::snprintf(b, sizeof(b), "trainer: %d peds, %d vehicles, %d objects", shvi::world_get_all(SHVI_ENTITY_PED, nullptr, 0),
                          shvi::world_get_all(SHVI_ENTITY_VEHICLE, nullptr, 0), shvi::world_get_all(SHVI_ENTITY_OBJECT, nullptr, 0));
            Log(b);
        });
    }

    // Adds the 64-bit model key of every vehicle within 150 m that is not listed yet, to the menu list
    // and to shvi	rainer_models.txt when SetModelFile was called. Names cannot be used: they only give
    // the low half of the key.
    void CollectVehicleModels(const Ctx& c) {
        Feature* m = Find("spawn.model");
        if (models_.empty()) m->options.clear();
        int added = 0;
        for (Ref v : Nearby(c, SHVI_ENTITY_VEHICLE, 150.0f, false)) {
            ModelKey key = ModelOf(v);
            if (!key || std::find(models_.begin(), models_.end(), key) != models_.end()) continue;
            char e[24];
            std::snprintf(e, sizeof(e), "0x%016llX", static_cast<unsigned long long>(key));
            models_.push_back(key);
            m->options.emplace_back(e);
            if (!modelFile_.empty())
                if (std::FILE* f = std::fopen(modelFile_.c_str(), "a")) { std::fprintf(f, "%s\n", e); std::fclose(f); }
            ++added;
        }
        if (m->options.empty()) m->options.emplace_back("(list is empty)");
        if (m->i < 0 || m->i >= static_cast<int>(m->options.size())) m->i = 0;
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: %d new vehicle model(s) listed, %zu in total", added, models_.size());
        Log(b);
    }
    std::string modelFile_;
    std::string teleportFile_;
    std::string bookmarkFile_;
    std::string iplFile_;
    std::string configFile_;
    std::uint64_t lastRequestedIplCell_ = 0;
    std::string lastRequestedIplLabel_;

    static std::string TrimCopy(std::string_view sv) {
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n'))
            sv.remove_prefix(1);
        while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n'))
            sv.remove_suffix(1);
        return std::string(sv);
    }

    bool TeleportFromString(Ctx& c, std::string_view input, const char* source) {
        Vec3 pos{};
        float hDeg = 0.0f;
        bool hasH = false;
        if (!ParseCoords(input, &pos, &hDeg, &hasH)) {
            char b[160];
            std::snprintf(b, sizeof(b), "trainer: %s: invalid coords", source);
            Log(b);
            return false;
        }
        if (Feature* x = Find("tp.x")) x->f = pos.x;
        if (Feature* y = Find("tp.y")) y->f = pos.y;
        if (Feature* z = Find("tp.z")) z->f = pos.z;
        MoveTo(c, pos);
        if (hasH && exists_("SET_ENTITY_HEADING")) {
            float rad = hDeg * kDegToRad;
            if (freecamWasOn_) freecamYaw_ = rad;
            A::SET_ENTITY_HEADING(c.Target(), rad);
        }
        char b[160], toast[48];
        std::snprintf(b, sizeof(b), "trainer: %s -> %.2f, %.2f, %.2f", source, pos.x, pos.y, pos.z);
        Log(b);
        std::snprintf(toast, sizeof(toast), "TP %.0f, %.0f, %.0f", pos.x, pos.y, pos.z);
        SetFreecamToast(toast, 1500u);
        return true;
    }

public:
    static bool ParseCoords(std::string_view input, Vec3* outPos, float* outHeadingDeg = nullptr,
                            bool* hasHeading = nullptr) {
        float vals[4] = {};
        int count = 0;
        std::size_t i = 0;
        const std::size_t n = input.size();
        auto isSep = [](char ch) {
            return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == ',' || ch == ';' || ch == ':' ||
                   ch == '=' || ch == '(' || ch == ')' || ch == '[' || ch == ']';
        };
        while (i < n) {
            while (i < n && isSep(input[i])) ++i;
            if (i >= n) break;
            const char ch = input[i];
            if ((ch == 'x' || ch == 'X' || ch == 'y' || ch == 'Y' || ch == 'z' || ch == 'Z' || ch == 'h' || ch == 'H') &&
                (i + 1 >= n || input[i + 1] == ':' || input[i + 1] == '=' || isSep(input[i + 1]))) {
                ++i;
                continue;
            }
            const bool startsNum = (ch >= '0' && ch <= '9') || ch == '-' || ch == '+' || ch == '.';
            if (!startsNum) return false;
            std::string tail(input.substr(i));
            char* end = nullptr;
            double v = std::strtod(tail.c_str(), &end);
            if (!end || end == tail.c_str() || !std::isfinite(v)) return false;
            if (count >= 4) return false;
            vals[count++] = static_cast<float>(v);
            i += static_cast<std::size_t>(end - tail.c_str());
        }
        if (count < 3) return false;
        if (std::fabs(vals[0]) > 25000.0f || std::fabs(vals[1]) > 25000.0f || vals[2] < -1000.0f || vals[2] > 10000.0f)
            return false;
        if (outPos) *outPos = V(vals[0], vals[1], vals[2]);
        if (hasHeading) *hasHeading = (count == 4);
        if (outHeadingDeg) *outHeadingDeg = (count == 4) ? vals[3] : 0.0f;
        return true;
    }
    static bool ParseNameOrHash32(std::string_view input, std::uint32_t* outHash, bool* wasHex = nullptr) {
        std::string s = TrimCopy(input);
        if (s.empty()) return false;
        if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            std::uint64_t h64 = 0;
            bool hex = false;
            if (!ParseNameOrHash64(s, &h64, &hex) || !hex || h64 > 0xFFFFFFFFull) return false;
            if (outHash) *outHash = static_cast<std::uint32_t>(h64);
            if (wasHex) *wasHex = true;
            return true;
        }
        if (outHash) *outHash = HashName32(s);
        if (wasHex) *wasHex = false;
        return true;
    }
    static bool ParseNameOrHash64(std::string_view input, std::uint64_t* outHash, bool* wasHex = nullptr) {
        std::string s = TrimCopy(input);
        if (s.empty()) return false;
        if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            if (s.size() > 18) return false;
            for (std::size_t k = 2; k < s.size(); ++k) {
                char c = s[k];
                bool isHex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
                if (!isHex) return false;
            }
            if (outHash) *outHash = std::strtoull(s.c_str() + 2, nullptr, 16);
            if (wasHex) *wasHex = true;
            return true;
        }
        if (outHash) *outHash = HashName64(s);
        if (wasHex) *wasHex = false;
        return true;
    }

    void SetConfigFile(std::string path) {
        configFile_ = std::move(path);
        LoadConfig();
    }
    bool LoadConfig() {
        if (configFile_.empty()) return false;
        std::FILE* fp = std::fopen(configFile_.c_str(), "r");
        if (!fp) {
            if (std::FILE* out = std::fopen(configFile_.c_str(), "w")) {
                std::fprintf(
                    out,
                    "# SHVI Trainer default settings\n"
                    "# Edit these values to change the defaults loaded on startup.\n"
                    "# Changing options in the in-game menu only affects the current session.\n"
                    "show_status=%d\n"
                    "allow_experimental=%d\n"
                    "freecam_look_speed=%.2f\n"
                    "reapply_ms=%d\n",
                    settings.showStatus ? 1 : 0,
                    settings.allowExperimental ? 1 : 0,
                    Find("tp.look_speed") ? Find("tp.look_speed")->f : 1.45f,
                    settings.reapplyMs);
                std::fclose(out);
                Log("trainer: created default trainer.ini");
            }
            Refresh();
            return true;
        }

        auto lowerAscii = [](std::string s) {
            for (char& ch : s) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            }
            return s;
        };
        auto parseBool = [&](const std::string& v, bool* out) -> bool {
            const std::string l = lowerAscii(TrimCopy(v));
            if (l == "1" || l == "true" || l == "on" || l == "yes") { *out = true; return true; }
            if (l == "0" || l == "false" || l == "off" || l == "no") { *out = false; return true; }
            return false;
        };

        char line[512];
        while (std::fgets(line, sizeof(line), fp)) {
            std::string_view sv(line);
            const std::size_t hashPos = sv.find('#');
            const std::size_t semiPos = sv.find(';');
            const std::size_t cut = std::min(hashPos, semiPos);
            if (cut != std::string_view::npos) sv = sv.substr(0, cut);
            std::string trimmed = TrimCopy(sv);
            if (trimmed.empty()) continue;
            const std::size_t eq = trimmed.find('=');
            if (eq == std::string::npos || eq == 0) continue;
            const std::string key = lowerAscii(TrimCopy(std::string_view(trimmed).substr(0, eq)));
            const std::string val = TrimCopy(std::string_view(trimmed).substr(eq + 1));
            if (val.empty()) continue;

            if (key == "show_status") {
                bool b = settings.showStatus;
                if (parseBool(val, &b)) settings.showStatus = b;
            } else if (key == "allow_experimental") {
                bool b = settings.allowExperimental;
                if (parseBool(val, &b)) settings.allowExperimental = b;
            } else if (key == "freecam_look_speed") {
                char* end = nullptr;
                const double d = std::strtod(val.c_str(), &end);
                if (end && end != val.c_str() && std::isfinite(d)) {
                    if (Feature* ls = Find("tp.look_speed")) {
                        ls->f = std::clamp(static_cast<float>(d), ls->fmin, ls->fmax);
                    }
                }
            } else if (key == "reapply_ms") {
                char* end = nullptr;
                const long v = std::strtol(val.c_str(), &end, 10);
                if (end && end != val.c_str()) {
                    settings.reapplyMs = static_cast<int>(std::clamp(v, 100l, 5000l));
                }
            }
        }
        std::fclose(fp);
        Refresh();
        ++menuVersion_;
        const Feature* ls = Find("tp.look_speed");
        char b[200];
        std::snprintf(
            b, sizeof(b),
            "trainer: loaded trainer.ini (show_status=%d allow_experimental=%d freecam_look_speed=%.2f reapply_ms=%d)",
            settings.showStatus ? 1 : 0, settings.allowExperimental ? 1 : 0, ls ? ls->f : 1.45f, settings.reapplyMs);
        Log(b);
        return true;
    }

    struct IplEntry {
        std::string label;
        std::string target;
    };

    void SetIplFile(std::string path) {
        iplFile_ = std::move(path);
        LoadIplList();
    }
    int LoadIplList() {
        iplEntries_.clear();
        Feature* f = Find("int.ipl_list");
        if (f) f->options.clear();
        if (!iplFile_.empty()) {
            if (std::FILE* fp = std::fopen(iplFile_.c_str(), "r")) {
                std::string section;
                char line[512];
                while (std::fgets(line, sizeof(line), fp)) {
                    std::string s = TrimCopy(line);
                    if (s.empty() || s.front() == '#' || s.front() == ';') continue;
                    if (s.front() == '[' && s.back() == ']' && s.size() >= 3) {
                        section = TrimCopy(std::string_view(s).substr(1, s.size() - 2));
                        continue;
                    }
                    IplEntry entry{};
                    const std::size_t eq = s.find('=');
                    if (eq != std::string::npos) {
                        if (eq == 0) continue;
                        std::string name = TrimCopy(std::string_view(s).substr(0, eq));
                        std::string target = TrimCopy(std::string_view(s).substr(eq + 1));
                        if (name.empty() || target.empty()) continue;
                        entry.label = section.empty() ? std::move(name) : (section + ": " + name);
                        entry.target = std::move(target);
                    } else {
                        entry.label = section.empty() ? s : (section + ": " + s);
                        entry.target = std::move(s);
                    }
                    if (f) f->options.push_back(entry.label);
                    iplEntries_.push_back(std::move(entry));
                }
                std::fclose(fp);
            }
        }
        if (f) {
            if (f->options.empty()) f->options.emplace_back("(list is empty)");
            f->i = std::clamp(f->i, 0, static_cast<int>(f->options.size()) - 1);
        }
        ++menuVersion_;
        return static_cast<int>(iplEntries_.size());
    }

    struct Bookmark {
        std::string name;
        Vec3 pos{};
        float heading = 0.0f;  // yaw (radians)
        bool hasHeading = false;
        float pitch = 0.0f;    // pitch (radians)
        bool hasPitch = false;
        float fov = 0.0f;      // degrees
        bool hasFov = false;
    };

    static bool ParseBookmarkValues(std::string_view input, Bookmark* out) {
        float vals[6] = {};
        int count = 0;
        std::size_t i = 0;
        const std::size_t n = input.size();
        auto isSep = [](char ch) {
            return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == ',' || ch == ';' || ch == ':' ||
                   ch == '=' || ch == '(' || ch == ')' || ch == '[' || ch == ']';
        };
        while (i < n) {
            while (i < n && isSep(input[i])) ++i;
            if (i >= n) break;
            const char ch = input[i];
            if ((ch == 'x' || ch == 'X' || ch == 'y' || ch == 'Y' || ch == 'z' || ch == 'Z' || ch == 'h' || ch == 'H') &&
                (i + 1 >= n || input[i + 1] == ':' || input[i + 1] == '=' || isSep(input[i + 1]))) {
                ++i;
                continue;
            }
            const bool startsNum = (ch >= '0' && ch <= '9') || ch == '-' || ch == '+' || ch == '.';
            if (!startsNum) return false;
            std::string tail(input.substr(i));
            char* end = nullptr;
            double v = std::strtod(tail.c_str(), &end);
            if (!end || end == tail.c_str() || !std::isfinite(v)) return false;
            if (count >= 6) return false;
            vals[count++] = static_cast<float>(v);
            i += static_cast<std::size_t>(end - tail.c_str());
        }
        if (count < 3) return false;
        if (std::fabs(vals[0]) > 25000.0f || std::fabs(vals[1]) > 25000.0f || vals[2] < -1000.0f || vals[2] > 10000.0f)
            return false;
        if (out) {
            out->pos = V(vals[0], vals[1], vals[2]);
            out->hasHeading = (count >= 4);
            out->heading = (count >= 4) ? (vals[3] * kDegToRad) : 0.0f;
            out->hasPitch = (count >= 5);
            out->pitch = (count >= 5) ? std::clamp(vals[4] * kDegToRad, -1.50f, 1.50f) : 0.0f;
            out->hasFov = (count >= 6);
            out->fov = (count >= 6) ? std::clamp(vals[5], 15.0f, 120.0f) : 0.0f;
        }
        return true;
    }

    void SetModelFile(std::string path) { modelFile_ = std::move(path); }
    void SetBookmarkFile(std::string path) {
        bookmarkFile_ = std::move(path);
        LoadBookmarks();
    }
    int LoadBookmarks() {
        bookmarks_.clear();
        Feature* bm = Find("tp.bookmark");
        if (bm) bm->options.clear();
        if (!bookmarkFile_.empty()) {
            if (std::FILE* f = std::fopen(bookmarkFile_.c_str(), "r")) {
                std::string section;
                char line[512];
                while (std::fgets(line, sizeof(line), f)) {
                    std::string s = TrimCopy(line);
                    if (s.empty() || s.front() == '#' || s.front() == ';') continue;
                    if (s.front() == '[' && s.back() == ']' && s.size() >= 3) {
                        section = TrimCopy(std::string_view(s).substr(1, s.size() - 2));
                        continue;
                    }
                    std::size_t eq = s.find('=');
                    if (eq == std::string::npos || eq == 0) continue;
                    std::string name = TrimCopy(std::string_view(s).substr(0, eq));
                    std::string coordsStr = TrimCopy(std::string_view(s).substr(eq + 1));
                    Bookmark entry;
                    if (!ParseBookmarkValues(coordsStr, &entry)) continue;
                    entry.name = section.empty() ? name : (section + ": " + name);
                    bookmarks_.push_back(entry);
                    if (bm) bm->options.push_back(entry.name);
                }
                std::fclose(f);
            }
        }
        if (bm) {
            if (bm->options.empty()) bm->options.emplace_back("(no bookmarks)");
            bm->i = std::clamp(bm->i, 0, static_cast<int>(bm->options.size()) - 1);
        }
        ++menuVersion_;
        if (!bookmarks_.empty()) {
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: loaded %zu bookmark(s) from bookmarks.ini", bookmarks_.size());
            Log(b);
        }
        return static_cast<int>(bookmarks_.size());
    }
    bool AppendBookmark(const Bookmark& entry) {
        bookmarks_.push_back(entry);
        if (Feature* bm = Find("tp.bookmark")) {
            if (bookmarks_.size() == 1) bm->options.clear();
            bm->options.push_back(entry.name);
            bm->i = static_cast<int>(bookmarks_.size()) - 1;
        }
        ++menuVersion_;
        if (bookmarkFile_.empty()) return false;
        const bool existed = [&] {
            if (std::FILE* probe = std::fopen(bookmarkFile_.c_str(), "r")) { std::fclose(probe); return true; }
            return false;
        }();
        std::FILE* f = std::fopen(bookmarkFile_.c_str(), "a");
        if (!f) return false;
        if (!existed) std::fprintf(f, "# SHVI Trainer named bookmarks: Name=x,y,z,heading_deg[,pitch_deg[,fov_deg]]\n");
        if (entry.hasFov) {
            std::fprintf(f, "%s=%.4f,%.4f,%.4f,%.2f,%.2f,%.1f\n", entry.name.c_str(), entry.pos.x, entry.pos.y,
                         entry.pos.z, entry.heading * kRadToDeg,
                         entry.hasPitch ? (entry.pitch * kRadToDeg) : 0.0f, entry.fov);
        } else if (entry.hasPitch) {
            std::fprintf(f, "%s=%.4f,%.4f,%.4f,%.2f,%.2f\n", entry.name.c_str(), entry.pos.x, entry.pos.y,
                         entry.pos.z, entry.heading * kRadToDeg, entry.pitch * kRadToDeg);
        } else {
            std::fprintf(f, "%s=%.4f,%.4f,%.4f,%.2f\n", entry.name.c_str(), entry.pos.x, entry.pos.y, entry.pos.z,
                         entry.heading * kRadToDeg);
        }
        std::fclose(f);
        return true;
    }
    void SetTeleportFile(std::string path) {
        teleportFile_ = std::move(path);
        LoadTeleports();
    }
    int LoadTeleports() {
        if (teleportFile_.empty()) return 0;
        std::FILE* f = std::fopen(teleportFile_.c_str(), "r");
        if (!f) return 0;
        for (Slot& s : slots_) s = Slot{};
        int loaded = 0;
        char line[512];
        while (std::fgets(line, sizeof(line), f)) {
            std::string_view sv(line);
            while (!sv.empty() && (sv.back() == '\r' || sv.back() == '\n' || sv.back() == ' ' || sv.back() == '\t'))
                sv.remove_suffix(1);
            while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
            if (sv.empty() || sv.front() == '#' || sv.front() == ';') continue;
            std::string clean(sv);
            int idx = 0;
            float x = 0, y = 0, z = 0, hDeg = 0;
            int consumed = 0;
            if (std::sscanf(clean.c_str(), "%d=%f,%f,%f,%f%n", &idx, &x, &y, &z, &hDeg, &consumed) < 5) continue;
            if (idx < 1 || idx > kSlots || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
                !std::isfinite(hDeg))
                continue;
            Slot& s = slots_[idx - 1];
            s.pos = V(x, y, z);
            s.heading = hDeg * kDegToRad;
            s.used = true;
            if (consumed > 0 && clean[static_cast<std::size_t>(consumed)] == ',')
                s.label = clean.substr(static_cast<std::size_t>(consumed + 1));
            else
                s.label = "Slot " + std::to_string(idx);
            ++loaded;
        }
        std::fclose(f);
        if (loaded > 0) {
            char b[96];
            std::snprintf(b, sizeof(b), "trainer: loaded %d saved teleport slot(s) from teleports.ini", loaded);
            Log(b);
        }
        return loaded;
    }
    bool SaveTeleports() const {
        if (teleportFile_.empty()) return false;
        std::FILE* f = std::fopen(teleportFile_.c_str(), "w");
        if (!f) return false;
        std::fprintf(f, "# SHVI Trainer saved teleport slots: slot=x,y,z,heading_deg,label\n");
        for (int idx = 0; idx < kSlots; ++idx) {
            const Slot& s = slots_[idx];
            if (!s.used) continue;
            const char* lbl = s.label.empty() ? "Saved" : s.label.c_str();
            std::fprintf(f, "%d=%.4f,%.4f,%.4f,%.2f,%s\n", idx + 1, s.pos.x, s.pos.y, s.pos.z,
                         s.heading * kRadToDeg, lbl);
        }
        std::fclose(f);
        return true;
    }
    // Model list for the spawner: "name" (hashed) or "0xHEX" per entry. Call before BuildMenu().
    void SetModelList(const std::vector<std::string>& entries) {
        models_.clear();
        Feature* m = Find("spawn.model");
        m->options.clear();
        for (const auto& e : entries) {
            if (e.empty() || e[0] == '#' || e[0] == ';') continue;
            models_.push_back(ParseHashEntry(e));
            m->options.push_back(e);
        }
        if (m->options.empty()) m->options.emplace_back("(list is empty)");
        m->i = 0;
    }

    struct FreecamChordState {
        bool wasLb = false;
        bool wasRb = false;
        bool r1ModifierArmed = false;
        bool muteUntilLbRelease = false;
        bool ignoreR1UntilRelease = false;
        std::uint32_t weaponWheelMuteUntilMs = 0;

        struct Result {
            bool toggleRequested = false;
            bool suppressWeaponWheel = false;
            bool r1ActionAllowed = false;
        };

        Result Step(bool rbDown, bool lbDown, std::uint32_t nowMs) {
            Result out{};
            if (rbDown && !wasRb && !lbDown) r1ModifierArmed = true;
            if (!rbDown) {
                r1ModifierArmed = false;
                ignoreR1UntilRelease = false;
            }
            if (!lbDown) muteUntilLbRelease = false;

            if (r1ModifierArmed && !ignoreR1UntilRelease && lbDown && !wasLb) {
                out.toggleRequested = true;
                weaponWheelMuteUntilMs = nowMs + 450u;
                muteUntilLbRelease = true;
                ignoreR1UntilRelease = true;
            }

            const bool muteWindow = static_cast<std::int32_t>(weaponWheelMuteUntilMs - nowMs) > 0;
            out.suppressWeaponWheel = r1ModifierArmed || muteWindow || (muteUntilLbRelease && lbDown);
            out.r1ActionAllowed = rbDown && !lbDown && !ignoreR1UntilRelease && r1ModifierArmed;

            wasLb = lbDown;
            wasRb = rbDown;
            return out;
        }
    };
    struct FreecamInput {
        float forward = 0.0f;
        float right = 0.0f;
        float up = 0.0f;
        float lookYaw = 0.0f;
        float lookPitch = 0.0f;
        float speedMul = 1.0f;
        bool r1Held = false;
        bool zipRequested = false;
        bool landRequested = false;
    };
    struct FreecamHudState {
        bool active = false;
        bool r1Held = false;
        bool hasAimHit = false;
        float aimDist = 0.0f;
        bool hasAimEntity = false;
        std::uint64_t aimModel = 0;
        std::uint32_t aimEntityType = 0;
        Vec3 aimPos{};
        bool gliding = false;
        bool landingPending = false;
        std::string toast;
        std::uint32_t toastUntilMs = 0;
    };
    static const char* EntityTypeName(std::uint32_t t) {
        switch (t) {
            case 1: return "PED";
            case 2: return "VEH";
            case 3: return "OBJ";
            default: return "ENT";
        }
    }
    void SetFreecamInput(const FreecamInput& in) { freecamInput_ = in; }
    const FreecamHudState& GetFreecamHudState() const { return freecamHud_; }
    void DisableWeaponWheel() {
        if (!haveCore_) return;
        if (exists_("VI_DISABLE_WEAPON_WHEEL")) {
            shvi::invoke<void>(shvi::sdk::EngineHash("VI_DISABLE_WEAPON_WHEEL"));
            return;
        }
        if (!exists_("DISABLE_CONTROL_ACTION")) return;
        static const std::uint32_t kWheelHashes[21] = {
            HashName32("INPUT_OPEN_WHEEL_MENU"),
            HashName32("INPUT_HUD_QUICK_SELECT_QUICK_USE_PRIMARY"),
            HashName32("INPUT_HUD_QUICK_SELECT_QUICK_USE_SECONDARY"),
            HashName32("INPUT_HUD_QUICK_SELECT_ENTER_MODIFY_MODE"),
            HashName32("INPUT_SCRIPT_LB"),
            HashName32("INPUT_VEH_AIM"),
            HashName32("INPUT_VEH_PASSENGER_AIM"),
            HashName32("INPUT_VEH_ATTACK"),
            HashName32("INPUT_VEH_RADIO_WHEEL"),
            HashName32("INPUT_SELECT_WEAPON"),
            HashName32("INPUT_WEAPON_WHEEL_UD"),
            HashName32("INPUT_WEAPON_WHEEL_LR"),
            HashName32("INPUT_WEAPON_WHEEL_NEXT"),
            HashName32("INPUT_WEAPON_WHEEL_PREV"),
            HashName32("INPUT_NEXT_WEAPON"),
            HashName32("INPUT_PREV_WEAPON"),
            HashName32("INPUT_SELECT_WEAPON_UNARMED"),
            HashName32("INPUT_QUICK_EQUIP_ITEM"),
            HashName32("INPUT_QUICK_EQUIP_WEAPON"),
            HashName32("INPUT_HOLSTER_WEAPON"),
            HashName32("INPUT_TOGGLE_HOLSTER"),
        };
        for (std::uint32_t group : {0u, 2u}) {
            for (std::uint32_t h : kWheelHashes) {
                A::DISABLE_CONTROL_ACTION(static_cast<std::int32_t>(group), h, true);
            }
        }
    }
    void DisableTextInputControls() {
        if (!haveCore_) return;
        if (exists_("VI_DISABLE_FREECAM_CONTROLS"))
            shvi::invoke<void>(shvi::sdk::EngineHash("VI_DISABLE_FREECAM_CONTROLS"), static_cast<std::int32_t>(1));
        if (!exists_("DISABLE_CONTROL_ACTION")) return;
        static const std::uint32_t kTextModalControls[] = {
            HashName32("INPUT_FRONTEND_PAUSE"),
            HashName32("INPUT_FRONTEND_PAUSE_ALTERNATE"),
            HashName32("INPUT_MAP"),
            HashName32("INPUT_SELECT_RADAR_MODE"),
            HashName32("INPUT_FRONTEND_MAP"),
        };
        for (std::uint32_t group : {0u, 2u}) {
            for (std::uint32_t h : kTextModalControls) {
                A::DISABLE_CONTROL_ACTION(static_cast<std::int32_t>(group), h, true);
            }
        }
    }
    static Vec3 FreecamAimDir(float pitch, float yaw) {
        const float cp = std::cos(pitch);
        return V(-std::sin(yaw) * cp, std::cos(yaw) * cp, std::sin(pitch));
    }
    static bool ComputeZipTarget(const Vec3& camPos, const Vec3& aimDir, const Vec3& hitPos, const Vec3& hitNormal,
                                 float stopDist, Vec3* outPos, float* outTravelDist) {
        const float dx = hitPos.x - camPos.x;
        const float dy = hitPos.y - camPos.y;
        const float dz = hitPos.z - camPos.z;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!std::isfinite(dist) || dist <= stopDist + 0.25f) return false;
        Vec3 dest = Add(hitPos, Mul(aimDir, -stopDist));
        if (std::isfinite(hitNormal.x) && std::isfinite(hitNormal.y) && std::isfinite(hitNormal.z)) {
            const float nLen2 = hitNormal.x * hitNormal.x + hitNormal.y * hitNormal.y + hitNormal.z * hitNormal.z;
            if (nLen2 > 0.25f) {
                const float invLen = 1.0f / std::sqrt(nLen2);
                const Vec3 n = Mul(hitNormal, invLen);
                const float clearance = (dest.x - hitPos.x) * n.x + (dest.y - hitPos.y) * n.y + (dest.z - hitPos.z) * n.z;
                if (clearance > 0.0f && clearance < 0.60f) {
                    dest = Add(dest, Mul(n, 0.60f - clearance));
                }
            }
        }
        dest = ClampWorld(dest);
        if (outPos) *outPos = dest;
        if (outTravelDist) *outTravelDist = std::sqrt(Dist2(camPos, dest));
        return true;
    }

    // No-clip speed factor: -1 back, 0 stand, +1 forward. Set from the plugin's input handling.
    void SetNoclipInput(float v) { noclipInput_ = v; }

private:
    std::int32_t ResolveCurrentInterior(const Ctx& c, bool includePinned = true) const {
        if (exists_("GET_INTERIOR_FROM_PRIMARY_VIEW") && exists_("IS_VALID_INTERIOR")) {
            std::int32_t id = A::GET_INTERIOR_FROM_PRIMARY_VIEW();
            if (id != 0 && A::IS_VALID_INTERIOR(id)) return id;
        }
        if (exists_("GET_INTERIOR_AT_COORDS") && exists_("IS_VALID_INTERIOR")) {
            std::int32_t id = A::GET_INTERIOR_AT_COORDS(ActiveViewPos(c));
            if (id != 0 && A::IS_VALID_INTERIOR(id)) return id;
        }
        if (exists_("GET_INTERIOR_FROM_COLLISION") && exists_("IS_VALID_INTERIOR")) {
            std::int32_t id = A::GET_INTERIOR_FROM_COLLISION(ActiveViewPos(c));
            if (id != 0 && A::IS_VALID_INTERIOR(id)) return id;
        }
        if (exists_("GET_INTERIOR_FROM_ENTITY") && exists_("IS_VALID_INTERIOR")) {
            std::int32_t id = A::GET_INTERIOR_FROM_ENTITY(c.ped);
            if (id != 0 && A::IS_VALID_INTERIOR(id)) return id;
        }
        if (includePinned && pinnedInterior_ != 0 && exists_("IS_VALID_INTERIOR") &&
            A::IS_VALID_INTERIOR(pinnedInterior_)) {
            return pinnedInterior_;
        }
        return 0;
    }
    bool BuildIplCell(std::uint64_t* outCell, std::string* outLabel = nullptr) {
        Feature* nf = Find("int.ipl_name");
        if (!nf) return false;
        std::string trimmed = TrimCopy(nf->s);
        if (trimmed.empty()) return false;
        std::uint64_t h64 = 0;
        if (!ParseNameOrHash64(trimmed, &h64)) return false;
        *outCell = h64;
        if (outLabel) *outLabel = std::move(trimmed);
        return true;
    }
    bool CastRay(const Vec3& from, const Vec3& to, std::int32_t flags, const Ref& ignore, std::int32_t options,
                 Vec3* outEnd, Vec3* outNormal, Ref* outEntity = nullptr) const {
        if (!exists_("START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE") || !exists_("GET_SHAPE_TEST_RESULT"))
            return false;
        const std::int32_t handle = A::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE(from, to, flags, ignore, options);
        if (handle <= 0) return false;
        std::int32_t hit = 0;
        alignas(16) Vec3 endCoords{};
        alignas(16) Vec3 normal{};
        alignas(16) Ref entityHit{};
        const std::uint32_t status = A::GET_SHAPE_TEST_RESULT(
            handle, shvi_p2u(&hit), shvi_p2u(&endCoords), shvi_p2u(&normal), shvi_p2u(&entityHit), false);
        if (status != 2 || hit == 0) return false;
        if (!std::isfinite(endCoords.x) || !std::isfinite(endCoords.y) || !std::isfinite(endCoords.z)) return false;
        if (outEnd) *outEnd = endCoords;
        if (outNormal) *outNormal = normal;
        if (outEntity) *outEntity = entityHit;
        return true;
    }
    void SetFreecamToast(const std::string& msg, std::uint32_t durationMs = 1500u) {
        freecamHud_.toast = msg;
        freecamHud_.toastUntilMs = ctx_.nowMs + durationMs;
    }
    void RestorePlayerProtection(const Ref& ped) {
        Feature* god = Find("player.god");
        if (!god || !god->on) A::SET_ENTITY_INVINCIBLE(ped, false);
        Feature* nodmg = Find("player.nodamage");
        if ((!nodmg || !nodmg->on) && exists_("SET_ENTITY_CAN_BE_DAMAGED"))
            A::SET_ENTITY_CAN_BE_DAMAGED(ped, true);
        Feature* norag = Find("player.noragdoll");
        if ((!norag || !norag->on) && exists_("SET_PED_CAN_RAGDOLL"))
            A::SET_PED_CAN_RAGDOLL(ped, true);
    }
    void StepFallGuard() {
        if (freecamFallGuardUntilMs_ == 0 || !Valid(ctx_.ped)) return;
        if (static_cast<std::int32_t>(freecamFallGuardUntilMs_ - ctx_.nowMs) <= 0) {
            freecamFallGuardUntilMs_ = 0;
            RestorePlayerProtection(ctx_.ped);
        }
    }
    struct FreecamGlide {
        bool active = false;
        Vec3 start{};
        Vec3 target{};
        float elapsed = 0.0f;
        float duration = 0.25f;
    };
    struct FreecamLanding {
        bool pending = false;
        std::uint32_t startMs = 0;
        std::uint32_t lastProbeMs = 0;
    };
    static constexpr int kSlots = 9;
    struct Slot {
        Vec3 pos{};
        float heading = 0;
        bool used = false;
        std::string label;
    };
    std::vector<Feature> features_;
    std::vector<ModelKey> models_;
    Slot slots_[kSlots]{};
    std::vector<Bookmark> bookmarks_;
    std::vector<IplEntry> iplEntries_;
    std::int32_t pinnedInterior_ = 0;
    std::uint64_t menuVersion_ = 1;
    Ctx ctx_;
    Exists exists_;
    Clock clock_;
    std::function<bool()> canScriptCall_;
    ScriptCall callScript_;
    PinFn pinScript_;
    UnpinFn unpinScript_;
    ClipboardGet clipboardGet_;
    ClipboardSet clipboardSet_;
    std::string status_;
    std::uint32_t lastTick_ = 0;
    bool customClock_ = false;
    std::int64_t freecamLastTickUs_ = 0;
    float freecamSmoothDt_ = 0.033f;
    float noclipInput_ = 0.0f;
    FreecamInput freecamInput_{};
    Vec3 freecamPos_{};
    Vec3 freecamPedPos_{};
    Ref freecamTarget_{};
    std::int32_t freecamHandle_ = -1;
    float freecamYaw_ = 0.0f;
    float freecamPedYaw_ = 0.0f;
    float freecamPitch_ = 0.0f;
    float freecamFov_ = 55.0f;
    float freecamDefaultFov_ = 55.0f;
    bool freecamFovCustom_ = false;
    bool freecamWasOn_ = false;
    bool freecamUsesScriptCam_ = false;
    bool freecamLoggedPostInit_ = false;
    std::uint32_t freecamInitMs_ = 0;
    std::uint32_t freecamLastReassertMs_ = 0;
    std::uint32_t freecamLastMaintainMs_ = 0;
    std::uint32_t freecamLastPedSyncMs_ = 0;
    std::uint32_t freecamLastHeadingSyncMs_ = 0;
    std::uint32_t freecamLastLogMs_ = 0;
    std::uint32_t freecamLastPreviewMs_ = 0;
    std::uint32_t freecamFallGuardUntilMs_ = 0;
    std::uint32_t lastHdAreaMs_ = 0;
    FreecamGlide freecamGlide_{};
    FreecamLanding freecamLand_{};
    FreecamHudState freecamHud_{};
    bool haveCore_ = false;
};

}  // namespace trainer
