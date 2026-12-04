// Trainer logic against a fake host: which natives each feature calls, with which cells, and that
// nothing is called when the native table does not bind what a feature needs.
#include "../samples/trainer/trainer.hpp"

#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

int g_fail = 0, g_checks = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

// ------------------------------------------------------------------ fake host
struct Call {
    std::uint64_t hash;
    std::vector<std::uint64_t> args;
};
std::vector<Call> g_calls;
std::uint64_t g_hash;
std::vector<std::uint64_t> g_args;
alignas(16) std::uint64_t g_ret[4];
std::set<std::uint64_t> g_bound;
std::map<std::uint64_t, std::vector<std::uint64_t>> g_results;
std::vector<std::string> g_log;
std::vector<shvi_entity_ref> g_vehicles, g_peds;

std::uint64_t H(const char* n) { return shvi::sdk::EngineHash(n); }
void Init(std::uint64_t h) { g_hash = h; g_args.clear(); }
void Push(std::uint64_t v) { g_args.push_back(v); }
std::uint64_t* CallFn() {
    g_calls.push_back({g_hash, g_args});
    std::memset(g_ret, 0, sizeof(g_ret));
    if (auto it = g_results.find(g_hash); it != g_results.end())
        for (std::size_t i = 0; i < it->second.size() && i < 4; ++i) g_ret[i] = it->second[i];
    return g_ret;
}
int Exists(std::uint64_t h) { return g_bound.count(h) ? 1 : 0; }
void LogFn(const char* m) { g_log.emplace_back(m); }
int WorldGetAll(std::uint32_t kind, shvi_entity_ref* out, int max) {
    const auto& v = kind == SHVI_ENTITY_VEHICLE ? g_vehicles : g_peds;
    if (!out) return static_cast<int>(v.size());
    for (int i = 0; i < max && i < static_cast<int>(v.size()); ++i) out[i] = v[static_cast<std::size_t>(i)];
    return static_cast<int>(v.size());
}

shvi_api MakeApi() {
    shvi_api a{};
    a.size = sizeof(a);
    a.abi_major = SHVI_ABI_MAJOR;
    a.abi_minor = SHVI_ABI_MINOR;
    a.log = LogFn;
    a.native_init = Init;
    a.native_push64 = Push;
    a.native_call = CallFn;
    a.world_get_all = WorldGetAll;
    a.native_exists = Exists;
    a.script_wait = [](std::uint32_t) {};
    return a;
}

const shvi_entity_ref kPed{0x1111, 0x2222}, kVeh{0x3333, 0x4444};
std::uint64_t F(float f) { return shvi_f2u(f); }
std::uint64_t PackXY(float x, float y) { return F(x) | (F(y) << 32); }

const Call* Last(const char* name) {
    for (auto it = g_calls.rbegin(); it != g_calls.rend(); ++it)
        if (it->hash == H(name)) return &*it;
    return nullptr;
}
int Count(const char* name) {
    int n = 0;
    for (auto& c : g_calls) n += c.hash == H(name) ? 1 : 0;
    return n;
}

void Reset(bool bindAll) {
    g_calls.clear();
    g_results.clear();
    g_bound.clear();
    g_log.clear();
    g_vehicles.clear();
    g_peds.clear();
    g_results[H("PLAYER_PED_ID")] = {kPed.lo, kPed.hi};
    if (bindAll)
        for (const auto& m : trainer::kNativeMeta) g_bound.insert(H(m.name));
}

struct Fixture {
    shvi_api api = MakeApi();
    trainer::Trainer t;
    std::uint32_t now = 1000;
    explicit Fixture(bool bindAll = true, bool experimental = true) {
        Reset(bindAll);
        shvi::api() = &api;
        t.SetClock([this] { return now; });
        t.settings.allowExperimental = experimental;
        t.Refresh();
        t.Tick();
    }
    void Frame(std::uint32_t ms = 16) { now += ms; t.Tick(); }
};

// ------------------------------------------------------------------ tests
void TestMetaTable() {
    // sorted by name, so the binary search is valid
    for (std::size_t i = 1; i < sizeof(trainer::kNativeMeta) / sizeof(trainer::kNativeMeta[0]); ++i)
        CHECK(std::strcmp(trainer::kNativeMeta[i - 1].name, trainer::kNativeMeta[i].name) < 0);
    CHECK(trainer::ConfidenceOf("SET_ENTITY_HEALTH") == trainer::Conf::Verified);
    CHECK(trainer::ConfidenceOf("SET_VEHICLE_FIXED") == trainer::Conf::Corroborated);
    CHECK(trainer::ConfidenceOf("_REFILL_AMMO_IN_CURRENT_PED_WEAPON") == trainer::Conf::Guide);
    CHECK(trainer::ConfidenceOf("NO_SUCH_NATIVE") == trainer::Conf::Unknown);
}

void TestEveryNeedIsANamedNative() {
    Fixture fx;
    std::set<std::string> ids;
    for (auto& f : fx.t.Features()) {
        CHECK(ids.insert(f.id).second);  // ids are unique
        for (const char* n : f.needs) {
            bool known = trainer::ConfidenceOf(n) != trainer::Conf::Unknown;
            if (!known) std::printf("  feature %s needs unknown native %s\n", f.id.c_str(), n);
            CHECK(known);
        }
        CHECK(f.available || f.blocked);
    }
    CHECK(fx.t.Features().size() >= 90);
}

void TestNothingBoundMeansNothingCalled() {
    Fixture fx(false);
    for (auto& f : fx.t.Features()) CHECK(!f.available);
    std::size_t before = g_calls.size();
    for (auto& f : fx.t.Features()) {
        if (f.kind == trainer::Kind::Toggle) f.on = true;
        fx.t.Activate(f);
        CHECK(f.kind != trainer::Kind::Toggle || !f.on);  // a refused toggle falls back to off
    }
    fx.Frame();
    CHECK(g_calls.size() == before);  // not even PLAYER_PED_ID
    CHECK(fx.t.Label(*fx.t.Find("player.god")).rfind("[n/a] ", 0) == 0);
}

void TestMissingNativeDisablesOnlyItsFeatures() {
    Fixture fx;
    g_bound.erase(H("SET_VEHICLE_FIXED"));
    fx.t.Refresh();
    CHECK(!fx.t.Find("veh.repair")->available);
    CHECK(fx.t.Find("veh.repair")->missing == "SET_VEHICLE_FIXED");
    CHECK(!fx.t.Find("veh.autorepair")->available);
    CHECK(fx.t.Find("veh.clean")->available && fx.t.Find("player.god")->available);
}

void TestExperimentalGate() {
    Fixture fx(true, false);
    trainer::Feature* refill = fx.t.Find("weapon.refill");  // a guide-only name
    CHECK(refill->available && refill->experimental && !fx.t.Usable(*refill));
    CHECK(fx.t.Label(*refill).rfind("[locked] ", 0) == 0);
    CHECK(!fx.t.Activate(*refill) && Count("_REFILL_AMMO_IN_CURRENT_PED_WEAPON") == 0);
    trainer::Feature* god = fx.t.Find("player.god");  // behaviour-checked
    CHECK(!god->experimental && fx.t.Usable(*god));
    trainer::Feature* proofs = fx.t.Find("player.proofs");  // corroborated name, guessed argument
    CHECK(proofs->experimental);
    fx.t.settings.allowExperimental = true;
    CHECK(fx.t.Activate(*refill) && Count("_REFILL_AMMO_IN_CURRENT_PED_WEAPON") == 1);
    CHECK(fx.t.Label(*refill).rfind("[exp] ", 0) == 0);
}

void TestGodModeCellsAndReapply() {
    Fixture fx;
    CHECK(fx.t.Set("player.god", true));
    const Call* c = Last("SET_ENTITY_INVINCIBLE");
    CHECK(c && c->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 1}));
    int n = Count("SET_ENTITY_INVINCIBLE");
    fx.Frame(100);
    CHECK(Count("SET_ENTITY_INVINCIBLE") == n);  // inside the re-apply interval
    fx.Frame(800);
    CHECK(Count("SET_ENTITY_INVINCIBLE") == n + 1);
    CHECK(fx.t.Set("player.god", false));
    CHECK(Last("SET_ENTITY_INVINCIBLE")->args[2] == 0);
    n = Count("SET_ENTITY_INVINCIBLE");
    fx.Frame(2000);
    CHECK(Count("SET_ENTITY_INVINCIBLE") == n);  // off: not held
}

void TestHeal() {
    Fixture fx;
    g_results[H("GET_ENTITY_MAX_HEALTH")] = {350};
    CHECK(fx.t.Activate("player.heal"));
    const Call* c = Last("SET_ENTITY_HEALTH");
    // entity (2 cells), health, instigator (2 cells), two flags
    CHECK(c && c->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 350, 0, 0, 0, 0}));
}

void TestNeverWanted() {
    Fixture fx;
    g_results[H("GET_PLAYER_WANTED_LEVEL")] = {3};
    fx.t.Set("player.neverwanted", true);
    CHECK(Last("SET_MAX_WANTED_LEVEL")->args[0] == 0);
    CHECK(Count("CLEAR_PLAYER_WANTED_LEVEL") == 1);
    g_results[H("GET_PLAYER_WANTED_LEVEL")] = {0};
    fx.Frame(1000);
    CHECK(Count("CLEAR_PLAYER_WANTED_LEVEL") == 1);  // nothing to clear
    fx.t.Set("player.neverwanted", false);
    CHECK(Last("SET_MAX_WANTED_LEVEL")->args[0] == 5);
}

void TestVehicleFeaturesNeedAVehicle() {
    Fixture fx;
    fx.t.Activate("veh.repair");
    CHECK(Count("SET_VEHICLE_FIXED") == 0);  // on foot
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    CHECK(fx.t.Context().inVehicle);
    fx.t.Activate("veh.repair");
    CHECK(Last("SET_VEHICLE_FIXED")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi}));
    CHECK(Last("SET_VEHICLE_ENGINE_HEALTH")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, F(1.0f)}));
    fx.t.Find("veh.boostspeed")->f = 60.0f;
    fx.t.Activate("veh.boost");
    CHECK(Last("SET_VEHICLE_FORWARD_SPEED")->args == (std::vector<std::uint64_t>{kVeh.lo, kVeh.hi, F(60.0f), 0}));
    fx.t.Activate("veh.opendoors");
    CHECK(Count("SET_VEHICLE_DOOR_OPEN") == 6);
}

void TestTeleportMovesTheVehicleWhenDriving() {
    Fixture fx;
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(10.0f, 20.0f), F(30.0f)};
    g_results[H("GET_ENTITY_FORWARD_VECTOR")] = {PackXY(0.0f, 1.0f), F(0.0f)};
    fx.t.Find("tp.step")->f = 5.0f;
    fx.t.Activate("tp.forward");
    const Call* c = Last("SET_ENTITY_COORDS");
    // entity, Vector3 (x,y packed + z), four flags, float
    CHECK(c && c->args.size() == 9);
    CHECK(c->args[0] == kPed.lo && c->args[1] == kPed.hi);
    CHECK(c->args[2] == PackXY(10.0f, 25.0f) && c->args[3] == F(30.0f));
    CHECK(c->args[8] == F(-1.0f));
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    fx.t.Activate("tp.up");
    c = Last("SET_ENTITY_COORDS");
    CHECK(c->args[0] == kVeh.lo && c->args[3] == F(35.0f));
    // slots
    fx.t.Find("tp.slot")->i = 3;
    fx.t.Activate("tp.load");
    CHECK(!g_log.empty() && g_log.back() == "trainer: slot is empty");
    fx.t.Activate("tp.save");
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(0.0f, 0.0f), F(0.0f)};
    fx.t.Activate("tp.load");
    c = Last("SET_ENTITY_COORDS");
    CHECK(c->args[2] == PackXY(10.0f, 20.0f) && c->args[3] == F(30.0f));
}

