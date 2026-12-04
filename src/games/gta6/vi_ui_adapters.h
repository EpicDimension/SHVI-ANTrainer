// GAME-SPECIFIC: GTA VI. Engine adapters behind the SDK's UI_* contract
// (sdk/include/shvi/vi_ui.hpp, TASKS T2.8).
//
//   UI_DISABLE_MENU_CONTROLS  -> PAD.DISABLE_CONTROL_ACTION(0, control, false)
//                               for each control the menu keys overlap.
//                               Handler 0x144BC94F0, behaviour-checked (crossmap).
//   UI_DRAW_RECT, UI_DRAW_TEXT -> the core's overlay draw list (T7.1,
//                               core/overlay_drawlist.h), drawn on the present
//                               thread by core/overlay_d3d12. This build has no
//                               script draw natives: none of the 6,798 natives
//                               the shipped scripts call draws a rect or text,
//                               and none of the 31 uncalled handlers has that
//                               shape (T1.6). The scripts' UI goes through
//                               DATABINDING/UIAPPS. Text is copied; `font` picks
//                               the overlay face (0 regular, 1 bold, 2 display;
//                               others regular); align is clamped to 0..2.
//
// Control actions are atStringHash("INPUT_...") of the rage::InputType names
// (par dump enum rage__InputType; the scripts pass e.g. INPUT_MOVE_LR =
// 0x4D8FB4C1 to IS_CONTROL_JUST_PRESSED).
#pragma once
#include "core/joaat.h"
#include "core/native_context.h"
#include "core/overlay_drawlist.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace shvi::gta6 {

inline constexpr std::array<std::uint32_t, 14> kMenuControls{{
    Joaat("INPUT_FRONTEND_UP"),     Joaat("INPUT_FRONTEND_DOWN"),   Joaat("INPUT_FRONTEND_LEFT"),
    Joaat("INPUT_FRONTEND_RIGHT"),  Joaat("INPUT_FRONTEND_ACCEPT"), Joaat("INPUT_FRONTEND_CANCEL"),
    Joaat("INPUT_FRONTEND_RDOWN"),  Joaat("INPUT_FRONTEND_RRIGHT"), Joaat("INPUT_PHONE"),
    Joaat("INPUT_CHARACTER_WHEEL"), Joaat("INPUT_SELECT_WEAPON_UNARMED"), Joaat("INPUT_ATTACK"),
    Joaat("INPUT_AIM"),             Joaat("INPUT_MELEE_ATTACK"),
}};
static_assert(Joaat("INPUT_MOVE_LR") == 0x4D8FB4C1u, "the hash scripts pass for INPUT_MOVE_LR");

