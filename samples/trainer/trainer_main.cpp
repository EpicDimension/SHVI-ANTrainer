// ScriptHook VI trainer plugin. One source, every platform:
//   PC: trainer.asi -> <game>\shvi\plugins\     PS5: trainer.so -> /data/shvi/plugins/
//
// F4 opens/closes. On PC: Numpad 8/2/4/6 navigate & adjust, Numpad 5 selects/applies,
// Numpad 0 goes back (keeps arrow keys, Enter & Backspace free for VIctory F1).
// With no-clip on, W/S (or numpad 9/3) move along the camera.
//
// All game logic is in trainer.hpp. This file is the host glue: input, the frame loop and drawing
// through whatever the host binds behind shvi/vi_ui.hpp (the overlay draw list on the Xbox build).
// A feature is offered only when the installed native table binds every native it calls; install
// nativedb/db/<build>/native_table_full.json as <game>\shvi\natives\<build>.json to get the full set.
#include "trainer.hpp"

#include <shvi/platform.h>
#include <shvi/vi_ui.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::uint32_t NowMs() {
    using namespace std::chrono;
    return static_cast<std::uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

shvi::ui::KeyMap TrainerKeyMap() {
    shvi::ui::KeyMap km;
#ifdef _WIN32
    // On PC, keep trainer navigation strictly on Numpad (8/2/4/6 move, 5 select, 0 back)
    // so arrow keys, Enter, and Backspace never collide with VIctory's F1 menu.
    km.up = {shvi::ui::vk::Numpad8};
    km.down = {shvi::ui::vk::Numpad2};
    km.left = {shvi::ui::vk::Numpad4};
    km.right = {shvi::ui::vk::Numpad6};
    km.select = {shvi::ui::vk::Numpad5};
    km.back = {shvi::ui::vk::Numpad0};
#endif
    return km;
}
shvi::ui::InputQueue g_input{TrainerKeyMap()};
shvi::ui::TextQueue g_textInput;
std::atomic<int> g_forward{0}, g_back{0};  // W/S (Numpad 9/3) for legacy tp.noclip
std::atomic<bool> g_f6Down{false}, g_freecamToggleReq{false};
std::atomic<bool> g_editingText{false}, g_copyEditReq{false};
trainer::Trainer* g_activeTrainer = nullptr;

#ifdef _WIN32
struct XiGamepad {
    std::uint16_t wButtons;
    std::uint8_t bLeftTrigger, bRightTrigger;
    std::int16_t sThumbLX, sThumbLY, sThumbRX, sThumbRY;
};
struct XiState {
    std::uint32_t dwPacketNumber;
    XiGamepad Gamepad;
};
using XiGetStateFn = std::uint32_t(__stdcall*)(std::uint32_t, XiState*);

XiGetStateFn LoadXInput() {
    static XiGetStateFn fn = []() -> XiGetStateFn {
        for (const char* dll : {"xinput1_4.dll", "xinput9_1_0.dll", "xinput1_3.dll"}) {
            if (HMODULE m = LoadLibraryA(dll)) {
                if (auto p = reinterpret_cast<XiGetStateFn>(GetProcAddress(m, "XInputGetState"))) return p;
            }
        }
        return nullptr;
    }();
    return fn;
}

float NormStick(std::int16_t v, std::int16_t deadzone) {
    float fv = static_cast<float>(v);
    float dz = static_cast<float>(deadzone);
    if (fv > dz) return (fv - dz) / (32767.0f - dz);
    if (fv < -dz) return (fv + dz) / (32767.0f - dz);
    return 0.0f;
}

float NormTrigger(std::uint8_t v) {
    return v > 30 ? static_cast<float>(v - 30) / 225.0f : 0.0f;
}