void TestWaypoint() {
    Fixture fx;
    g_results[H("IS_WAYPOINT_ACTIVE")] = {0};
    fx.t.Activate("tp.waypoint");
    CHECK(Count("SET_ENTITY_COORDS") == 0);
    g_results[H("IS_WAYPOINT_ACTIVE")] = {1};
    g_results[H("_GET_WAYPOINT_COORDS")] = {PackXY(100.0f, -200.0f), F(0.0f)};
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(1.0f, 2.0f), F(44.0f)};
    fx.t.Activate("tp.waypoint");
    const Call* c = Last("SET_ENTITY_COORDS");
    CHECK(c && c->args[2] == PackXY(100.0f, -200.0f) && c->args[3] == F(44.0f));  // keeps the height when the blip has none
}

void TestTimeAndWeather() {
    Fixture fx;
    g_results[H("GET_CLOCK_MINUTES")] = {42};
    fx.t.Find("time.hour")->i = 7;
    fx.t.Activate("time.hour");
    CHECK(Last("SET_CLOCK_TIME")->args == (std::vector<std::uint64_t>{7, 42, 0, 0}));
    fx.t.Find("time.preset")->i = 4;
    fx.t.Activate("time.preset");
    CHECK(Last("SET_CLOCK_TIME")->args == (std::vector<std::uint64_t>{19, 30, 0, 0}));
    fx.t.Find("weather.type")->i = 0;
    fx.t.Activate("weather.type");
    const Call* c = Last("SET_WEATHER_TYPE");
    CHECK(c && c->args.size() == 7 && c->args[0] == trainer::kWeatherTypes[0].hash);
    // per-frame hold
    fx.t.Find("time.scale")->f = 0.25f;
    fx.t.Set("time.holdscale", true);
    int n = Count("SET_TIME_SCALE");
    fx.Frame(); fx.Frame();
    CHECK(Count("SET_TIME_SCALE") == n + 2);
    CHECK(Last("SET_TIME_SCALE")->args[0] == F(0.25f));
}

void TestWorldUsesNearbyEntitiesOnly() {
    Fixture fx;
    const shvi_entity_ref near1{1, 1}, far1{2, 2};
    g_vehicles = {near1, far1, kVeh};
    g_results[H("GET_VEHICLE_PED_IS_USING")] = {kVeh.lo, kVeh.hi};
    fx.Frame();
    // GET_ENTITY_COORDS is the same for everyone in the fake, so distance is 0: the radius keeps all,
    // and the player's own vehicle must still be skipped.
    fx.t.Activate("world.explodevehicles");
    CHECK(Count("EXPLODE_VEHICLE") == 2);
    for (auto& c : g_calls)
        if (c.hash == H("EXPLODE_VEHICLE")) CHECK(!(c.args[0] == kVeh.lo && c.args[1] == kVeh.hi));
    fx.t.Activate("world.repairvehicles");  // repairing includes the player's own
    CHECK(Count("SET_VEHICLE_FIXED") == 3);
}

void TestMenuBuilds() {
    Fixture fx;
    shvi::ui::Menu menu("VI TRAINER");
    fx.t.BuildMenu(menu);
    menu.SetOpen(true);
    shvi::ui::Style st;
    auto list = menu.Layout(st);
    CHECK(!list.empty());
    bool sawPlayer = false, sawCount = false;
    for (auto& d : list) {
        sawPlayer = sawPlayer || d.text == "Player";
        sawCount = sawCount || (d.text.find('/') != std::string::npos && d.text.find(' ') == std::string::npos);  // the "usable/total" tag
    }
    CHECK(sawPlayer && sawCount);
    // open the first page (its first row is a section heading) and toggle its first item through the menu
    menu.Handle(shvi::ui::Action::Select);
    CHECK(menu.Current().Items()[0].kind == shvi::ui::Item::Section && menu.Cursor() == 1);
    menu.Handle(shvi::ui::Action::Select);
    CHECK(fx.t.Find("player.god")->on && Count("SET_ENTITY_INVINCIBLE") == 1);
}

void TestSetWantedAndVitals() {
    Fixture fx;
    fx.t.Find("player.setwanted")->i = 3;
    fx.t.Activate("player.setwanted");
    CHECK(Count("CLEAR_PLAYER_WANTED_LEVEL") == 1);  // the raise native never lowers
    CHECK(Last("VI_RAISE_PLAYER_WANTED_LEVEL")->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 3}));
    fx.t.Find("player.setwanted")->i = 0;
    fx.t.Activate("player.setwanted");
    CHECK(Count("VI_RAISE_PLAYER_WANTED_LEVEL") == 1 && Count("CLEAR_PLAYER_WANTED_LEVEL") == 2);
    CHECK(fx.t.Find("player.setwanted")->experimental);  // the raise native had no effect in the 2026-11-25 runs
    CHECK(!fx.t.Find("player.vitals")->experimental);
    g_results[H("VI_GET_PED_VITAL_MAX")] = {F(200.0f)};
    fx.t.Activate("player.vitals");
    CHECK(Count("VI_SET_PED_VITAL") == 6);  // indices 0..5, as the game's own restore script does
    CHECK(Last("VI_SET_PED_VITAL")->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, F(200.0f), 5}));
    g_results[H("VI_GET_PED_VITAL_MAX")] = {F(-1.0f)};  // a ped without that pool
    fx.t.Activate("player.vitals");
    CHECK(Count("VI_SET_PED_VITAL") == 6);
}

void TestAsyncFeaturesAreBlocked() {
    // Runs 8 and 9 (2026-11-25): the async natives need a script program's Task<T>; both built-in tokens
    // took the game down. The features stay registered, are never run, and say why.
    Fixture fx;
    for (const char* id : {"weapon.give", "weapon.giveall", "spawn.vehicle", "spawn.vehiclecopy"}) {
        trainer::Feature* f = fx.t.Find(id);
        CHECK(f && f->blocked && !f->available && !fx.t.Usable(*f));
        CHECK(fx.t.Label(*f).rfind("[blocked] ", 0) == 0);
        CHECK(!fx.t.Activate(*f));
    }
    CHECK(Count("VI_GIVE_ITEM_TO_PED_ASYNC") == 0 && Count("VI_CREATE_VEHICLE_ASYNC") == 0);
    CHECK(!g_log.empty() && g_log.back().rfind("blocked: ", 0) == 0);
    // the model list itself still works (the player-model feature uses it)
    fx.t.SetModelList({"# comment", "0x1234ABCD", "adder"});
    CHECK(fx.t.Find("spawn.model")->options.size() == 2);
    CHECK(trainer::HashName32("adder") == 0xB779A091u);  // joaat("adder"), the public GTA V value
    CHECK(trainer::ParseHashEntry("adder") == trainer::HashName64("adder"));
    CHECK(trainer::ParseHashEntry("a_c_alligator_01") == 0xE16499EB1B7A6734ull);
    // "name  0xKEY": the name is only shown, the 64-bit key is used
    CHECK(trainer::ParseHashEntry("sultan  0x17E47FD641C94862") == 0x17E47FD641C94862ull);
    CHECK(trainer::ParseHashEntry("0x65A46D35B8A9CFAD") == 0x65A46D35B8A9CFADull);
}

void TestSpawnThroughScriptWrappers() {
    Fixture fx;
    struct Rec { std::uint32_t prog, off; std::vector<std::uint64_t> args; std::uint32_t retc; };
    static std::vector<Rec> calls;
    calls.clear();
    static bool can = false;
    fx.t.SetScriptCall([] { return can; }, [](std::uint32_t p, std::uint32_t o, const std::uint64_t* a, std::uint32_t n, std::uint64_t* r, std::uint32_t rc) {
        calls.push_back({p, o, std::vector<std::uint64_t>(a, a + n), rc});
        if (r && rc) r[0] = 0x1234;
        return SHVI_OK;
    });
    can = false;
    fx.t.Refresh();
    CHECK(!fx.t.Find("spawn.clone")->available);  // a host without script_function_call
    CHECK(fx.t.Find("spawn.clone")->missing.find("script_function_call") != std::string::npos);
    can = true;
    fx.t.Refresh();
    // unblocked 2026-11-26 (pinned task, 64-bit model key) and confirmed in game: usable without any switch
    CHECK(!fx.t.Find("spawn.clone")->blocked && fx.t.Find("spawn.clone")->checked);
    CHECK(fx.t.Find("spawn.clone")->available && !fx.t.Find("spawn.clone")->experimental && fx.t.Usable(*fx.t.Find("spawn.clone")));
    CHECK(fx.t.Find("spawn.vehicle")->blocked);  // the vehicle creator has no script wrapper yet
    g_results[H("GET_ENTITY_MODEL")] = {0xCAFEu};
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(10.0f, 20.0f), F(30.0f)};
    g_results[H("GET_ENTITY_FORWARD_VECTOR")] = {PackXY(1.0f, 0.0f), F(0.0f)};
    g_results[H("GET_ENTITY_HEADING")] = {F(1.5f)};
    fx.t.Find("spawn.distance")->f = 6.0f;
    static std::vector<std::uint64_t> pinned, unpinned;
    pinned.clear();
    unpinned.clear();
    fx.t.SetPin([](std::uint64_t obj, std::uint64_t* pin) { pinned.push_back(obj); *pin = 7; return SHVI_OK; },
                [](std::uint64_t pin) { unpinned.push_back(pin); return SHVI_OK; });
    CHECK(fx.t.Activate("spawn.clone"));
    CHECK(pinned.size() == 1 && pinned[0] == 0x1234 && unpinned.empty());  // the returned task is pinned at once
    CHECK(calls.size() == 1 && calls[0].prog == 0x48391B87u && calls[0].off == 0x18247u && calls[0].retc == 1);
    CHECK(calls[0].args.size() == 13 && calls[0].args[0] == 0xCAFEu);
    CHECK(calls[0].args[1] == PackXY(16.0f, 20.0f) && calls[0].args[2] == F(30.0f) && calls[0].args[3] == F(1.5f));
    for (std::size_t i = 4; i < 13; ++i) CHECK(calls[0].args[i] == ((i == 6 || i == 10) ? 1u : 0u));  // the flags a shipped script sets
    fx.t.SetModelList({"0x1234ABCD"});
    CHECK(fx.t.Activate("spawn.object"));
    CHECK(calls.size() == 2 && calls[1].off == 0x1BE38u && calls[1].args.size() == 10 && calls[1].args[0] == 0x1234ABCDu);
    CHECK(unpinned.size() == 1 && unpinned[0] == 7 && pinned.size() == 2);  // a new watch releases the previous pin
    CHECK(Count("VI_CREATE_PED_ASYNC") == 0 && Count("VI_CREATE_OBJECT_ASYNC") == 0);  // never the natives directly
}

