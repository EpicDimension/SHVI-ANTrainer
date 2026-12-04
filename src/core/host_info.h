// GENERIC. HostInfo for a hosted start: a host process (VIctory) that mapped the
// title image itself calls shvi_core's `victory_on_title_mapped` export with
// this struct before any title code runs (spec §6.1-6.2). The contract is the
// host's: it names no ScriptHook VI symbol. Header-only and pure.
#pragma once
#include "game_profile.h"
#include "pe.h"
#include "shvi/shvi.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace shvi {

struct VictoryTitleInfo {  // ABI with VIctory, version 1
    std::uint32_t struct_size;  // sizeof, for growth: larger is accepted
    std::uint32_t version;      // 1
    void* image_base;           // title exe as mapped
    std::uint64_t image_size;
    const wchar_t* exe_path;    // original path, e.g. ...\game_scarlett_master.exe
};
static_assert(sizeof(VictoryTitleInfo) == 32);

inline constexpr std::uint32_t kVictoryTitleInfoVersion = 1;

inline int ValidateTitleInfo(const VictoryTitleInfo* info) {
    if (!info) return SHVI_E_INVALID_ARG;
    if (info->struct_size < sizeof(VictoryTitleInfo)) return SHVI_E_ABI_MISMATCH;
    if (info->version != kVictoryTitleInfoVersion) return SHVI_E_ABI_MISMATCH;
    if (!info->image_base || !info->exe_path || !*info->exe_path) return SHVI_E_INVALID_ARG;
    return SHVI_OK;
}

inline std::wstring ResolveShviDir(const std::wstring& exeDir) {
    wchar_t env[MAX_PATH * 4]{};
    DWORD en = GetEnvironmentVariableW(L"SHVI_DIR", env, static_cast<DWORD>(std::size(env)));
    if (en > 0 && en < std::size(env)) {
        std::wstring d(env, en);
        while (!d.empty() && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
        if (!d.empty()) return d;
    }
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&ResolveShviDir), &self) &&
        self) {
        wchar_t modBuf[MAX_PATH * 4]{};
        DWORD mn = GetModuleFileNameW(self, modBuf, static_cast<DWORD>(std::size(modBuf)));
        if (mn > 0 && mn < std::size(modBuf)) {
            std::wstring modPath(modBuf, mn);
            auto mslash = modPath.find_last_of(L"\\/");
            std::wstring modDir = mslash == std::wstring::npos ? std::wstring() : modPath.substr(0, mslash);
            if (!modDir.empty() && _wcsicmp(modDir.c_str(), exeDir.c_str()) != 0) {
                auto endsWithShvi = [](const std::wstring& p) {
                    if (p.size() < 5) return false;
                    std::wstring tail = p.substr(p.size() - 5);
                    return _wcsicmp(tail.c_str(), L"\\shvi") == 0 || _wcsicmp(tail.c_str(), L"/shvi") == 0;
                };
                bool hasSub = GetFileAttributesW((modDir + L"\\plugins").c_str()) != INVALID_FILE_ATTRIBUTES ||
                              GetFileAttributesW((modDir + L"\\natives").c_str()) != INVALID_FILE_ATTRIBUTES;
                if (hasSub || endsWithShvi(modDir)) return modDir;
            }
        }
    }
    return exeDir.empty() ? std::wstring(L"shvi") : exeDir + L"\\shvi";
}

// exe = the mapped image; exePath/exeName/exeDir from the original path (so
// <exeDir>\shvi\ lives next to the real exe); version from the image.
inline HostInfo HostInfoFromTitle(HMODULE base, std::wstring_view exePath) {
    HostInfo h;
    h.exe = base;
    h.exePath.assign(exePath);
    auto slash = h.exePath.find_last_of(L"\\/");
    h.exeDir = slash == std::wstring::npos ? std::wstring() : h.exePath.substr(0, slash);
    h.exeName = slash == std::wstring::npos ? h.exePath : h.exePath.substr(slash + 1);
    h.shviDir = ResolveShviDir(h.exeDir);
    if (auto v = pe::GetModuleVersion(base)) h.version = *v;
    return h;
}

}  // namespace shvi