// Control actions for Freecam silencing (with disableRelated=true so shared physical inputs stay suppressed).
// Pause and Map controls (INPUT_FRONTEND_PAUSE*, INPUT_MAP, INPUT_SELECT_RADAR_MODE, menu tabs) stay enabled.
inline constexpr std::array<std::uint32_t, 112> kFreecamControls{{
    Joaat("INPUT_MOVE_LR"),                               Joaat("INPUT_MOVE_UD"),
    Joaat("INPUT_MOVE_UP_ONLY"),                          Joaat("INPUT_MOVE_DOWN_ONLY"),
    Joaat("INPUT_MOVE_LEFT_ONLY"),                        Joaat("INPUT_MOVE_RIGHT_ONLY"),
    Joaat("INPUT_LOOK_LR"),                               Joaat("INPUT_LOOK_UD"),
    Joaat("INPUT_VEH_MOVE_LR"),                           Joaat("INPUT_VEH_MOVE_UD"),
    Joaat("INPUT_VEH_MOVE_UP_ONLY"),                      Joaat("INPUT_VEH_MOVE_LEFT_ONLY"),
    Joaat("INPUT_VEH_MOVE_RIGHT_ONLY"),                   Joaat("INPUT_SELECT_WEAPON"),
    Joaat("INPUT_OPEN_WHEEL_MENU"),                       Joaat("INPUT_HUD_QUICK_SELECT_QUICK_USE_PRIMARY"),
    Joaat("INPUT_HUD_QUICK_SELECT_QUICK_USE_SECONDARY"),  Joaat("INPUT_HUD_QUICK_SELECT_ENTER_MODIFY_MODE"),
    Joaat("INPUT_SCRIPT_LB"),                             Joaat("INPUT_SCRIPT_RB"),
    Joaat("INPUT_SCRIPT_LT"),                             Joaat("INPUT_SCRIPT_RT"),
    Joaat("INPUT_SCRIPT_RDOWN"),                          Joaat("INPUT_SCRIPT_RRIGHT"),
    Joaat("INPUT_SCRIPT_RUP"),                            Joaat("INPUT_SCRIPT_RS"),
    Joaat("INPUT_SCRIPT_PAD_DOWN"),                       Joaat("INPUT_SCRIPT_PAD_LEFT"),
    Joaat("INPUT_SCRIPT_PAD_RIGHT"),                      Joaat("INPUT_QUICK_EQUIP_WEAPON"),
    Joaat("INPUT_HOLSTER_WEAPON"),                        Joaat("INPUT_TOGGLE_HOLSTER"),
    Joaat("INPUT_WEAPON_WHEEL_UD"),                       Joaat("INPUT_WEAPON_WHEEL_LR"),
    Joaat("INPUT_WEAPON_WHEEL_NEXT"),                     Joaat("INPUT_WEAPON_WHEEL_PREV"),
    Joaat("INPUT_NEXT_WEAPON"),                           Joaat("INPUT_PREV_WEAPON"),
    Joaat("INPUT_SELECT_WEAPON_UNARMED"),                 Joaat("INPUT_QUICK_EQUIP_ITEM"),
    Joaat("INPUT_DROP_WEAPON"),                           Joaat("INPUT_RELOAD"),
    Joaat("INPUT_LOOK_BEHIND"),                           Joaat("INPUT_VEH_LOOK_BEHIND"),
    Joaat("INPUT_SPECIAL_ABILITY"),                       Joaat("INPUT_SPECIAL_ABILITY_SECONDARY"),
    Joaat("INPUT_SPECIAL_ABILITY_PC"),                    Joaat("INPUT_ACCURATE_AIM"),
    Joaat("INPUT_DUCK"),                                  Joaat("INPUT_VEH_HORN"),
    Joaat("INPUT_VEH_CIN_CAM"),                           Joaat("INPUT_DETONATE"),
    Joaat("INPUT_COVER"),                                 Joaat("INPUT_AIM"),
    Joaat("INPUT_ATTACK"),                                Joaat("INPUT_ATTACK2"),
    Joaat("INPUT_VEH_ACCELERATE"),                        Joaat("INPUT_VEH_BRAKE"),
    Joaat("INPUT_VEH_HANDBRAKE"),                         Joaat("INPUT_VEH_CAR_ACCELERATE"),
    Joaat("INPUT_VEH_CAR_BRAKE"),                         Joaat("INPUT_VEH_CAR_TURN_LR"),
    Joaat("INPUT_VEH_CAR_ATTACK"),                        Joaat("INPUT_VEH_PASSENGER_ATTACK"),
    Joaat("INPUT_VEH_JUMP"),                              Joaat("INPUT_VEH_BOAT_ACCELERATE"),
    Joaat("INPUT_VEH_BOAT_TURN_LR"),                      Joaat("INPUT_VEH_AIM"),
    Joaat("INPUT_VEH_PASSENGER_AIM"),                     Joaat("INPUT_VEH_ATTACK"),
    Joaat("INPUT_VEH_ATTACK2"),                           Joaat("INPUT_VEH_NEXT_RADIO"),
    Joaat("INPUT_VEH_PREV_RADIO"),                        Joaat("INPUT_VEH_RADIO_WHEEL"),
    Joaat("INPUT_JUMP"),                                  Joaat("INPUT_SPRINT"),
    Joaat("INPUT_ENTER"),                                 Joaat("INPUT_VEH_EXIT"),
    Joaat("INPUT_MELEE_ATTACK"),                          Joaat("INPUT_MELEE_ATTACK_LIGHT"),
    Joaat("INPUT_MELEE_ATTACK_HEAVY"),                    Joaat("INPUT_MELEE_ATTACK_ALTERNATE"),
    Joaat("INPUT_MELEE_BLOCK"),                           Joaat("INPUT_MELEE_GRAPPLE"),
    Joaat("INPUT_MELEE_GRAPPLE_ATTACK"),                  Joaat("INPUT_CONTEXT"),
    Joaat("INPUT_CONTEXT_SECONDARY"),                     Joaat("INPUT_CONTEXT_A"),
    Joaat("INPUT_CONTEXT_B"),                             Joaat("INPUT_CONTEXT_X"),
    Joaat("INPUT_CONTEXT_Y"),                             Joaat("INPUT_CONTEXT_LT"),
    Joaat("INPUT_CONTEXT_RT"),                            Joaat("INPUT_PICKUP"),
    Joaat("INPUT_TALK"),                                  Joaat("INPUT_INTERACT_LOCKON"),
    Joaat("INPUT_PHONE"),                                 Joaat("INPUT_CHARACTER_WHEEL"),
    Joaat("INPUT_NEXT_CAMERA"),                           Joaat("INPUT_INTERACTION_MENU"),
    Joaat("INPUT_HUD_SPECIAL"),                           Joaat("INPUT_REVEAL_HUD"),
    Joaat("INPUT_MULTIPLAYER_INFO"),                      Joaat("INPUT_CINEMATIC_SLOWMO"),
    Joaat("INPUT_FRONTEND_UP"),                           Joaat("INPUT_FRONTEND_DOWN"),
    Joaat("INPUT_FRONTEND_LEFT"),                         Joaat("INPUT_FRONTEND_RIGHT"),
    Joaat("INPUT_FRONTEND_ACCEPT"),                       Joaat("INPUT_FRONTEND_CANCEL"),
    Joaat("INPUT_FRONTEND_RDOWN"),                        Joaat("INPUT_FRONTEND_RRIGHT"),
}};