void VehicleExperimentEnv(const char* value) {
#ifdef _WIN32
    _putenv_s("SHVI_EXPERIMENTAL_VEHICLE", value);
#else
    if (*value) setenv("SHVI_EXPERIMENTAL_VEHICLE", value, 1);
    else unsetenv("SHVI_EXPERIMENTAL_VEHICLE");
#endif
}
void TestExperimentalVehicleUsesScriptAndPinOnly() {
    const char* saved = std::getenv("SHVI_EXPERIMENTAL_VEHICLE");
    const std::string previous = saved ? saved : "";
    VehicleExperimentEnv("");
    { Fixture off; CHECK(off.t.Find("spawn.vehicle")->blocked); CHECK(!off.t.Activate("spawn.vehicle")); }
    VehicleExperimentEnv("1");
    Fixture fx;
    static int calls = 0, pins = 0;
    static std::vector<std::uint64_t> args;
    calls = pins = 0; args.clear();
    fx.t.SetModelList({"0x123456789ABCDEF0"});
    fx.t.SetScriptCall([] { return true; }, [](std::uint32_t prog, std::uint32_t off,
                                             const std::uint64_t* a, std::uint32_t n,
                                             std::uint64_t* ret, std::uint32_t retc) {
        CHECK(prog == 0x48391B87u && off == 0xFFFFFF01u && retc == 1);
        args.assign(a, a + n); ++calls; *ret = 0x1234; return SHVI_OK;
    });
    fx.t.SetPin([](std::uint64_t task, std::uint64_t* pin) {
        CHECK(task == 0x1234); ++pins; *pin = 7; return SHVI_OK;
    }, [](std::uint64_t) { return SHVI_OK; });
    fx.t.Refresh();
    CHECK(!fx.t.Find("spawn.vehicle")->blocked && fx.t.Find("spawn.vehicle")->experimental);
    CHECK(!fx.t.Find("spawn.vehiclecopy")->blocked && fx.t.Find("spawn.vehiclecopy")->experimental);
    CHECK(fx.t.Find("weapon.give")->blocked && fx.t.Find("weapon.giveall")->blocked);
    fx.api.script_object_pin = nullptr;
    fx.api.script_object_unpin = nullptr;
    CHECK(fx.t.Activate("spawn.vehicle")); // No pin API: refuse before script call.
    CHECK(calls == 0 && pins == 0);
    fx.api.script_object_pin = [](std::uint64_t, std::uint64_t*) { return SHVI_OK; };
    fx.api.script_object_unpin = [](std::uint64_t) { return SHVI_OK; };
    CHECK(fx.t.Activate("spawn.vehicle"));
    CHECK(calls == 1 && pins == 1 && args.size() == 13);
    CHECK(args.size() == 13 && args[0] == 0x123456789ABCDEF0ull && args[12] == 0);
    CHECK(Count("VI_CREATE_VEHICLE_ASYNC") == 0);
    VehicleExperimentEnv("");
    CHECK(fx.t.Activate("spawn.vehicle")); // Removing opt-in also prevents an already registered action.
    CHECK(calls == 1);
    VehicleExperimentEnv(previous.c_str());
}

void TestQuaternionNativeCells() {
    Fixture fx;
    const char* name = "_0xAE4D2A87E110B846";
    g_results[H(name)] = {PackXY(0.25f, -0.5f), PackXY(0.75f, -1.0f)};

    const auto result = shvi::nativedb::_UNNAMED::_0xAE4D2A87E110B846(
        0.5f, {1.0f, 2.0f, 3.0f, -4.0f}, {-5.0f, 6.0f, 7.0f, 8.0f});
    const Call* c = Last(name);
    CHECK(c && c->args == (std::vector<std::uint64_t>{
        F(0.5f), PackXY(1.0f, 2.0f), PackXY(3.0f, -4.0f),
        PackXY(-5.0f, 6.0f), PackXY(7.0f, 8.0f)}));
    CHECK(result.x == 0.25f && result.y == -0.5f && result.z == 0.75f && result.w == -1.0f);
}

void TestStatusLine() {
    Fixture fx;
    CHECK(fx.t.settings.showStatus);
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(1.5f, 2.5f), F(3.5f)};
    g_results[H("GET_ENTITY_SPEED")] = {F(10.0f)};
    fx.Frame();
    CHECK(fx.t.Status().find("X 1.5") != std::string::npos && fx.t.Status().find("36 km/h") != std::string::npos);
}

void TestTeleportPersistenceAndReload() {
    const std::string iniPath = "test_teleports_tmp.ini";
    std::remove(iniPath.c_str());
    {
        Fixture fx;
        fx.t.SetTeleportFile(iniPath);
        fx.t.Find("tp.slot")->i = 2;
        g_results[H("GET_ENTITY_COORDS")] = {PackXY(123.5f, -456.25f), F(78.0f)};
        g_results[H("GET_ENTITY_HEADING")] = {F(1.5707963f)};  // ~90 deg
        CHECK(fx.t.Activate("tp.save"));
    }
    {
        Fixture fx2;
        fx2.t.SetTeleportFile(iniPath);
        fx2.t.Find("tp.slot")->i = 2;
        CHECK(fx2.t.Activate("tp.load"));
        const Call* setCoords = Last("SET_ENTITY_COORDS");
        CHECK(setCoords && setCoords->args.size() >= 4 && setCoords->args[2] == PackXY(123.5f, -456.25f) &&
              setCoords->args[3] == F(78.0f));
        // Modify INI externally and test tp.reload
        if (std::FILE* f = std::fopen(iniPath.c_str(), "w")) {
            std::fprintf(f, "4=10.0,20.0,30.0,180.0,Custom\n");
            std::fclose(f);
        }
        CHECK(fx2.t.Activate("tp.reload"));
        fx2.t.Find("tp.slot")->i = 4;
        CHECK(fx2.t.Activate("tp.load"));
        const Call* setCoords2 = Last("SET_ENTITY_COORDS");
        CHECK(setCoords2 && setCoords2->args.size() >= 4 && setCoords2->args[2] == PackXY(10.0f, 20.0f) &&
              setCoords2->args[3] == F(30.0f));
    }
    std::remove(iniPath.c_str());
}

void TestFreecamAimDirAndZipTarget() {
    using T = trainer::Trainer;
    const trainer::Vec3 dirFwd = T::FreecamAimDir(0.0f, 0.0f);
    CHECK(std::fabs(dirFwd.x) < 1e-5f && std::fabs(dirFwd.y - 1.0f) < 1e-5f && std::fabs(dirFwd.z) < 1e-5f);

    const trainer::Vec3 dirDown = T::FreecamAimDir(-1.5707963f, 0.0f);
    CHECK(std::fabs(dirDown.x) < 1e-4f && std::fabs(dirDown.y) < 1e-4f && std::fabs(dirDown.z + 1.0f) < 1e-4f);

    trainer::Vec3 out{};
    float travel = 0.0f;
    // Perpendicular hit 100 m along +Y stops 2 m short -> (0, 98, 20), travel = 98 m.
    CHECK(T::ComputeZipTarget(trainer::V(0, 0, 20), dirFwd, trainer::V(0, 100, 20), trainer::V(0, -1, 0), 2.0f, &out,
                              &travel));
    CHECK(std::fabs(out.x) < 1e-4f && std::fabs(out.y - 98.0f) < 1e-4f && std::fabs(out.z - 20.0f) < 1e-4f);
    CHECK(std::fabs(travel - 98.0f) < 1e-4f);

    // Already within stop distance + margin -> false.
    CHECK(!T::ComputeZipTarget(trainer::V(0, 0, 20), dirFwd, trainer::V(0, 2.1f, 20), trainer::V(0, -1, 0), 2.0f, &out,
                               &travel));

    // Grazing hit against horizontal ground ensures normal clearance >= 0.60 m.
    const trainer::Vec3 shallow = T::FreecamAimDir(-0.10f, 0.0f);
    CHECK(T::ComputeZipTarget(trainer::V(0, 0, 10), shallow, trainer::V(0, 100, 0), trainer::V(0, 0, 1), 2.0f, &out,
                              &travel));
    CHECK(out.z >= 0.599f);
}

struct RayScenario {
    bool forwardHit = false;
    trainer::Vec3 forwardPos{};
    trainer::Vec3 forwardNorm{};
    shvi_entity_ref forwardEntity{};
    bool downHit = false;
    trainer::Vec3 downPos{};
    trainer::Vec3 downNorm{};
    bool headroomBlocked = false;
    bool groundZValid = false;
    float groundZ = 0.0f;
    bool waterValid = false;
    float waterZ = -1000.0f;
    bool safeCoordValid = false;
    trainer::Vec3 safeCoord{};
};

RayScenario g_rayScenario;

std::uint64_t* RayAwareCallFn() {
    g_calls.push_back({g_hash, g_args});
    std::memset(g_ret, 0, sizeof(g_ret));
    if (g_hash == H("START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE")) {
        const float z0 = shvi_u2f(g_args[1]);
        const float z1 = shvi_u2f(g_args[3]);
        const float dz = z1 - z0;
        const float x0 = shvi_u2f(g_args[0] & 0xFFFFFFFFu), x1 = shvi_u2f(g_args[2] & 0xFFFFFFFFu);
        const float y0 = shvi_u2f(g_args[0] >> 32), y1 = shvi_u2f(g_args[2] >> 32);
        const float horiz2 = (x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0);
        if (dz < -100.0f && horiz2 < 1.0f) g_ret[0] = 2;       // downward ground probe
        else if (horiz2 < 2.0f && std::fabs(dz) < 3.0f) g_ret[0] = 3;  // headroom / waist clearance check
        else g_ret[0] = 1;                                     // forward aim probe
        return g_ret;
    }
    if (g_hash == H("GET_SHAPE_TEST_RESULT")) {
        const auto kind = static_cast<int>(g_args[0]);
        auto* hitOut = reinterpret_cast<std::int32_t*>(static_cast<std::uintptr_t>(g_args[1]));
        auto* endOut = reinterpret_cast<trainer::Vec3*>(static_cast<std::uintptr_t>(g_args[2]));
        auto* normOut = reinterpret_cast<trainer::Vec3*>(static_cast<std::uintptr_t>(g_args[3]));
        auto* entOut = reinterpret_cast<shvi_entity_ref*>(static_cast<std::uintptr_t>(g_args[4]));
        CHECK((reinterpret_cast<std::uintptr_t>(endOut) & 15u) == 0);
        CHECK((reinterpret_cast<std::uintptr_t>(normOut) & 15u) == 0);
        CHECK((reinterpret_cast<std::uintptr_t>(entOut) & 15u) == 0);
        bool didHit = false;
        if (kind == 1 && g_rayScenario.forwardHit) {
            didHit = true;
            *endOut = g_rayScenario.forwardPos;
            *normOut = g_rayScenario.forwardNorm;
            if (entOut) *entOut = g_rayScenario.forwardEntity;
        } else if (kind == 2 && g_rayScenario.downHit) {
            didHit = true;
            *endOut = g_rayScenario.downPos;
            *normOut = g_rayScenario.downNorm;
        } else if (kind == 3 && g_rayScenario.headroomBlocked) {
            didHit = true;
            *endOut = trainer::V(0, 0, 11.0f);
            *normOut = trainer::V(0, 0, -1.0f);
        }
        *hitOut = didHit ? 1 : 0;
        g_ret[0] = 2;
        return g_ret;
    }
    if (g_hash == H("GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD")) {
        if (g_rayScenario.groundZValid) {
            auto* zOut = reinterpret_cast<float*>(static_cast<std::uintptr_t>(g_args[2]));
            auto* nOut = reinterpret_cast<trainer::Vec3*>(static_cast<std::uintptr_t>(g_args[3]));
            CHECK((reinterpret_cast<std::uintptr_t>(nOut) & 15u) == 0);
            *zOut = g_rayScenario.groundZ;
            *nOut = trainer::V(0, 0, 1);
            g_ret[0] = 1;
        }
        return g_ret;
    }
    if (g_hash == H("GET_WATER_HEIGHT")) {
        if (g_rayScenario.waterValid) {
            auto* wOut = reinterpret_cast<float*>(static_cast<std::uintptr_t>(g_args[2]));
            *wOut = g_rayScenario.waterZ;
            g_ret[0] = 1;
        }
        return g_ret;
    }
    if (g_hash == H("GET_SAFE_COORD_FOR_PED")) {
        if (g_rayScenario.safeCoordValid) {
            auto* pOut = reinterpret_cast<trainer::Vec3*>(static_cast<std::uintptr_t>(g_args[3]));
            CHECK((reinterpret_cast<std::uintptr_t>(pOut) & 15u) == 0);
            *pOut = g_rayScenario.safeCoord;
            g_ret[0] = 1;
        }
        return g_ret;
    }
    if (auto it = g_results.find(g_hash); it != g_results.end())
        for (std::size_t i = 0; i < it->second.size() && i < 4; ++i) g_ret[i] = it->second[i];
    return g_ret;
}