std::string ReadWin32Clipboard() {
    std::string out;
    if (!OpenClipboard(nullptr)) return out;
    if (HANDLE h = GetClipboardData(CF_TEXT)) {
        if (const char* p = static_cast<const char*>(GlobalLock(h))) {
            out.assign(p);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

bool WriteWin32Clipboard(const std::string& text) {
    if (!OpenClipboard(nullptr)) return false;
    EmptyClipboard();
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, text.size() + 1);
    if (!hMem) {
        CloseClipboard();
        return false;
    }
    if (void* dst = GlobalLock(hMem)) {
        std::memcpy(dst, text.c_str(), text.size() + 1);
        GlobalUnlock(hMem);
        if (!SetClipboardData(CF_TEXT, hMem)) {
            GlobalFree(hMem);
            CloseClipboard();
            return false;
        }
    } else {
        GlobalFree(hMem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

char TranslateTextChar(std::uint32_t vk) {
    BYTE ks[256] = {};
    GetKeyboardState(ks);
    ks[VK_SHIFT] = static_cast<BYTE>((GetKeyState(VK_SHIFT) >> 8) & 0xFF);
    ks[VK_LSHIFT] = static_cast<BYTE>((GetKeyState(VK_LSHIFT) >> 8) & 0xFF);
    ks[VK_RSHIFT] = static_cast<BYTE>((GetKeyState(VK_RSHIFT) >> 8) & 0xFF);
    ks[VK_CAPITAL] = static_cast<BYTE>(GetKeyState(VK_CAPITAL) & 0x01);
    wchar_t wbuf[4] = {};
    const UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    // Flag 4 preserves keyboard dead-key buffer state (Windows 10 1607+) on non-US layouts.
    const int n = ToUnicode(vk, scan, ks, wbuf, 4, 4);
    if (n == 1 && wbuf[0] >= 32 && wbuf[0] <= 126) return static_cast<char>(wbuf[0]);
    return 0;
}
#endif

void OnKey(std::uint32_t vk, int isDown, void* user) {
    bool down = isDown != 0;
    if (g_editingText.load(std::memory_order_acquire)) {
        if (!down) return;
        using shvi::ui::TextKey;
        switch (vk) {
        case 0x0D: g_textInput.PushKey(TextKey::Confirm); return;
        case 0x1B: g_textInput.PushKey(TextKey::Cancel); return;
        case 0x08: g_textInput.PushKey(TextKey::Backspace); return;
        case 0x2E: g_textInput.PushKey(TextKey::Delete); return;
        case 0x25: g_textInput.PushKey(TextKey::Left); return;
        case 0x27: g_textInput.PushKey(TextKey::Right); return;
        case 0x24: g_textInput.PushKey(TextKey::Home); return;
        case 0x23: g_textInput.PushKey(TextKey::End); return;
        default: break;
        }
#ifdef _WIN32
        const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 && (GetAsyncKeyState(VK_RMENU) & 0x8000) == 0;
        if (ctrl) {
            if (vk == 'V') g_textInput.PushPaste(ReadWin32Clipboard());
            else if (vk == 'A') g_textInput.PushKey(TextKey::Clear);
            else if (vk == 'C') g_copyEditReq.store(true, std::memory_order_release);
            return;
        }
        if (char ch = TranslateTextChar(vk)) g_textInput.PushChar(ch);
#else
        if (vk >= '0' && vk <= '9') g_textInput.PushChar(static_cast<char>(vk));
        else if (vk >= 'A' && vk <= 'Z') g_textInput.PushChar(static_cast<char>(vk - 'A' + 'a'));
        else if (vk >= 0x60 && vk <= 0x69) g_textInput.PushChar(static_cast<char>('0' + (vk - 0x60)));
        else if (vk == 0x6D || vk == 0xBD) g_textInput.PushChar('-');
        else if (vk == 0x6E || vk == 0xBE) g_textInput.PushChar('.');
        else if (vk == 0xBC) g_textInput.PushChar(',');
        else if (vk == 0x20) g_textInput.PushChar(' ');
        else if (vk == 0xDB || vk == 0xDF) g_textInput.PushChar('_');
#endif
        return;
    }
    if (vk == 'W' || vk == shvi::ui::vk::Numpad9) g_forward = down ? 1 : 0;
    if (vk == 'S' || vk == shvi::ui::vk::Numpad3) g_back = down ? 1 : 0;
    if (vk == 0x75 /* VK_F6 */) {
        bool was = g_f6Down.exchange(down);
        if (down && !was) g_freecamToggleReq = true;
    }
    shvi::ui::InputQueue::OnKey(vk, isDown, user);
}

// Unattended test: shvi\trainer_autorun.txt, one step per line: "<seconds> <feature id> [on|off|number]".
// Seconds count from the first frame in which the player ped exists. Each step and a status line every
// ten seconds go to shvi.log, so a run can be judged from the log alone.
struct AutoStep {
    float at = 0;
    std::string id, arg;
    bool done = false;
};
std::vector<AutoStep> LoadAutorun(const std::string& shviDir) {
    std::vector<AutoStep> steps;
    std::ifstream in(shviDir + "trainer_autorun.txt");
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        AutoStep st;
        char id[96] = {}, arg[64] = {};
        if (std::sscanf(line.c_str(), "%f %95s %63s", &st.at, id, arg) >= 2) {
            st.id = id;
            st.arg = arg;
            steps.push_back(st);
        }
    }
    return steps;
}

// One autorun or command step: a feature id with an optional value, or a settings pseudo step. Logs what it did.
void RunStep(trainer::Trainer& t, const std::string& id, const std::string& arg, const char* when) {
    char b[320];
    if (id == "settings.experimental") {
        t.settings.allowExperimental = arg != "off";
        t.Refresh();
        std::snprintf(b, sizeof(b), "trainer: %s experimental features %s", when, t.settings.allowExperimental ? "allowed" : "locked");
        shvi::api()->log(b);
        return;
    }
    if (id == "settings.pintask") { t.settings.pinTask = arg != "off"; return; }
    if (id == "settings.runblocked") {
        t.settings.runBlocked = arg != "off";
        t.Refresh();
        std::snprintf(b, sizeof(b), "trainer: %s blocked features %s", when, t.settings.runBlocked ? "allowed" : "off");
        shvi::api()->log(b);
        return;
    }
    trainer::Feature* f = t.Find(id);
    if (!f) {
        std::snprintf(b, sizeof(b), "trainer: %s %s: no such feature", when, id.c_str());
        shvi::api()->log(b);
        return;
    }
    if (f->kind == trainer::Kind::Toggle) f->on = arg != "off";
    else if ((f->kind == trainer::Kind::Int || f->kind == trainer::Kind::Choice) && !arg.empty()) f->i = std::atoi(arg.c_str());
    else if (f->kind == trainer::Kind::Float && !arg.empty()) f->f = static_cast<float>(std::atof(arg.c_str()));
    else if (f->kind == trainer::Kind::Text && !arg.empty()) f->s = arg;
    bool ok = t.Activate(*f);
    std::snprintf(b, sizeof(b), "trainer: %s %s %s -> %s%s%s", when, id.c_str(), arg.c_str(), ok ? "called" : "refused",
                  f->available ? "" : " missing ", f->available ? "" : f->missing.c_str());
    shvi::api()->log(b);
}

// "call NAME arg..." in a command file: one native by name, for read-backs while testing a feature. Arguments:
// ped / veh (the player's ped or vehicle, two cells), i:N, u:HEX, f:X, b:0|1. Logs the first two return cells.
void CallNative(trainer::Trainer& t, const std::string& line) {
    char name[96] = {};
    int used = 0;
    if (std::sscanf(line.c_str(), "call %95s%n", name, &used) < 1) return;
    const shvi_api* a = shvi::api();
    std::uint64_t hash = shvi_engine_hash(name);
    char b[320];
    if (!a->native_exists || !a->native_exists(hash)) {
        std::snprintf(b, sizeof(b), "trainer: call %s: not bound", name);
        a->log(b);
        return;
    }
    a->native_init(hash);
    const char* p = line.c_str() + used;
    for (char tok[64]; std::sscanf(p, "%63s%n", tok, &used) == 1; p += used) {
        std::string s = tok;
        const auto& c = t.Context();
        if (s == "ped" || s == "veh") {
            const trainer::Ref& r = s == "ped" ? c.ped : c.veh;
            a->native_push64(r.lo);
            a->native_push64(r.hi);
        } else if (s.rfind("i:", 0) == 0) a->native_push64(static_cast<std::uint64_t>(static_cast<std::int64_t>(std::atoll(s.c_str() + 2))));
        else if (s.rfind("u:", 0) == 0) a->native_push64(std::strtoull(s.c_str() + 2, nullptr, 16));
        else if (s.rfind("f:", 0) == 0) a->native_push64(shvi_f2u(static_cast<float>(std::atof(s.c_str() + 2))));
        else if (s.rfind("b:", 0) == 0) a->native_push64(std::atoi(s.c_str() + 2) ? 1 : 0);
    }
    const std::uint64_t* r = a->native_call();
    std::snprintf(b, sizeof(b), "trainer: call %s -> 0x%llX 0x%llX (as float %.3f, as int %d)", line.c_str() + 5, (unsigned long long)r[0],
                  (unsigned long long)r[1], shvi_u2f(r[0]), static_cast<int>(static_cast<std::int32_t>(r[0])));
    a->log(b);
}

// Commands for a test run: shvi\trainer_cmd.txt, one "<feature id> [on|off|number]" per line, read and deleted
// when it appears. "wait <ms>" pauses between lines; "call ..." calls a native (CallNative). Nothing happens while
// the file does not exist.
struct CommandFile {
    std::string path;
    std::vector<std::pair<std::string, std::string>> queue;
    std::uint32_t lastPoll = 0, resumeAt = 0;
    void Step(trainer::Trainer& t, std::uint32_t now) {
        if (queue.empty() && now - lastPoll > 500) {
            lastPoll = now;
            std::ifstream in(path);
            if (!in) return;
            for (std::string line; std::getline(in, line);) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
                if (line.empty() || line[0] == '#') continue;
                if (line.rfind("call ", 0) == 0) queue.emplace_back("call", line);
                else {
                    std::size_t sp = line.find_first_of(" \t");
                    if (sp == std::string::npos) queue.emplace_back(line, std::string{});
                    else {
                        std::string id = line.substr(0, sp);
                        std::size_t argStart = line.find_first_not_of(" \t", sp);
                        std::string arg = argStart == std::string::npos ? std::string{} : line.substr(argStart);
                        queue.emplace_back(std::move(id), std::move(arg));
                    }
                }
            }
            in.close();
            std::remove(path.c_str());
        }
        while (!queue.empty() && now >= resumeAt) {
            auto [id, arg] = queue.front();
            queue.erase(queue.begin());
            if (id == "wait") { resumeAt = now + static_cast<std::uint32_t>(std::atoi(arg.c_str())); return; }
            if (id == "call") { CallNative(t, arg); continue; }
            RunStep(t, id, arg, "cmd");
        }
    }
};

void ScriptMain(void*) {
    using namespace shvi;
    trainer::Trainer t;
    g_activeTrainer = &t;
    ui::Style style;
    style.maxVisible = 16;
#ifdef _WIN32
    style.numpadOnlyHints = true;
#endif
    vi::EngineBackend backend;

    // The shvi folder, from this plugin's own path (<game>\shvi\plugins\trainer.asi, or /data/shvi/ on
    // PS5). Not from the process exe: under a host such as VIctory that is the host's exe, not the game's.
    std::string shviDir;
    {
        char dir[1024] = {};
        shvi_mod_data_dir(dir, sizeof(dir));
        shviDir = dir;
    }
    // Optional model list for the spawner: shvi\trainer_models.txt, one model name or 0xHASH per line.
    {
        std::ifstream in(shviDir + "trainer_models.txt");
        std::vector<std::string> models;
        for (std::string line; std::getline(in, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            if (!line.empty()) models.push_back(line);
        }
        t.SetModelList(models);
        t.SetModelFile(shviDir + "trainer_models.txt");
    }
    t.SetTeleportFile(shviDir + "teleports.ini");
    t.SetBookmarkFile(shviDir + "bookmarks.ini");
    t.SetIplFile(shviDir + "ipls.txt");
    t.SetConfigFile(shviDir + "trainer.ini");
#ifdef _WIN32
    t.SetClipboard(&ReadWin32Clipboard, &WriteWin32Clipboard);
#endif

    std::vector<AutoStep> autorun = LoadAutorun(shviDir);
    CommandFile commands;
    commands.path = shviDir + "trainer_cmd.txt";
    std::uint32_t worldSince = 0, lastStatusLog = 0;
    if (!autorun.empty()) {
        char b[96];
        std::snprintf(b, sizeof(b), "trainer: autorun with %zu step(s)", autorun.size());
        api()->log(b);
    }

    auto menu = std::make_unique<ui::Menu>("VI TRAINER");
    std::uint32_t lastRefresh = 0;
    bool built = false, lastExperimental = t.settings.allowExperimental;
    int lastUsable = -1, keyLog = 0;
    std::uint64_t lastMenuVer = 0;

    api()->log("trainer: started, F4 opens the menu");
    for (;;) {
        // The host binds its native table once the game is ready; look again every two seconds and
        // rebuild the menu when what is usable changed.
        std::uint32_t now = NowMs();
        const std::uint64_t curMenuVer = t.MenuVersion();
        if (!menu->IsEditingText() &&
            (!built || now - lastRefresh > 2000 || lastExperimental != t.settings.allowExperimental ||
             curMenuVer != lastMenuVer)) {
            lastRefresh = now;
            t.Refresh();
            int usable = 0;
            for (auto& f : t.Features()) usable += t.Usable(f) ? 1 : 0;
            if (!built || usable != lastUsable || lastExperimental != t.settings.allowExperimental ||
                curMenuVer != lastMenuVer) {
                bool wasOpen = built && menu->IsOpen();
                std::vector<int> path = built ? menu->Path() : std::vector<int>{};
                menu = std::make_unique<ui::Menu>("VI TRAINER");
                t.BuildMenu(*menu);
                menu->RestorePath(path);
                menu->SetOpen(wasOpen);
                if (usable != lastUsable) t.LogAvailability();
                lastUsable = usable;
                lastExperimental = t.settings.allowExperimental;
                lastMenuVer = curMenuVer;
                built = true;
            }
        }

        static int s_fcBaseTier = 0;  // clamped [-3, +3] => 0.125x .. 8x base
        static bool s_wasR3 = false, s_wasL3 = false, s_wasA = false, s_wasB = false;
        static trainer::Trainer::FreecamChordState s_fcChord{};
        static std::uint32_t s_fcSpeedToastUntilMs = 0;

        trainer::Feature* fcFeat = t.Find("tp.freecam");
        bool fcOn = fcFeat && fcFeat->on;

        trainer::Trainer::FreecamInput fcIn{};
        float padMomMul = 1.0f;

#ifdef _WIN32
        if (auto xiGet = LoadXInput()) {
            for (std::uint32_t pad = 0; pad < 4; ++pad) {
                XiState st{};
                if (xiGet(pad, &st) != 0) continue;
                const auto& gp = st.Gamepad;
                const bool lbDown = (gp.wButtons & 0x0100) != 0;  // XINPUT_GAMEPAD_LEFT_SHOULDER (L1)
                const bool rbDown = (gp.wButtons & 0x0200) != 0;  // XINPUT_GAMEPAD_RIGHT_SHOULDER (R1)
                const bool aDown = (gp.wButtons & 0x1000) != 0;   // XINPUT_GAMEPAD_A
                const bool bDown = (gp.wButtons & 0x2000) != 0;   // XINPUT_GAMEPAD_B
                const bool r3 = (gp.wButtons & 0x0080) != 0;      // XINPUT_GAMEPAD_RIGHT_THUMB
                const bool l3 = (gp.wButtons & 0x0040) != 0;      // XINPUT_GAMEPAD_LEFT_THUMB

                const auto chord = s_fcChord.Step(rbDown, lbDown, now);
                if (chord.toggleRequested) g_freecamToggleReq = true;
                if (chord.suppressWeaponWheel) t.DisableWeaponWheel();

                if (fcOn) {
                    fcIn.forward = std::clamp(NormStick(gp.sThumbLY, 7849), -1.0f, 1.0f);
                    fcIn.right = std::clamp(NormStick(gp.sThumbLX, 7849), -1.0f, 1.0f);
                    fcIn.up = std::clamp(NormTrigger(gp.bRightTrigger) - NormTrigger(gp.bLeftTrigger), -1.0f, 1.0f);
                    fcIn.lookYaw = std::clamp(NormStick(gp.sThumbRX, 7849), -1.5f, 1.5f);
                    fcIn.lookPitch = std::clamp(NormStick(gp.sThumbRY, 7849), -1.5f, 1.5f);

                    const bool r1 = chord.r1ActionAllowed;
                    fcIn.r1Held = r1;
                    if (r1 && aDown && !s_wasA) fcIn.zipRequested = true;
                    if (r1 && bDown && !s_wasB) fcIn.landRequested = true;

                    const bool r3Edge = r3 && !s_wasR3;
                    const bool l3Edge = l3 && !s_wasL3;
                    if (r1 && r3Edge) {
                        if (s_fcBaseTier < 3) {
                            ++s_fcBaseTier;
                            char b[96];
                            std::snprintf(b, sizeof(b), "trainer: freecam base speed -> %+d (%.3gx)", s_fcBaseTier,
                                          std::ldexp(1.0f, s_fcBaseTier));
                            api()->log(b);
                        }
                        s_fcSpeedToastUntilMs = now + 1000u;
                    }
                    if (r1 && l3Edge) {
                        if (s_fcBaseTier > -3) {
                            --s_fcBaseTier;
                            char b[96];
                            std::snprintf(b, sizeof(b), "trainer: freecam base speed -> %+d (%.3gx)", s_fcBaseTier,
                                          std::ldexp(1.0f, s_fcBaseTier));
                            api()->log(b);
                        }
                        s_fcSpeedToastUntilMs = now + 1000u;
                    }
                    if (!rbDown) {
                        if (r3 && !l3) padMomMul = 2.0f;
                        else if (l3 && !r3) padMomMul = 0.5f;
                    }
                } else {
                    s_fcSpeedToastUntilMs = 0;
                }
                s_wasR3 = r3;
                s_wasL3 = l3;
                s_wasA = aDown;
                s_wasB = bDown;
                break;
            }
        }
#endif

        if (g_freecamToggleReq.exchange(false)) {
            if (fcFeat) {
                bool next = !fcFeat->on;
                bool ok = t.Set("tp.freecam", next);
                char b[128];
                std::snprintf(b, sizeof(b), "trainer: freecam %s (%s)", (next && ok) ? "ON" : "OFF",
                              ok ? "ok" : fcFeat->missing.c_str());
                api()->log(b);
            }
        }
        fcIn.speedMul = std::ldexp(1.0f, s_fcBaseTier) * padMomMul;

        if (menu->IsEditingText()) {
            fcIn = {};
            t.SetFreecamInput(fcIn);
            t.SetNoclipInput(0.0f);
        } else {
            t.SetFreecamInput(fcIn);
            t.SetNoclipInput(static_cast<float>(g_forward.load() - g_back.load()));
        }
        t.Tick();

        if (!autorun.empty() && trainer::Valid(t.Context().ped)) {
            if (!worldSince) {
                worldSince = now;
                api()->log("trainer: autorun clock started (player ped exists)");
            }
            float secs = (now - worldSince) / 1000.0f;
            if (now - lastStatusLog > 10000) {
                lastStatusLog = now;
                api()->log(("trainer: status " + t.Status()).c_str());
            }
            for (auto& st : autorun) {
                if (st.done || secs < st.at) continue;
                st.done = true;
                char when[32];
                std::snprintf(when, sizeof(when), "autorun t=%.0fs", secs);
                RunStep(t, st.id, st.arg, when);
            }
        }
        if (trainer::Valid(t.Context().ped)) commands.Step(t, now);

        if (menu->IsEditingText()) {
            for (ui::TextEvent ev; (ev = g_textInput.Pop()).key != ui::TextKey::None;) {
                menu->HandleText(ev);
            }
#ifdef _WIN32
            if (g_copyEditReq.exchange(false) && menu->IsEditingText()) {
                WriteWin32Clipboard(menu->EditBuffer());
            }
#else
            g_copyEditReq.store(false);
#endif
            while (g_input.Pop() != ui::Action::None) {}
        } else {
            g_textInput.Clear();
            g_copyEditReq.store(false);
            for (ui::Action a; (a = g_input.Pop()) != ui::Action::None;) {
                menu->Handle(a);
                if (keyLog < 60) {  // the first key actions of a session, so a run shows the menu works from the keyboard
                    ++keyLog;
                    static const char* const kNames[] = {"none", "open", "up", "down", "left", "right", "select", "back"};
                    const auto& items = menu->Current().Items();
                    int cur = menu->Cursor();
                    char b[256];
                    std::snprintf(b, sizeof(b), "trainer: key %s -> menu %s, page '%s', item %d of %zu '%s'", kNames[static_cast<int>(a)],
                                  menu->IsOpen() ? "open" : "closed", menu->Current().Title().c_str(), cur, items.size(),
                                  cur >= 0 && cur < static_cast<int>(items.size()) ? items[static_cast<std::size_t>(cur)].label.c_str() : "");
                    api()->log(b);
                }
            }
        }
        g_editingText.store(menu->IsEditingText(), std::memory_order_release);
        if (menu->IsEditingText()) {
            vi::DisableMenuControls();
            t.DisableTextInputControls();
        } else if (menu->IsOpen()) {
            vi::DisableMenuControls();
        }

        if (t.settings.showStatus && !t.Status().empty()) {  // a small dark pill at the bottom right
            ui::DrawCmd bg, d;
            d.kind = ui::DrawCmd::Text;
            d.text = t.Status();
            d.scale = 0.25f;
            d.font = ui::font::Bold;
            d.color = {235, 235, 240, 255};
            const float padX = 0.006f, h = 0.026f;
            bg.kind = ui::DrawCmd::Rect;
            bg.w = ui::TextWidth(d.text, d.scale, d.font, style) + 2 * padX;
            bg.h = h;
            bg.x = 1.0f - 0.010f - bg.w;
            bg.y = 1.0f - 0.012f - h;
            bg.color = {0, 0, 0, 170};
            d.x = bg.x + padX;
            d.y = bg.y + (h - d.scale * style.textHeight) * 0.5f;
            ui::DrawCmd edge = bg;
            edge.w = 0.0018f;
            edge.color = style.accent;
            backend.Draw(bg);
            backend.Draw(edge);
            backend.Draw(d);
        }
        const auto& hud = t.GetFreecamHudState();
        if (hud.active && !menu->IsOpen()) {
            const float invAspect = 1.0f / style.aspect;
            const ui::Color outline{0, 0, 0, 175};
            const ui::Color retColor = hud.r1Held
                ? (hud.hasAimHit ? ui::Color{80, 235, 175, 245} : ui::Color{240, 185, 80, 215})
                : ui::Color{245, 245, 250, 195};
            auto drawRect = [&](float x, float y, float w, float h, ui::Color col) {
                ui::DrawCmd r;
                r.kind = ui::DrawCmd::Rect;
                r.x = x; r.y = y; r.w = w; r.h = h; r.color = col;
                backend.Draw(r);
            };
            const float pxY = 0.0011f, pxX = pxY * invAspect;
            const float thY = 0.0020f, thX = thY * invAspect;
            const float gapY = 0.0055f, gapX = gapY * invAspect;
            const float armY = 0.0070f, armX = armY * invAspect;
            const float dotY = 0.0026f, dotX = dotY * invAspect;
            // Center dot + 4 short reticle arms with dark 1px outline for sky/pavement contrast
            drawRect(0.5f - dotX * 0.5f - pxX, 0.5f - dotY * 0.5f - pxY, dotX + 2.0f * pxX, dotY + 2.0f * pxY, outline);
            drawRect(0.5f - thX * 0.5f - pxX, 0.5f - gapY - armY - pxY, thX + 2.0f * pxX, armY + 2.0f * pxY, outline);
            drawRect(0.5f - thX * 0.5f - pxX, 0.5f + gapY - pxY, thX + 2.0f * pxX, armY + 2.0f * pxY, outline);
            drawRect(0.5f - gapX - armX - pxX, 0.5f - thY * 0.5f - pxY, armX + 2.0f * pxX, thY + 2.0f * pxY, outline);
            drawRect(0.5f + gapX - pxX, 0.5f - thY * 0.5f - pxY, armX + 2.0f * pxX, thY + 2.0f * pxY, outline);
            drawRect(0.5f - dotX * 0.5f, 0.5f - dotY * 0.5f, dotX, dotY, retColor);
            drawRect(0.5f - thX * 0.5f, 0.5f - gapY - armY, thX, armY, retColor);
            drawRect(0.5f - thX * 0.5f, 0.5f + gapY, thX, armY, retColor);
            drawRect(0.5f - gapX - armX, 0.5f - thY * 0.5f, armX, thY, retColor);
            drawRect(0.5f + gapX, 0.5f - thY * 0.5f, armX, thY, retColor);

            if (hud.r1Held || hud.landingPending) {
                char info[32];
                if (hud.landingPending) std::snprintf(info, sizeof(info), "LANDING...");
                else if (hud.hasAimHit) std::snprintf(info, sizeof(info), "%d m", static_cast<int>(hud.aimDist + 0.5f));
                else std::snprintf(info, sizeof(info), "---");
                ui::DrawCmd dt;
                dt.kind = ui::DrawCmd::Text;
                dt.text = info;
                dt.scale = 0.24f;
                dt.font = ui::font::Bold;
                dt.color = hud.landingPending ? ui::Color{240, 210, 100, 240} : retColor;
                dt.align = ui::Align::Center;
                dt.x = 0.5f;
                dt.y = 0.519f;
                backend.Draw(dt);

                if (hud.r1Held && hud.hasAimHit && !hud.landingPending) {
                    char line1[64] = {}, line2[64] = {};
                    if (hud.hasAimEntity) {
                        std::snprintf(line1, sizeof(line1), "%s  0x%016llX",
                                      trainer::Trainer::EntityTypeName(hud.aimEntityType),
                                      static_cast<unsigned long long>(hud.aimModel));
                        std::snprintf(line2, sizeof(line2), "(%.1f, %.1f, %.1f)", hud.aimPos.x, hud.aimPos.y,
                                      hud.aimPos.z);
                    } else {
                        std::snprintf(line1, sizeof(line1), "(%.1f, %.1f, %.1f)", hud.aimPos.x, hud.aimPos.y,
                                      hud.aimPos.z);
                    }
                    const float sc = 0.21f;
                    const float w1 = ui::TextWidth(line1, sc, ui::font::Bold, style);
                    const float w2 = line2[0] ? ui::TextWidth(line2, sc, ui::font::Regular, style) : 0.0f;
                    const float padX = 0.006f;
                    const float pw = std::max(w1, w2) + 2.0f * padX;
                    const float lineH = 0.019f;
                    const float ph = (line2[0] ? 2.0f : 1.0f) * lineH + 0.006f;
                    const float px = 0.5f - pw * 0.5f, py = 0.542f;
                    drawRect(px, py, pw, ph, ui::Color{0, 0, 0, 175});
                    drawRect(px, py, 0.0016f, ph, retColor);
                    ui::DrawCmd i1;
                    i1.kind = ui::DrawCmd::Text;
                    i1.text = line1;
                    i1.scale = sc;
                    i1.font = ui::font::Bold;
                    i1.color = hud.hasAimEntity ? retColor : ui::Color{225, 225, 235, 235};
                    i1.align = ui::Align::Center;
                    i1.x = 0.5f;
                    i1.y = py + 0.003f;
                    backend.Draw(i1);
                    if (line2[0]) {
                        ui::DrawCmd i2 = i1;
                        i2.text = line2;
                        i2.font = ui::font::Regular;
                        i2.color = ui::Color{205, 205, 215, 225};
                        i2.y = py + 0.003f + lineH;
                        backend.Draw(i2);
                    }
                }
            }
        }
        const bool speedToastOn = fcOn && s_fcSpeedToastUntilMs != 0 &&
                                  static_cast<std::int32_t>(s_fcSpeedToastUntilMs - now) > 0;
        const bool actionToastOn = !hud.toast.empty() && hud.toastUntilMs != 0 &&
                                   static_cast<std::int32_t>(hud.toastUntilMs - now) > 0;
        if (speedToastOn || actionToastOn) {
            char label[48];
            if (speedToastOn && (!actionToastOn || static_cast<std::int32_t>(s_fcSpeedToastUntilMs - hud.toastUntilMs) >= 0)) {
                std::snprintf(label, sizeof(label), s_fcBaseTier > 0 ? "SPEED +%d" : "SPEED %d", s_fcBaseTier);
            } else {
                std::snprintf(label, sizeof(label), "%s", hud.toast.c_str());
            }
            ui::DrawCmd bg, d;
            d.kind = ui::DrawCmd::Text;
            d.text = label;
            d.scale = 0.28f;
            d.font = ui::font::Bold;
            d.color = {235, 235, 240, 255};
            const float padX = 0.008f, h = 0.030f;
            bg.kind = ui::DrawCmd::Rect;
            bg.w = ui::TextWidth(d.text, d.scale, d.font, style) + 2.0f * padX;
            bg.x = 1.0f - 0.010f - bg.w;
            bg.y = 0.012f;
            bg.h = h;
            bg.color = {0, 0, 0, 190};
            d.x = bg.x + padX;
            d.y = bg.y + (h - d.scale * style.textHeight) * 0.5f;
            ui::DrawCmd edge = bg;
            edge.w = 0.0020f;
            edge.color = style.accent;
            backend.Draw(bg);
            backend.Draw(edge);
            backend.Draw(d);
        }
        ui::Submit(backend, menu->Layout(style, now));
        wait(0);
    }
}

}  // namespace

extern "C" SHVI_PLUGIN_EXPORT int shvi_plugin_load(const shvi_api* a) {
    if (!shvi_api_compatible(a)) return SHVI_E_ABI_MISMATCH;
    shvi::api() = a;
    int rc = a->keyboard_register(&OnKey, &g_input);
    if (rc != SHVI_OK) return rc;
    return a->script_register(SHVI_THIS_MODULE, ScriptMain, nullptr);
}

extern "C" SHVI_PLUGIN_EXPORT void shvi_plugin_unload() {
    if (g_activeTrainer) {
        if (trainer::Feature* fc = g_activeTrainer->Find("tp.freecam"); fc && fc->on) {
            g_activeTrainer->Set("tp.freecam", false);
        }
        g_activeTrainer = nullptr;
    }
    g_forward = 0;
    g_back = 0;
    g_f6Down = false;
    g_freecamToggleReq = false;
    g_editingText = false;
    g_copyEditReq = false;
    g_textInput.Clear();
    if (const shvi_api* a = shvi::api()) {
        if (a->log) a->log("trainer: unloaded");
        if (a->module_unregister) a->module_unregister(SHVI_THIS_MODULE);
    }
}