inline constexpr std::array<std::uint32_t, 21> kWeaponWheelControls{{
    Joaat("INPUT_OPEN_WHEEL_MENU"),
    Joaat("INPUT_HUD_QUICK_SELECT_QUICK_USE_PRIMARY"),
    Joaat("INPUT_HUD_QUICK_SELECT_QUICK_USE_SECONDARY"),
    Joaat("INPUT_HUD_QUICK_SELECT_ENTER_MODIFY_MODE"),
    Joaat("INPUT_SCRIPT_LB"),
    Joaat("INPUT_VEH_AIM"),
    Joaat("INPUT_VEH_PASSENGER_AIM"),
    Joaat("INPUT_VEH_ATTACK"),
    Joaat("INPUT_VEH_RADIO_WHEEL"),
    Joaat("INPUT_SELECT_WEAPON"),
    Joaat("INPUT_WEAPON_WHEEL_UD"),
    Joaat("INPUT_WEAPON_WHEEL_LR"),
    Joaat("INPUT_WEAPON_WHEEL_NEXT"),
    Joaat("INPUT_WEAPON_WHEEL_PREV"),
    Joaat("INPUT_NEXT_WEAPON"),
    Joaat("INPUT_PREV_WEAPON"),
    Joaat("INPUT_SELECT_WEAPON_UNARMED"),
    Joaat("INPUT_QUICK_EQUIP_ITEM"),
    Joaat("INPUT_QUICK_EQUIP_WEAPON"),
    Joaat("INPUT_HOLSTER_WEAPON"),
    Joaat("INPUT_TOGGLE_HOLSTER"),
}};
static_assert(Joaat("INPUT_HUD_QUICK_SELECT_QUICK_USE_PRIMARY") == 0x2401939Bu,
              "verified GTA VI L1 quick-select primary hash");
static_assert(Joaat("INPUT_OPEN_WHEEL_MENU") == 0xAC4BD4F1u, "verified GTA VI wheel menu hash");

inline void DisableWeaponWheelControls(rage::ViNativeHandler disableControlAction) {
    if (!disableControlAction) return;
    // GTA VI dispatches group 0 (PLAYER_CONTROL) and group 2 (FRONTEND_CONTROL) to separate CControl objects.
    for (std::uint32_t group : {0u, 2u}) {
        for (std::uint32_t c : kWeaponWheelControls) {
            std::uint64_t args[3] = {group, c, 1};  // disableRelated = true
            std::uint64_t ret[4] = {};
            rage::ViNativeContext ctx{args, ret, 3, 0};
            disableControlAction(&ctx);
        }
    }
}

inline void DisableFreecamControls(rage::ViNativeHandler disableControlAction, bool blockLook = true,
                                   std::uint32_t group = 0) {
    if (!disableControlAction) return;
    for (std::uint32_t c : kFreecamControls) {
        if (!blockLook && (c == Joaat("INPUT_LOOK_LR") || c == Joaat("INPUT_LOOK_UD"))) continue;
        std::uint64_t args[3] = {group, c, 1};  // disableRelated = true
        std::uint64_t ret[4] = {};
        rage::ViNativeContext ctx{args, ret, 3, 0};
        disableControlAction(&ctx);
    }
    for (std::uint32_t c : kWeaponWheelControls) {
        std::uint64_t args[3] = {2u, c, 1};  // FRONTEND_CONTROL
        std::uint64_t ret[4] = {};
        rage::ViNativeContext ctx{args, ret, 3, 0};
        disableControlAction(&ctx);
    }
}

// Calls DISABLE_CONTROL_ACTION(group, control, disableRelated) the way the VM does:
// three 8-byte cells, no results.
inline void DisableControls(rage::ViNativeHandler disableControlAction, std::uint32_t group = 0) {
    if (!disableControlAction) return;
    for (std::uint32_t c : kMenuControls) {
        std::uint64_t args[3] = {group, c, 0};
        std::uint64_t ret[4] = {};
        rage::ViNativeContext ctx{args, ret, 3, 0};
        disableControlAction(&ctx);
    }
}

// UI_DRAW_RECT(x, y, w, h, rgba) -> overlay draw list (back frame).
inline void UiDrawRect(float x, float y, float w, float h, std::uint32_t rgba) {
    overlay::GlobalDrawList().AddRect(x, y, w, h, rgba);
}

// UI_DRAW_TEXT(utf8, x, y, scale, font, rgba, align). Null text is ignored.
inline void UiDrawText(const char* utf8, float x, float y, float scale, std::int32_t font, std::uint32_t rgba,
                       std::int32_t align) {
    if (!utf8) return;
    int a = align < 0 ? 0 : align > 2 ? 2 : align;
    overlay::GlobalDrawList().AddText(std::string_view(utf8), x, y, scale, rgba, a, font);
}

}  // namespace shvi::gta6