void TestFreecamZipAndSafeLand() {
    Fixture fx;
    fx.api.native_call = RayAwareCallFn;
    g_bound.insert(H("VI_CREATE_CAM"));
    g_bound.insert(H("VI_DESTROY_CAM"));
    g_bound.insert(H("VI_RENDER_SCRIPT_CAMS"));
    g_bound.insert(H("VI_DISABLE_FREECAM_CONTROLS"));
    g_bound.insert(H("VI_DISABLE_WEAPON_WHEEL"));
    g_bound.insert(H("VI_SET_MINIMAP_VISIBLE"));

    g_results[H("VI_CREATE_CAM")] = {1};
    g_results[H("IS_CAM_RENDERING")] = {1};
    g_results[H("GET_GAMEPLAY_CAM_COORD")] = {PackXY(0.0f, 0.0f), F(20.0f)};
    g_results[H("GET_GAMEPLAY_CAM_ROT")] = {PackXY(0.0f, 0.0f), F(0.0f)};
    g_results[H("GET_GAMEPLAY_CAM_FOV")] = {F(55.0f)};

    fx.t.DisableWeaponWheel();
    CHECK(Count("VI_DISABLE_WEAPON_WHEEL") == 1);

    CHECK(fx.t.Set("tp.freecam", true));

    // 1) R1+A Zip-to-crosshair glides smoothly to 2 m before hit without exiting freecam.
    g_rayScenario = RayScenario{};
    g_rayScenario.forwardHit = true;
    g_rayScenario.forwardPos = trainer::V(0.0f, 100.0f, 20.0f);
    g_rayScenario.forwardNorm = trainer::V(0.0f, -1.0f, 0.0f);
    trainer::Trainer::FreecamInput in{};
    in.r1Held = true;
    in.zipRequested = true;
    fx.t.SetFreecamInput(in);
    fx.Frame(16);
    CHECK(fx.t.Find("tp.freecam")->on);
    CHECK(fx.t.GetFreecamHudState().toast == "ZIP 98m");
    in.zipRequested = false;
    fx.t.SetFreecamInput(in);
    for (int i = 0; i < 6; ++i) fx.Frame(80);
    const Call* setCam = Last("SET_CAM_COORD");
    CHECK(setCam && setCam->args.size() >= 3 && std::fabs(shvi_u2f(setCam->args[1] >> 32) - 98.0f) < 0.25f);
    CHECK(fx.t.Find("tp.freecam")->on);

    // 2) R1+B over water aborts landing and stays in freecam.
    g_rayScenario.downHit = true;
    g_rayScenario.downPos = trainer::V(0.0f, 98.0f, 10.0f);
    g_rayScenario.downNorm = trainer::V(0.0f, 0.0f, 1.0f);
    g_rayScenario.waterValid = true;
    g_rayScenario.waterZ = 12.0f;
    in.landRequested = true;
    fx.t.SetFreecamInput(in);
    fx.Frame(16);
    CHECK(fx.t.Find("tp.freecam")->on);
    CHECK(fx.t.GetFreecamHudState().toast == "UNSAFE: WATER");

    // 3) R1+B inside an obstruction without safe coord aborts landing and stays in freecam.
    g_rayScenario.waterValid = false;
    g_rayScenario.headroomBlocked = true;
    in.landRequested = true;
    fx.t.SetFreecamInput(in);
    fx.Frame(16);
    CHECK(fx.t.Find("tp.freecam")->on);
    CHECK(fx.t.GetFreecamHudState().toast == "UNSAFE SPOT");

    // 4) Clear landing lands safely, zeros velocity, exits freecam, suppresses weapon wheel on exit, holds invincible 1.5s, then restores.
    g_rayScenario.headroomBlocked = false;
    const int wheelBeforeLandExit = Count("VI_DISABLE_WEAPON_WHEEL");
    in.landRequested = true;
    fx.t.SetFreecamInput(in);
    fx.Frame(16);
    CHECK(!fx.t.Find("tp.freecam")->on);
    CHECK(Count("VI_DISABLE_WEAPON_WHEEL") == wheelBeforeLandExit + 1);
    CHECK(fx.t.GetFreecamHudState().toast == "LANDED");
    const Call* landPos = Last("SET_ENTITY_COORDS_NO_OFFSET");
    CHECK(landPos && landPos->args.size() >= 4 && std::fabs(shvi_u2f(landPos->args[3]) - 11.05f) < 0.05f);
    CHECK(Count("SET_ENTITY_VELOCITY") >= 1);
    const Call* invBefore = Last("SET_ENTITY_INVINCIBLE");
    CHECK(invBefore && invBefore->args[2] == 1);
    fx.Frame(500);
    CHECK(Last("SET_ENTITY_INVINCIBLE")->args[2] == 1);
    fx.Frame(1100);
    CHECK(Last("SET_ENTITY_INVINCIBLE")->args[2] == 0);

    // 5) Direct toggle exit also suppresses weapon wheel on the exit frame.
    CHECK(fx.t.Set("tp.freecam", true));
    fx.Frame(16);
    const int wheelBeforeToggleExit = Count("VI_DISABLE_WEAPON_WHEEL");
    CHECK(fx.t.Set("tp.freecam", false));
    CHECK(Count("VI_DISABLE_WEAPON_WHEEL") == wheelBeforeToggleExit + 1);
}

void TestFreecamChordOrdering() {
    // 1) Holding L1 first and then pressing R1 (switching weapon wheel to items tab) must NOT toggle or suppress.
    {
        trainer::Trainer::FreecamChordState s{};
        auto r1 = s.Step(false, true, 100);   // L1 down
        CHECK(!r1.toggleRequested && !r1.suppressWeaponWheel && !r1.r1ActionAllowed);
        auto r2 = s.Step(true, true, 116);    // R1 pressed while L1 already held
        CHECK(!r2.toggleRequested && !r2.suppressWeaponWheel && !r2.r1ActionAllowed);
        auto r3 = s.Step(false, true, 200);   // release R1 while L1 held
        CHECK(!r3.toggleRequested && !r3.suppressWeaponWheel && !r3.r1ActionAllowed);
        auto r4 = s.Step(false, false, 250);  // release L1
        CHECK(!r4.toggleRequested && !r4.suppressWeaponWheel && !r4.r1ActionAllowed);
    }

    // 2) Pressing R1 and L1 simultaneously on the same frame must NOT toggle or suppress.
    {
        trainer::Trainer::FreecamChordState s{};
        auto r = s.Step(true, true, 1000);
        CHECK(!r.toggleRequested && !r.suppressWeaponWheel && !r.r1ActionAllowed);
    }

    // 3) Holding R1 first and then pressing L1 toggles Freecam, ignores R1 actions until R1 release,
    //    and suppresses weapon wheel until L1 release and cooldown expiry.
    {
        trainer::Trainer::FreecamChordState s{};
        auto r1 = s.Step(true, false, 1000);   // R1 held alone
        CHECK(!r1.toggleRequested && r1.suppressWeaponWheel && r1.r1ActionAllowed);

        auto r2 = s.Step(true, true, 1016);    // L1 pressed while R1 armed -> toggle!
        CHECK(r2.toggleRequested && r2.suppressWeaponWheel && !r2.r1ActionAllowed);

        auto r3 = s.Step(true, true, 1032);    // held -> no repeat toggle
        CHECK(!r3.toggleRequested && r3.suppressWeaponWheel && !r3.r1ActionAllowed);

        auto r4 = s.Step(true, false, 1050);   // L1 released while R1 still held -> R1 remains ignored!
        CHECK(!r4.toggleRequested && r4.suppressWeaponWheel && !r4.r1ActionAllowed);

        auto r5 = s.Step(false, false, 1100);  // R1 released -> within 450 ms window
        CHECK(!r5.toggleRequested && r5.suppressWeaponWheel && !r5.r1ActionAllowed);

        auto r6 = s.Step(true, false, 1120);   // R1 pressed fresh -> allowed again
        CHECK(!r6.toggleRequested && r6.suppressWeaponWheel && r6.r1ActionAllowed);
    }

    // 4) Releasing R1 before L1 after a toggle keeps suppressing weapon wheel until L1 is released AND 450ms elapses.
    {
        trainer::Trainer::FreecamChordState s{};
        s.Step(true, false, 2000);
        auto tog = s.Step(true, true, 2016);
        CHECK(tog.toggleRequested);
        auto holdLb = s.Step(false, true, 2700);  // past 450 ms window, L1 still held
        CHECK(holdLb.suppressWeaponWheel);
        auto relLb = s.Step(false, false, 2716);
        CHECK(!relLb.suppressWeaponWheel);
    }
}

void TestTextInputInfrastructureAndClipboardSeam() {
    Fixture fx;
    g_bound.insert(H("VI_DISABLE_FREECAM_CONTROLS"));
    std::string clip = "hello";
    fx.t.SetClipboard([&] { return clip; }, [&](const std::string& s) { clip = s; return true; });
    CHECK(fx.t.GetClipboardText() == "hello");
    CHECK(fx.t.SetClipboardText("world") && clip == "world");

    fx.t.DisableTextInputControls();
    CHECK(Count("VI_DISABLE_FREECAM_CONTROLS") == 1);
    CHECK(Count("DISABLE_CONTROL_ACTION") == 10);  // 5 controls * 2 groups
}

void TestFreecamBoundsSyncAndStreamingFocus() {
    Fixture fx;
    g_bound.insert(H("VI_CREATE_CAM"));
    g_bound.insert(H("VI_DESTROY_CAM"));
    g_bound.insert(H("VI_RENDER_SCRIPT_CAMS"));
    g_bound.insert(H("VI_DISABLE_FREECAM_CONTROLS"));
    g_bound.insert(H("VI_SET_MINIMAP_VISIBLE"));
    g_results[H("VI_CREATE_CAM")] = {1};
    g_results[H("IS_CAM_RENDERING")] = {1};
    g_results[H("GET_GAMEPLAY_CAM_COORD")] = {PackXY(-16200.0f, 0.0f), F(-360.0f)};
    g_results[H("GET_GAMEPLAY_CAM_ROT")] = {PackXY(0.0f, 0.0f), F(0.0f)};
    g_results[H("GET_GAMEPLAY_CAM_FOV")] = {F(55.0f)};

    CHECK(fx.t.Set("tp.freecam", true));

    // Widen bounds: fly down below -190 m and west beyond -15000 m
    trainer::Trainer::FreecamInput in{};
    in.right = -1.0f;
    in.up = -1.0f;
    in.speedMul = 4.0f;
    fx.t.SetFreecamInput(in);
    for (int i = 0; i < 6; ++i) fx.Frame(50);
    const Call* camLow = Last("SET_CAM_COORD");
    CHECK(camLow && camLow->args.size() >= 3);
    const float camX = shvi_u2f(camLow->args[1] & 0xFFFFFFFFu);
    const float camZ = shvi_u2f(camLow->args[2]);
    CHECK(camX < -16220.0f && camZ < -365.0f);

    // MoveTo / tp.go while freecam is ON updates both entity and camera without snapping back
    in = {};
    fx.t.SetFreecamInput(in);
    fx.t.Find("tp.x")->f = -2639.1f;
    fx.t.Find("tp.y")->f = -4149.2f;
    fx.t.Find("tp.z")->f = -10.4f;
    CHECK(fx.t.Activate("tp.go"));
    const Call* camTp = Last("SET_CAM_COORD");
    CHECK(camTp && std::fabs(shvi_u2f(camTp->args[1] & 0xFFFFFFFFu) + 2639.1f) < 0.1f &&
          std::fabs(shvi_u2f(camTp->args[2]) + 10.4f) < 0.1f);
    fx.Frame(16);
    camTp = Last("SET_CAM_COORD");
    CHECK(camTp && std::fabs(shvi_u2f(camTp->args[1] & 0xFFFFFFFFu) + 2639.1f) < 0.1f);

    // Streaming focus tracks freecam position and clears on off / freecam exit
    CHECK(fx.t.Set("tp.focus", true));
    fx.Frame(260);
    const Call* foc = Last("SET_FOCUS_POS_AND_VEL");
    CHECK(foc && foc->args.size() >= 2 && std::fabs(shvi_u2f(foc->args[0] & 0xFFFFFFFFu) + 2639.1f) < 0.1f);
    CHECK(Count("SET_HD_AREA") >= 1);

    CHECK(fx.t.Activate("tp.loadsphere"));
    CHECK(Count("NEW_LOAD_SCENE_START_SPHERE") == 1);
    CHECK(fx.t.Activate("tp.loadspherestop"));
    CHECK(Count("NEW_LOAD_SCENE_STOP") == 1);

    CHECK(fx.t.Set("tp.freecam", false));
    CHECK(!fx.t.Find("tp.focus")->on && Count("CLEAR_FOCUS") >= 1 && Count("CLEAR_HD_AREA") >= 1);
}

void TestCoordinateTextInputClipboardAndBookmarks() {
    using T = trainer::Trainer;
    trainer::Vec3 p{};
    float hd = 0.0f;
    bool hasH = false;

    CHECK(T::ParseCoords("-2639.1, -4149.2, -5.3", &p, &hd, &hasH));
    CHECK(std::fabs(p.x + 2639.1f) < 0.01f && std::fabs(p.y + 4149.2f) < 0.01f &&
          std::fabs(p.z + 5.3f) < 0.01f && !hasH);
    CHECK(T::ParseCoords("X: -5671.6 Y: -1640.0 Z: 5.0", &p, &hd, &hasH));
    CHECK(std::fabs(p.x + 5671.6f) < 0.01f && std::fabs(p.z - 5.0f) < 0.01f && !hasH);
    CHECK(T::ParseCoords("(100.5 -200.25 12.5 90.0)", &p, &hd, &hasH));
    CHECK(hasH && std::fabs(hd - 90.0f) < 0.01f);
    CHECK(!T::ParseCoords("1.0, 2.0", &p));
    CHECK(!T::ParseCoords("abc 1 2 3", &p));
    CHECK(!T::ParseCoords("30000, 0, 0", &p));

    const std::string bmPath = "test_bookmarks_tmp.ini";
    std::remove(bmPath.c_str());
    if (std::FILE* f = std::fopen(bmPath.c_str(), "w")) {
        std::fprintf(f, "[Bunkers]\nTroposcatter=-2639.1,-4149.2,-10.4,180.0\n# comment\n");
        std::fclose(f);
    }

    Fixture fx;
    std::string clip;
    fx.t.SetClipboard([&] { return clip; }, [&](const std::string& s) { clip = s; return true; });
    fx.t.SetBookmarkFile(bmPath);
    CHECK(fx.t.Find("tp.bookmark")->options.size() == 1);
    CHECK(fx.t.Find("tp.bookmark")->options[0] == "Bunkers: Troposcatter");
    CHECK(fx.t.Activate("tp.bookmark_go"));
    const Call* setBm = Last("SET_ENTITY_COORDS");
    CHECK(setBm && setBm->args.size() >= 4 && std::fabs(shvi_u2f(setBm->args[2] & 0xFFFFFFFFu) + 2639.1f) < 0.05f &&
          std::fabs(shvi_u2f(setBm->args[3]) + 10.4f) < 0.05f);

    // Typed coordinate input
    fx.t.Find("tp.coords_text")->s = "1666.3 -2309.7 -30.0";
    CHECK(fx.t.Activate("tp.coords_text"));
    const Call* setTyped = Last("SET_ENTITY_COORDS");
    CHECK(setTyped && std::fabs(shvi_u2f(setTyped->args[2] & 0xFFFFFFFFu) - 1666.3f) < 0.1f &&
          std::fabs(shvi_u2f(setTyped->args[3]) + 30.0f) < 0.1f);

    // Copy current coords & Paste & Go
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(55.5f, -66.5f), F(12.25f)};
    CHECK(fx.t.Activate("tp.copy_coords"));
    CHECK(clip == "55.50, -66.50, 12.25");
    clip = "-2953.4, -6370.3, 2.1";
    CHECK(fx.t.Activate("tp.paste_go"));
    const Call* setClip = Last("SET_ENTITY_COORDS");
    CHECK(setClip && std::fabs(shvi_u2f(setClip->args[2] & 0xFFFFFFFFu) + 2953.4f) < 0.1f);

    // Save bookmark & reload
    fx.t.Find("tp.bookmark_add")->s = "Key_Lento_Lab";
    CHECK(fx.t.Activate("tp.bookmark_add"));
    CHECK(fx.t.Find("tp.bookmark")->options.size() == 2);
    CHECK(fx.t.Activate("tp.bookmark_reload"));
    CHECK(fx.t.Find("tp.bookmark")->options.size() == 2);
    std::remove(bmPath.c_str());
}

void TestInteriorsEntitySetsRoomsAndIpls() {
    using T = trainer::Trainer;
    std::uint32_t h32 = 0;
    std::uint64_t h64 = 0;
    bool hex = false;
    CHECK(T::ParseNameOrHash32("bunker_props", &h32, &hex) && !hex && h32 == trainer::HashName32("bunker_props"));
    CHECK(T::ParseNameOrHash32("0x1234ABCD", &h32, &hex) && hex && h32 == 0x1234ABCDu);
    CHECK(T::ParseNameOrHash64("0x1122334455667788", &h64, &hex) && hex && h64 == 0x1122334455667788ull);
    CHECK(trainer::HashName64("global") == 0x0691181643BACE08ull);
    CHECK(trainer::HashName64("int_ufo_1") == 0x6AFCA55267D0977Aull);
    CHECK(trainer::HashName64("INT_UFO_1_GFA_BESPOKE") == 0x8ECC3F36B406A440ull);
    CHECK(trainer::HashName64("ky46_cnv_1_gf") == 0x10297E70703827BAull);
    CHECK(T::ParseNameOrHash64("int_ufo_1_gfa_bespoke", &h64, &hex) && !hex && h64 == 0x8ECC3F36B406A440ull);
    CHECK(!T::ParseNameOrHash32("  ", &h32));
    CHECK(!T::ParseNameOrHash32("0x1122334455", &h32));

    // Check experimental gate: interior/ES/room features are corroborated (usable without experimental); IPLs are gated!
    {
        Fixture safe(true, false);
        CHECK(safe.t.Usable(*safe.t.Find("int.info")));
        CHECK(safe.t.Usable(*safe.t.Find("int.pin")));
        CHECK(safe.t.Usable(*safe.t.Find("int.find_type")));
        CHECK(safe.t.Usable(*safe.t.Find("int.es_activate")));
        CHECK(safe.t.Usable(*safe.t.Find("int.room_force")));
        CHECK(safe.t.Usable(*safe.t.Find("int.retain")));
        CHECK(!safe.t.Usable(*safe.t.Find("int.ipl_request")));
        CHECK(!safe.t.Usable(*safe.t.Find("int.ipl_remove")));
        CHECK(!safe.t.Usable(*safe.t.Find("int.ipl_check")));
        CHECK(!safe.t.Usable(*safe.t.Find("world.calmwater")));
        CHECK(!safe.t.Usable(*safe.t.Find("world.waterstrength")));
    }

    Fixture fx;
    static trainer::Vec3 fakeOrig{-5671.6f, -1640.0f, 5.0f};
    static std::uint32_t fakeNameHash = 0xCAFEBABEu;
    fx.api.native_call = [](void) -> std::uint64_t* {
        g_calls.push_back({g_hash, g_args});
        std::memset(g_ret, 0, sizeof(g_ret));
        if (g_hash == H("GET_INTERIOR_LOCATION_AND_NAMEHASH")) {
            auto* posOut = reinterpret_cast<trainer::Vec3*>(static_cast<std::uintptr_t>(g_args[1]));
            auto* hashOut = reinterpret_cast<std::uint32_t*>(static_cast<std::uintptr_t>(g_args[2]));
            CHECK((reinterpret_cast<std::uintptr_t>(posOut) & 15u) == 0);
            *posOut = fakeOrig;
            *hashOut = fakeNameHash;
            return g_ret;
        }
        if (auto it = g_results.find(g_hash); it != g_results.end())
            for (std::size_t i = 0; i < it->second.size() && i < 4; ++i) g_ret[i] = it->second[i];
        return g_ret;
    };
    g_results[H("GET_INTERIOR_AT_COORDS")] = {2050};
    g_results[H("IS_VALID_INTERIOR")] = {1};
    g_results[H("IS_INTERIOR_READY")] = {1};
    g_results[H("GET_ROOM_KEY_FROM_ENTITY")] = {0x99887766u};

    CHECK(fx.t.Activate("int.info"));
    CHECK(Count("GET_INTERIOR_LOCATION_AND_NAMEHASH") == 1);
    CHECK(g_log.size() >= 2 && g_log[g_log.size() - 2].find("interior probe") != std::string::npos);
    CHECK(!g_log.empty() && g_log.back().find("interior 2050") != std::string::npos);

    CHECK(fx.t.Activate("int.pin"));
    CHECK(Last("PIN_INTERIOR_IN_MEMORY")->args[0] == 2050);
    CHECK(fx.t.Activate("int.unpin"));
    CHECK(Last("UNPIN_INTERIOR")->args[0] == 2050);

    // Entity sets
    fx.t.Find("int.es_name")->s = "bunker_lab_props";
    g_results[H("IS_INTERIOR_ENTITY_SET_ACTIVE")] = {1};
    CHECK(fx.t.Activate("int.es_activate"));
    const Call* esAct = Last("ACTIVATE_INTERIOR_ENTITY_SET");
    CHECK(esAct && esAct->args == (std::vector<std::uint64_t>{2050, trainer::HashName32("bunker_lab_props"), 0, 1}));
    CHECK(fx.t.Activate("int.es_deactivate"));
    const Call* esDeact = Last("DEACTIVATE_INTERIOR_ENTITY_SET");
    CHECK(esDeact && esDeact->args == (std::vector<std::uint64_t>{2050, trainer::HashName32("bunker_lab_props"), 1}));
    CHECK(fx.t.Activate("int.es_check"));
    CHECK(fx.t.GetFreecamHudState().toast == "ES ACTIVE");

    // Rooms
    fx.t.Find("int.room_name")->s = "0x11223344";
    CHECK(fx.t.Activate("int.room_force"));
    const Call* rf = Last("FORCE_ROOM_FOR_ENTITY");
    CHECK(rf && rf->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 2050, 0x11223344u}));
    CHECK(fx.t.Activate("int.room_clear"));
    CHECK(Last("CLEAR_ROOM_FOR_ENTITY")->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi}));

    // Type-key lookup (64-bit) + pinned fallback when auto getters return 0
    g_results[H("GET_INTERIOR_AT_COORDS")] = {0};
    g_results[H("GET_INTERIOR_FROM_PRIMARY_VIEW")] = {0};
    g_results[H("GET_INTERIOR_FROM_COLLISION")] = {0};
    g_results[H("GET_INTERIOR_FROM_ENTITY")] = {0};
    g_results[H("GET_INTERIOR_AT_COORDS_WITH_TYPE")] = {3099};
    fx.t.Find("int.type_key")->s = "0x6AFCA55267D0977A";
    CHECK(fx.t.Activate("int.find_type"));
    const Call* byType = Last("GET_INTERIOR_AT_COORDS_WITH_TYPE");
    CHECK(byType && byType->args.size() == 3 && byType->args[2] == 0x6AFCA55267D0977Aull);
    CHECK(Last("PIN_INTERIOR_IN_MEMORY")->args[0] == 3099);

    // Pinned interior fallback feeds inspect, entity sets, force room, retain, and status badge
    CHECK(fx.t.Activate("int.info"));
    CHECK(!g_log.empty() && g_log.back().find("interior 3099") != std::string::npos);
    CHECK(fx.t.Activate("int.es_activate"));
    CHECK(Last("ACTIVATE_INTERIOR_ENTITY_SET")->args[0] == 3099);
    CHECK(fx.t.Activate("int.room_force"));
    CHECK(Last("FORCE_ROOM_FOR_ENTITY")->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 3099, 0x11223344u}));
    CHECK(fx.t.Activate("int.retain"));
    CHECK(Last("RETAIN_ENTITY_IN_INTERIOR")->args == (std::vector<std::uint64_t>{kPed.lo, kPed.hi, 3099}));
    fx.t.settings.showStatus = true;
    fx.Frame();
    CHECK(fx.t.Status().find("[INT 3099* R:99887766]") != std::string::npos);
    fx.t.settings.showStatus = false;

    CHECK(fx.t.Activate("int.unpin"));
    CHECK(Last("UNPIN_INTERIOR")->args[0] == 3099);
    CHECK(fx.t.Activate("int.es_activate"));
    CHECK(fx.t.GetFreecamHudState().toast == "NO INTERIOR");

    // Collision fallback when primary and coords return 0
    g_results[H("GET_INTERIOR_FROM_COLLISION")] = {4011};
    CHECK(fx.t.Activate("int.info"));
    CHECK(!g_log.empty() && g_log.back().find("interior 4011") != std::string::npos);
    g_results[H("GET_INTERIOR_FROM_COLLISION")] = {0};

    // Negative signed int32 interior handle is accepted when IS_VALID_INTERIOR is true
    const std::uint64_t negHandle = static_cast<std::uint64_t>(static_cast<std::uint32_t>(-42));
    g_results[H("GET_INTERIOR_AT_COORDS_WITH_TYPE")] = {negHandle};
    CHECK(fx.t.Activate("int.find_type"));
    CHECK(static_cast<std::int32_t>(Last("PIN_INTERIOR_IN_MEMORY")->args[0]) == -42);
    CHECK(fx.t.Activate("int.retain"));
    CHECK(static_cast<std::int32_t>(Last("RETAIN_ENTITY_IN_INTERIOR")->args[2]) == -42);
    CHECK(fx.t.Activate("int.unpin"));

    // IPLs (auto-detected name / 64-bit hash + ipls.txt sections/labels + last-requested fallback)
    CHECK(fx.t.Find("int.ipl_mode") == nullptr);
    const std::string iplPath = "test_ipls_tmp.txt";
    std::remove(iplPath.c_str());
    if (std::FILE* fp = std::fopen(iplPath.c_str(), "w")) {
        std::fprintf(fp, "# comment\nma_mar02_bkr2b\n0xDEAD0001CAFE0002\n[Hidden]\nUFO=0x6AFCA55267D0977A\n");
        std::fclose(fp);
    }
    fx.t.SetIplFile(iplPath);
    CHECK(fx.t.Find("int.ipl_list")->options.size() == 3);
    CHECK(fx.t.Find("int.ipl_list")->options[0] == "ma_mar02_bkr2b");
    CHECK(fx.t.Find("int.ipl_list")->options[1] == "0xDEAD0001CAFE0002");
    CHECK(fx.t.Find("int.ipl_list")->options[2] == "Hidden: UFO");
    fx.t.Find("int.ipl_list")->i = 2;
    CHECK(fx.t.Activate("int.ipl_list"));
    CHECK(fx.t.Find("int.ipl_name")->s == "0x6AFCA55267D0977A");
    CHECK(fx.t.Activate("int.ipl_request"));
    CHECK(Last("REQUEST_IPL_HASH")->args[0] == 0x6AFCA55267D0977Aull);
    fx.t.Find("int.ipl_list")->i = 0;
    CHECK(fx.t.Activate("int.ipl_list"));
    CHECK(fx.t.Find("int.ipl_name")->s == "ma_mar02_bkr2b");

    // Plain name auto-detects MurmurHash3 64-bit across check, request, and remove
    g_results[H("IS_IPL_ACTIVE_HASH")] = {1};
    CHECK(fx.t.Activate("int.ipl_check"));
    CHECK(Last("IS_IPL_ACTIVE_HASH")->args[0] == trainer::HashName64("ma_mar02_bkr2b"));
    CHECK(fx.t.Activate("int.ipl_request"));
    CHECK(Last("REQUEST_IPL_HASH")->args[0] == trainer::HashName64("ma_mar02_bkr2b"));
    const std::size_t beforeRem = Count("REMOVE_IPL");
    CHECK(fx.t.Activate("int.ipl_remove"));
    CHECK(Count("REMOVE_IPL") == beforeRem + 1);
    CHECK(Last("REMOVE_IPL")->args[0] == trainer::HashName64("ma_mar02_bkr2b"));

    // Plain-text type key also hashes with MurmurHash3 64-bit
    g_results[H("GET_INTERIOR_AT_COORDS_WITH_TYPE")] = {3100};
    fx.t.Find("int.type_key")->s = "int_ufo_1_gfa_bespoke";
    CHECK(fx.t.Activate("int.find_type"));
    CHECK(Last("GET_INTERIOR_AT_COORDS_WITH_TYPE")->args[2] == 0x8ECC3F36B406A440ull);
    CHECK(fx.t.Activate("int.unpin"));

    // 64-bit hex auto-detects 64-bit hash across check, request, and remove
    fx.t.Find("int.ipl_name")->s = "0xDEAD0001CAFE0002";
    CHECK(fx.t.Activate("int.ipl_check"));
    CHECK(Last("IS_IPL_ACTIVE_HASH")->args[0] == 0xDEAD0001CAFE0002ull);
    CHECK(fx.t.Activate("int.ipl_request"));
    CHECK(Last("REQUEST_IPL_HASH")->args[0] == 0xDEAD0001CAFE0002ull);
    CHECK(fx.t.Activate("int.ipl_remove"));
    CHECK(Count("REMOVE_IPL") == beforeRem + 2);
    CHECK(Last("REMOVE_IPL")->args[0] == 0xDEAD0001CAFE0002ull);

    // Clearing int.ipl_name falls back to the last requested IPL on REMOVE_IPL
    fx.t.Find("int.ipl_name")->s = "0x738F4D2478EA3E52";
    CHECK(fx.t.Activate("int.ipl_request"));
    fx.t.Find("int.ipl_name")->s.clear();
    CHECK(fx.t.Activate("int.ipl_remove"));
    CHECK(Count("REMOVE_IPL") == beforeRem + 3);
    CHECK(Last("REMOVE_IPL")->args[0] == 0x738F4D2478EA3E52ull);

    std::remove(iplPath.c_str());
}

void TestFreecamLightAndWaterControls() {
    Fixture fx;
    g_bound.insert(H("VI_CREATE_CAM"));
    g_bound.insert(H("VI_DESTROY_CAM"));
    g_bound.insert(H("VI_RENDER_SCRIPT_CAMS"));
    g_bound.insert(H("VI_DISABLE_FREECAM_CONTROLS"));
    g_bound.insert(H("VI_SET_MINIMAP_VISIBLE"));
    g_results[H("VI_CREATE_CAM")] = {1};
    g_results[H("IS_CAM_RENDERING")] = {1};
    g_results[H("GET_GAMEPLAY_CAM_COORD")] = {PackXY(100.0f, 200.0f), F(-50.0f)};
    g_results[H("GET_GAMEPLAY_CAM_ROT")] = {PackXY(0.0f, 0.0f), F(0.0f)};
    g_results[H("GET_GAMEPLAY_CAM_FOV")] = {F(55.0f)};
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(10.0f, 20.0f), F(30.0f)};

    // On foot: uses ped position + 1.2m Z
    fx.t.Find("tp.light_range")->f = 60.0f;
    fx.t.Find("tp.light_intensity")->f = 8.0f;
    CHECK(fx.t.Set("tp.light", true));
    const Call* l0 = Last("DRAW_LIGHT_WITH_RANGE");
    CHECK(l0 && l0->args == (std::vector<std::uint64_t>{PackXY(10.0f, 20.0f), F(31.2f), 255, 248, 235, F(60.0f), F(8.0f)}));

    // In freecam: follows freecamPos_ per frame
    CHECK(fx.t.Set("tp.freecam", true));
    fx.Frame(16);
    const Call* l1 = Last("DRAW_LIGHT_WITH_RANGE");
    CHECK(l1 && l1->args.size() == 7 && l1->args[0] == PackXY(100.0f, 200.0f) && l1->args[1] == F(-50.0f));
    CHECK(fx.t.Set("tp.freecam", false));
    CHECK(fx.t.Set("tp.light", false));

    // Water controls
    CHECK(fx.t.Set("world.calmwater", true));
    CHECK(Last("SET_CALMED_WAVE_HEIGHT_SCALER")->args[0] == F(0.0f));
    CHECK(fx.t.Set("world.calmwater", false));
    CHECK(Last("SET_CALMED_WAVE_HEIGHT_SCALER")->args[0] == F(1.0f));
    fx.t.Find("world.waterstrength")->f = 0.2f;
    CHECK(fx.t.Activate("world.waterstrength"));
    CHECK(Last("WATER_OVERRIDE_SET_STRENGTH")->args[0] == F(0.2f));
}

void TestAimEntityInspectorAndInteriorStatusBadge() {
    Fixture fx;
    fx.api.native_call = RayAwareCallFn;
    g_bound.insert(H("VI_CREATE_CAM"));
    g_bound.insert(H("VI_DESTROY_CAM"));
    g_bound.insert(H("VI_RENDER_SCRIPT_CAMS"));
    g_bound.insert(H("VI_DISABLE_FREECAM_CONTROLS"));
    g_bound.insert(H("VI_SET_MINIMAP_VISIBLE"));
    g_results[H("VI_CREATE_CAM")] = {1};
    g_results[H("IS_CAM_RENDERING")] = {1};
    g_results[H("GET_GAMEPLAY_CAM_COORD")] = {PackXY(0.0f, 0.0f), F(20.0f)};
    g_results[H("GET_GAMEPLAY_CAM_ROT")] = {PackXY(0.0f, 0.0f), F(0.0f)};
    g_results[H("GET_GAMEPLAY_CAM_FOV")] = {F(55.0f)};

    // Status pill interior badge + room key
    fx.t.settings.showStatus = true;
    g_results[H("GET_ENTITY_COORDS")] = {PackXY(-5671.6f, -1640.0f), F(5.0f)};
    g_results[H("GET_INTERIOR_FROM_PRIMARY_VIEW")] = {2050};
    g_results[H("IS_VALID_INTERIOR")] = {1};
    g_results[H("GET_ROOM_KEY_FROM_ENTITY")] = {0xABCD1234u};
    fx.Frame();
    CHECK(fx.t.Status().find("[INT 2050 R:ABCD1234]") != std::string::npos);

    // R1 aim preview populates entity type + 64-bit model key
    g_rayScenario = RayScenario{};
    g_rayScenario.forwardHit = true;
    g_rayScenario.forwardPos = trainer::V(0.0f, 45.0f, 20.0f);
    g_rayScenario.forwardNorm = trainer::V(0.0f, -1.0f, 0.0f);
    g_rayScenario.forwardEntity = shvi_entity_ref{0x9999, 0xAAAA};
    g_results[H("GET_ENTITY_MODEL")] = {0x1122334455667788ull};
    g_results[H("GET_ENTITY_TYPE")] = {3};  // OBJ

    CHECK(fx.t.Set("tp.freecam", true));
    trainer::Trainer::FreecamInput in{};
    in.r1Held = true;
    fx.t.SetFreecamInput(in);
    fx.Frame(150);
    const auto& hud = fx.t.GetFreecamHudState();
    CHECK(hud.hasAimHit && hud.hasAimEntity);
    CHECK(hud.aimEntityType == 3 && hud.aimModel == 0x1122334455667788ull);
    CHECK(std::fabs(hud.aimPos.y - 45.0f) < 0.05f);

    // Manual inspect action logs entity + sets toast
    CHECK(fx.t.Activate("misc.inspectaim"));
    CHECK(fx.t.GetFreecamHudState().toast == "OBJ 0x1122334455667788");
    CHECK(!g_log.empty() && g_log.back().find("aim OBJ") != std::string::npos);

    // Releasing R1 clears entity HUD state
    in.r1Held = false;
    fx.t.SetFreecamInput(in);
    fx.Frame(16);
    CHECK(!fx.t.GetFreecamHudState().hasAimHit && !fx.t.GetFreecamHudState().hasAimEntity);
}

void TestFreecamLookSpeedSlider() {
    Fixture fx(true, false);  // experimental OFF: tp.look_speed must still be usable by default
    g_bound.insert(H("VI_CREATE_CAM"));
    g_bound.insert(H("VI_DESTROY_CAM"));
    g_bound.insert(H("VI_RENDER_SCRIPT_CAMS"));
    g_bound.insert(H("VI_DISABLE_FREECAM_CONTROLS"));
    g_bound.insert(H("VI_SET_MINIMAP_VISIBLE"));
    g_results[H("VI_CREATE_CAM")] = {1};
    g_results[H("IS_CAM_RENDERING")] = {1};
    g_results[H("GET_GAMEPLAY_CAM_COORD")] = {PackXY(0.0f, 0.0f), F(20.0f)};
    g_results[H("GET_GAMEPLAY_CAM_ROT")] = {PackXY(0.0f, 0.0f), F(0.0f)};
    g_results[H("GET_GAMEPLAY_CAM_FOV")] = {F(55.0f)};

    trainer::Feature* ls = fx.t.Find("tp.look_speed");
    CHECK(ls != nullptr);
    CHECK(ls && !ls->guess && !ls->blocked && fx.t.Usable(*ls));
    CHECK(ls && std::fabs(ls->f - 1.45f) < 1e-4f);

    CHECK(fx.t.Set("tp.freecam", true));
    trainer::Trainer::FreecamInput in{};
    in.lookYaw = 1.0f;
    in.lookPitch = 1.0f;
    fx.t.SetFreecamInput(in);
    fx.Frame(33);  // dt = 0.033 s -> pitch +0.04785, yaw -0.04785
    const Call* r1 = Last("SET_CAM_ROT");
    CHECK(r1 && r1->args.size() >= 3);
    const float p1 = r1 ? shvi_u2f(r1->args[1] & 0xFFFFFFFFu) : 0.0f;
    const float y1 = r1 ? shvi_u2f(r1->args[2]) : 0.0f;
    CHECK(std::fabs(p1 - 1.45f * 0.033f) < 1e-4f);
    CHECK(std::fabs(y1 + 1.45f * 0.033f) < 1e-4f);

    // Increasing tp.look_speed to 2.90 scales look rotation 2x live while freecam is active
    if (ls) ls->f = 2.90f;
    fx.Frame(33);  // +0.0957
    const Call* r2 = Last("SET_CAM_ROT");
    CHECK(r2 && r2->args.size() >= 3);
    const float p2 = r2 ? shvi_u2f(r2->args[1] & 0xFFFFFFFFu) : 0.0f;
    const float y2 = r2 ? shvi_u2f(r2->args[2]) : 0.0f;
    CHECK(std::fabs((p2 - p1) - 2.90f * 0.033f) < 1e-4f);
    CHECK(std::fabs((y2 - y1) + 2.90f * 0.033f) < 1e-4f);
}

void TestTrainerIniDefaultsAndLoading() {
    const std::string iniPath = "test_trainer_tmp.ini";
    std::remove(iniPath.c_str());

    auto readAll = [](const std::string& path) {
        std::string out;
        if (std::FILE* fp = std::fopen(path.c_str(), "rb")) {
            char buf[256];
            while (std::size_t n = std::fread(buf, 1, sizeof(buf), fp)) out.append(buf, n);
            std::fclose(fp);
        }
        return out;
    };

    // 1) Missing file -> auto-creates default trainer.ini with exact 4 keys and reapply_ms last
    {
        Fixture fx(true, false);
        CHECK(fx.t.settings.showStatus);
        CHECK(!fx.t.settings.allowExperimental);
        CHECK(fx.t.settings.reapplyMs == 750);
        fx.t.SetConfigFile(iniPath);
        const std::string created = readAll(iniPath);
        const std::size_t p1 = created.find("show_status=1");
        const std::size_t p2 = created.find("allow_experimental=0");
        const std::size_t p3 = created.find("freecam_look_speed=1.45");
        const std::size_t p4 = created.find("reapply_ms=750");
        CHECK(p1 != std::string::npos && p2 != std::string::npos && p3 != std::string::npos && p4 != std::string::npos);
        CHECK(p1 < p2 && p2 < p3 && p3 < p4);
    }

    // 2) Custom file -> overrides startup defaults & stays read-only on in-game edits
    const std::string customIni =
        "# user defaults\n"
        "show_status=0\n"
        "allow_experimental=1 # unlock\n"
        "freecam_look_speed=1.80\n"
        "reapply_ms=500\n";
    if (std::FILE* fp = std::fopen(iniPath.c_str(), "wb")) {
        std::fwrite(customIni.data(), 1, customIni.size(), fp);
        std::fclose(fp);
    }
    {
        Fixture fx(true, false);
        CHECK(!fx.t.Usable(*fx.t.Find("int.ipl_remove")));
        fx.t.SetConfigFile(iniPath);
        CHECK(!fx.t.settings.showStatus);
        CHECK(fx.t.settings.allowExperimental);
        CHECK(fx.t.Usable(*fx.t.Find("int.ipl_remove")));
        CHECK(std::fabs(fx.t.Find("tp.look_speed")->f - 1.80f) < 1e-4f);
        CHECK(fx.t.settings.reapplyMs == 500);

        // Changing options in-game must NOT modify trainer.ini
        fx.t.settings.showStatus = true;
        fx.t.settings.allowExperimental = false;
        fx.t.settings.reapplyMs = 1200;
        fx.t.Find("tp.look_speed")->f = 0.75f;
        fx.Frame(16);
        CHECK(readAll(iniPath) == customIni);
    }

    // 3) Out-of-range values clamp cleanly
    if (std::FILE* fp = std::fopen(iniPath.c_str(), "wb")) {
        std::fprintf(fp, "freecam_look_speed=99.0\nreapply_ms=5\n");
        std::fclose(fp);
    }
    {
        Fixture fx(true, false);
        fx.t.SetConfigFile(iniPath);
        CHECK(std::fabs(fx.t.Find("tp.look_speed")->f - 3.0f) < 1e-4f);
        CHECK(fx.t.settings.reapplyMs == 100);
    }

    std::remove(iniPath.c_str());
}

void TestMenuSelectionRequiresConfirmToApply() {
    Fixture fx(true, false);
    shvi::ui::Menu menu("VI TRAINER");
    fx.t.BuildMenu(menu);
    menu.Handle(shvi::ui::Action::Open);

    auto moveTo = [&](std::string_view label) {
        const auto& items = menu.Current().Items();
        for (std::size_t k = 0; k < items.size(); ++k) {
            if (items[static_cast<std::size_t>(menu.Cursor())].label == label) return true;
            menu.Handle(shvi::ui::Action::Down);
        }
        return false;
    };

    // Time -> Hour & Preset: Right/Left previews without invoking SET_CLOCK_TIME; Select applies
    CHECK(moveTo("Time"));
    menu.Handle(shvi::ui::Action::Select);
    CHECK(moveTo("Hour"));
    menu.Handle(shvi::ui::Action::Right);
    menu.Handle(shvi::ui::Action::Right);
    CHECK(fx.t.Find("time.hour")->i == 14);
    CHECK(Count("SET_CLOCK_TIME") == 0);
    menu.Handle(shvi::ui::Action::Select);
    CHECK(Count("SET_CLOCK_TIME") == 1);
    CHECK(Last("SET_CLOCK_TIME")->args[0] == 14);

    CHECK(moveTo("Preset"));
    menu.Handle(shvi::ui::Action::Right);
    menu.Handle(shvi::ui::Action::Right);
    CHECK(fx.t.Find("time.preset")->i == 2);
    CHECK(Count("SET_CLOCK_TIME") == 1);
    menu.Handle(shvi::ui::Action::Select);
    CHECK(Count("SET_CLOCK_TIME") == 2);
    CHECK(Last("SET_CLOCK_TIME")->args[0] == 12);

    // Weather -> Weather choice requires Select to apply
    menu.Handle(shvi::ui::Action::Back);
    CHECK(moveTo("Weather"));
    menu.Handle(shvi::ui::Action::Select);
    CHECK(moveTo("Weather"));
    menu.Handle(shvi::ui::Action::Right);
    menu.Handle(shvi::ui::Action::Right);
    menu.Handle(shvi::ui::Action::Right);
    CHECK(fx.t.Find("weather.type")->i == 3);
    CHECK(Count("SET_WEATHER_TYPE") == 0);
    menu.Handle(shvi::ui::Action::Select);
    CHECK(Count("SET_WEATHER_TYPE") == 1);

    // Pure parameter slider (Look speed) has no onSelect callback
    menu.Handle(shvi::ui::Action::Back);
    CHECK(moveTo("Teleport"));
    menu.Handle(shvi::ui::Action::Select);
    CHECK(moveTo("Look speed (rad/s)"));
    CHECK(!menu.Current().Items()[static_cast<std::size_t>(menu.Cursor())].onSelect);
}

void TestV015DeferredFeatures() {
    // 1. ParseHashEntry uses 64-bit MurmurHash3_x64_128 for plain-text names & preserves explicit 0xHEX
    CHECK(trainer::ParseHashEntry("a_c_alligator_01") == 0xE16499EB1B7A6734ull);
    CHECK(trainer::ParseHashEntry("custom=0x1122334455667788") == 0x1122334455667788ull);
    CHECK(trainer::ParseHashEntry("  0x65A46D35B8A9CFAD  ") == 0x65A46D35B8A9CFADull);

    Fixture fx;
    struct Rec { std::uint32_t prog, off; std::vector<std::uint64_t> args; };
    static std::vector<Rec> scriptCalls;
    scriptCalls.clear();
    fx.t.SetScriptCall([] { return true; }, [](std::uint32_t p, std::uint32_t o, const std::uint64_t* a, std::uint32_t n, std::uint64_t* r, std::uint32_t rc) {
        scriptCalls.push_back({p, o, std::vector<std::uint64_t>(a, a + n)});
        if (r && rc) r[0] = 0x5678;
        return SHVI_OK;
    });
    fx.t.Refresh();

    // 2. Direct modal custom model input & custom spawn actions
    trainer::Feature* customModel = fx.t.Find("spawn.custom_model");
    CHECK(customModel && customModel->kind == trainer::Kind::Text && customModel->validate);
    CHECK(!customModel->validate("").valid);
    CHECK(!customModel->validate("0xZZZ").valid);
    CHECK(customModel->validate("a_c_alligator_01").valid);
    CHECK(customModel->validate("0x123456789ABCDEF0").valid);

    customModel->s = "a_c_alligator_01";
    CHECK(fx.t.Activate(*customModel));
    CHECK(fx.t.Activate("spawn.ped_custom"));
    CHECK(!scriptCalls.empty() && scriptCalls.back().off == 0x18247u &&
          scriptCalls.back().args[0] == 0xE16499EB1B7A6734ull);

    customModel->s = "0x123456789ABCDEF0";
    CHECK(fx.t.Activate(*customModel));
    CHECK(fx.t.Activate("spawn.object_custom"));
    CHECK(scriptCalls.back().off == 0x1BE38u &&
          scriptCalls.back().args[0] == 0x123456789ABCDEF0ull);

    trainer::Feature* vehCustom = fx.t.Find("spawn.vehicle_custom");
    CHECK(vehCustom && vehCustom->blocked && !fx.t.Activate(*vehCustom));

    // 3. Live freecam FOV slider (tp.fov) & quick reset (tp.fov_reset)
    g_bound.insert(H("VI_CREATE_CAM"));
    g_bound.insert(H("VI_DESTROY_CAM"));
    g_bound.insert(H("VI_RENDER_SCRIPT_CAMS"));
    g_bound.insert(H("VI_DISABLE_FREECAM_CONTROLS"));
    g_bound.insert(H("VI_SET_MINIMAP_VISIBLE"));
    g_results[H("VI_CREATE_CAM")] = {33};
    g_results[H("IS_CAM_RENDERING")] = {1};
    g_results[H("GET_GAMEPLAY_CAM_FOV")] = {F(62.0f)};
    g_results[H("GET_GAMEPLAY_CAM_COORD")] = {PackXY(10.0f, 20.0f), F(30.0f)};
    g_results[H("GET_GAMEPLAY_CAM_ROT")] = {PackXY(0.0f, 0.0f), F(0.0f)};
    CHECK(fx.t.Set("tp.freecam", true));
    fx.Frame();
    const Call* initFov = Last("SET_CAM_FOV");
    CHECK(initFov && initFov->args.size() >= 2 && std::fabs(shvi_u2f(initFov->args[1]) - 62.0f) < 0.05f);
    trainer::Feature* fovFeat = fx.t.Find("tp.fov");
    CHECK(fovFeat && std::fabs(fovFeat->f - 62.0f) < 0.05f);

    fovFeat->f = 35.0f;
    fx.Frame();
    const Call* liveFov = Last("SET_CAM_FOV");
    CHECK(liveFov && std::fabs(shvi_u2f(liveFov->args[1]) - 35.0f) < 0.05f);

    CHECK(fx.t.Activate("tp.fov_reset"));
    CHECK(std::fabs(fovFeat->f - 62.0f) < 0.05f);
    const Call* resetFov = Last("SET_CAM_FOV");
    CHECK(resetFov && std::fabs(shvi_u2f(resetFov->args[1]) - 62.0f) < 0.05f);

    // 4. Quick Freeze clock & Pause world toggles stay synced with time.pause & world.pause
    CHECK(fx.t.Set("tp.freeze_clock", true));
    CHECK(fx.t.Find("tp.freeze_clock")->on && fx.t.Find("time.pause")->on);
    const Call* pcOn = Last("PAUSE_CLOCK");
    CHECK(pcOn && pcOn->args[0] == 1);
    CHECK(fx.t.Set("time.pause", false));
    CHECK(!fx.t.Find("tp.freeze_clock")->on && !fx.t.Find("time.pause")->on);
    const Call* pcOff = Last("PAUSE_CLOCK");
    CHECK(pcOff && pcOff->args[0] == 0);

    CHECK(fx.t.Set("tp.pause_world", true));
    CHECK(fx.t.Find("tp.pause_world")->on && fx.t.Find("world.pause")->on);
    const Call* pwOn = Last("SET_GAME_PAUSED");
    CHECK(pwOn && pwOn->args[0] == 1);
    CHECK(fx.t.Set("world.pause", false));
    CHECK(!fx.t.Find("tp.pause_world")->on && !fx.t.Find("world.pause")->on);
    const Call* pwOff = Last("SET_GAME_PAUSED");
    CHECK(pwOff && pwOff->args[0] == 0);

    // 5. bookmarks.ini pitch & FOV persistence + backward compatibility (3, 4, 5, and 6-column formats)
    const std::string bmPath = "test_v015_bookmarks_tmp.ini";
    std::remove(bmPath.c_str());
    if (std::FILE* f = std::fopen(bmPath.c_str(), "w")) {
        std::fprintf(f, "Legacy3=100.0,200.0,30.0\n");
        std::fprintf(f, "Legacy4=110.0,210.0,35.0,90.0\n");
        std::fprintf(f, "Shot5=250.0,350.0,45.0,60.0,-20.0\n");
        std::fprintf(f, "Shot6=300.0,400.0,50.0,45.0,-15.0,32.5\n");
        std::fclose(f);
    }
    fx.t.SetBookmarkFile(bmPath);
    trainer::Feature* bmChoice = fx.t.Find("tp.bookmark");
    CHECK(bmChoice && bmChoice->options.size() == 4);

    bmChoice->i = 0;  // Legacy 3-value: keeps current FOV
    CHECK(fx.t.Activate("tp.bookmark_go"));
    bmChoice->i = 1;  // Legacy 4-value: restores heading without overwriting FOV
    CHECK(fx.t.Activate("tp.bookmark_go"));
    CHECK(std::fabs(fovFeat->f - 62.0f) < 0.05f);

    bmChoice->i = 2;  // 5-value: restores pitch (-20 deg) while keeping user's FOV (62.0 deg)
    CHECK(fx.t.Activate("tp.bookmark_go"));
    CHECK(std::fabs(fovFeat->f - 62.0f) < 0.05f);
    const Call* shot5Rot = Last("SET_CAM_ROT");
    const float expectedPitch5Rad = -20.0f * (3.1415926535f / 180.0f);
    CHECK(shot5Rot && shot5Rot->args.size() >= 2 &&
          std::fabs(shvi_u2f(shot5Rot->args[1] & 0xFFFFFFFFu) - expectedPitch5Rad) < 0.02f);

    bmChoice->i = 3;  // 6-value: restores pos, heading, pitch (-15 deg), and FOV (32.5 deg)
    CHECK(fx.t.Activate("tp.bookmark_go"));
    CHECK(std::fabs(fovFeat->f - 32.5f) < 0.05f);
    const Call* shotFov = Last("SET_CAM_FOV");
    CHECK(shotFov && std::fabs(shvi_u2f(shotFov->args[1]) - 32.5f) < 0.05f);
    const Call* shotRot = Last("SET_CAM_ROT");
    const float expectedPitchRad = -15.0f * (3.1415926535f / 180.0f);
    CHECK(shotRot && shotRot->args.size() >= 2 &&
          std::fabs(shvi_u2f(shotRot->args[1] & 0xFFFFFFFFu) - expectedPitchRad) < 0.02f);

    // Save a default-FOV bookmark after fov_reset: must write 5 columns and keep user's FOV on load
    CHECK(fx.t.Activate("tp.fov_reset"));
    fx.t.Find("tp.bookmark_add")->s = "FreeShot5";
    CHECK(fx.t.Activate("tp.bookmark_add"));
    if (std::FILE* rf = std::fopen(bmPath.c_str(), "r")) {
        char buf[512];
        int commas = -1;
        while (std::fgets(buf, sizeof(buf), rf)) {
            if (std::strncmp(buf, "FreeShot5=", 10) == 0) {
                commas = 0;
                for (const char* p = buf; *p; ++p)
                    if (*p == ',') ++commas;
            }
        }
        std::fclose(rf);
        CHECK(commas == 4);  // 5 columns: x,y,z,heading_deg,pitch_deg
    }
    CHECK(fx.t.Activate("tp.bookmark_reload"));
    CHECK(bmChoice->options.size() == 5);
    fovFeat->f = 70.0f;
    fx.Frame();
    bmChoice->i = 4;
    CHECK(fx.t.Activate("tp.bookmark_go"));
    CHECK(std::fabs(fovFeat->f - 70.0f) < 0.05f);

    // Save a new bookmark with custom FOV 28.0 deg, reload file, and verify 6-column round-trip
    fovFeat->f = 28.0f;
    fx.Frame();
    fx.t.Find("tp.bookmark_add")->s = "RoofShot";
    CHECK(fx.t.Activate("tp.bookmark_add"));
    CHECK(fx.t.Activate("tp.bookmark_reload"));
    CHECK(bmChoice->options.size() == 6);
    fovFeat->f = 75.0f;
    fx.Frame();
    bmChoice->i = 5;
    CHECK(fx.t.Activate("tp.bookmark_go"));
    CHECK(std::fabs(fovFeat->f - 28.0f) < 0.05f);
    std::remove(bmPath.c_str());

    CHECK(fx.t.Set("tp.freecam", false));
}

}  // namespace

int main() {
    TestMetaTable();
    TestEveryNeedIsANamedNative();
    TestNothingBoundMeansNothingCalled();
    TestMissingNativeDisablesOnlyItsFeatures();
    TestExperimentalGate();
    TestGodModeCellsAndReapply();
    TestHeal();
    TestNeverWanted();
    TestVehicleFeaturesNeedAVehicle();
    TestTeleportMovesTheVehicleWhenDriving();
    TestWaypoint();
    TestTimeAndWeather();
    TestWorldUsesNearbyEntitiesOnly();
    TestMenuBuilds();
    TestQuaternionNativeCells();
    TestStatusLine();
    TestSetWantedAndVitals();
    TestAsyncFeaturesAreBlocked();
    TestSpawnThroughScriptWrappers();
    TestExperimentalVehicleUsesScriptAndPinOnly();
    TestTeleportPersistenceAndReload();
    TestFreecamAimDirAndZipTarget();
    TestFreecamZipAndSafeLand();
    TestFreecamChordOrdering();
    TestTextInputInfrastructureAndClipboardSeam();
    TestFreecamBoundsSyncAndStreamingFocus();
    TestCoordinateTextInputClipboardAndBookmarks();
    TestInteriorsEntitySetsRoomsAndIpls();
    TestFreecamLightAndWaterControls();
    TestAimEntityInspectorAndInteriorStatusBadge();
    TestFreecamLookSpeedSlider();
    TestTrainerIniDefaultsAndLoading();
    TestMenuSelectionRequiresConfirmToApply();
    TestV015DeferredFeatures();
    std::printf("trainer tests: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
