// Shared context of the `nightfire` application: the disc data loaded once at
// boot (menu script, MP/SP tables, HUD data, music table) plus the persisted
// settings. Sessions (SP / MP / driving, see session_*.hpp) borrow it.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "assets/elf.hpp"
#include "assets/game_files.hpp"
#include "assets/hud_data.hpp"
#include "assets/level_music.hpp"
#include "assets/menu_file.hpp"
#include "assets/mp_data.hpp"
#include "assets/sp_menu.hpp"
#include "assets/ui_assets.hpp"
#include "core/math.hpp"
#include "render/level_renderer.hpp"  // Camera

namespace nf::app {

// Persisted settings and the configured extracted game-data directory.
// Stored as key=value in the platform user config directory.
// Platform config-path details are handled by config.cpp. Options pages edit
// the live GameOptions/PlayerOptions and write them back on change.
struct AppConfig {
    std::string game_dir;
    // Audio (P_CNAVOPTIONS sliders 0x134/0x135, applied via SFXSetVolume/SFXMusicSetVolume).
    int sfx_volume = 100;
    int music_volume = 70;
    // Controls (P_CNCONTROLS per-player: style + Y inversion).
    int controller_style = 7;
    bool invert_y = false;
    int mouse_look_sensitivity = 150;  // percent of the base mouse rotation
    // Session options (P_CNOPTIONS radios, PlayerSetting bytes; see GameOptions).
    bool vibration = false;
    bool auto_aim = false;
    bool crosshairs = true;
    bool crouch_toggle = true;
    bool manual_aim = false;
    bool weapon_auto_switch = false;
    bool hud_always_on = false;
    // `widescreen` mirrors the original AV option; pillarbox explicitly opts into
    // the original 4:3 viewport. With it off, views use the actual window aspect.
    int speaker = 1;
    bool widescreen = false;
    bool pillarbox = false;
    int screen_x = 0, screen_y = 0;
    // Settings screen (not on the disc): display and opt-in accessibility. Defaults keep the original look.
    bool fullscreen = false;
    bool vsync = true;
    int msaa_samples = 0;           // 0, 2 or 4. Applied when the window is created.
    int texture_filtering = 8;      // 0 original (no mipmaps), 1 trilinear, 2..16 anisotropic; applies at level load
    // --lighting original also restores the original texture filtering, for comparisons with the PS2 picture.
    int use_texture_filtering() const { return lighting_override == 0 ? 0 : texture_filtering; }
    bool texture_mods = true;       // load PNGs from <game data>/texture-overrides (README "Texture mods")
    bool enhanced_lighting = true;  // PostFx: float scene target, bloom and highlight roll-off (off = the PS2 picture)
    bool ambient_occlusion = true;  // screen-space contact shadows; needs enhanced_lighting
    bool fxaa = true;               // post-process edge smoothing; needs enhanced_lighting
    bool dynamic_lights = true;     // muzzle flashes and explosions light the world; needs enhanced_lighting
    bool surface_detail = true;     // bump and specular from per-texture normal maps; needs enhanced_lighting
    bool impact_effects = true;     // bullet marks and debris made for each material (off = the PS2 dot and puff)
    bool sound_occlusion = true;    // sounds behind walls are muffled, the weather too from indoors (off = the PS2 mix)
    int lighting_override = -1;     // --lighting original|enhanced for this run only (never saved); -1 = the setting
    bool use_enhanced_lighting() const { return lighting_override < 0 ? enhanced_lighting : lighting_override != 0; }
    int crosshair_style = 0;        // 0 the game's crosshair, else ui::CrosshairStyle
    bool high_contrast = false;     // HUD text and menu prompts on dark plates with a solid outline
    bool colorblind_teams = false;  // team colours from a colour-blind-safe pair, plus team shapes
    std::vector<std::string> favourite_servers;   // server browser favourites (IPv4:port), one config line each
    // Last used profile / SP difficulty (convenience, not on the disc).
    std::string profile;
    int difficulty = 1;  // 0 Agent, 1 Secret Agent, 2 00 Agent
    // Fixed gameplay logic rate for this process; selected by --logic-hz and not persisted.
    int logic_hz = 60;
    // Debug display preferences for the current run, retained across map transitions.
    bool sp_debug_mission = false;
    bool sp_debug_collision = false;
    bool sp_debug_markers = false;      // F9 / --debug markers: lights, start points, NPC and pickup placements
    long sp_debug_kill_tick = -1;       // --debug kill=N: kill every NPC within 40 m at logic tick N (headless tests)
};

std::filesystem::path config_path();
std::filesystem::path user_data_path();
bool load_config(const std::filesystem::path& path, AppConfig& cfg);
bool save_config(const std::filesystem::path& path, const AppConfig& cfg);

// Everything loaded from the disc at boot. `assets` carries the frontend
// sprites + strings; sessions add their level's sprites to it.
struct AppContext {
    std::string gamedir;
    GameFiles files;
    Elf32 action_elf;
    UiAssets assets;
    MenuFile menu;
    MpData mp_data;
    SpMenuData sp_data;
    HudData hud_data;
    LevelMusicTable music;

    AppContext(const std::string& gamedir, GameFiles files, Elf32 elf, UiAssets assets, MenuFile menu, MpData mp,
               SpMenuData sp, HudData hud, LevelMusicTable music);
};

std::unique_ptr<AppContext> load_context(const std::string& gamedir);

// Camera helpers (nfgame convention: Camera looks down -Z at yaw 0, the
// player down +Z, so the camera yaw is the player yaw + pi).
Camera camera_for_eye_yaw_pitch(const Vec3& eye, float yaw, float pitch);
// Game viewport: Hor+ uses the actual window aspect unless the saved 4:3 pillarbox
// option is enabled.
float game_aspect(const AppConfig& cfg);
float camera_aspect(int width, int height);
struct GameView {
    int x = 0, y = 0, w = 0, h = 0;  // window pixels, origin top left
    float aspect = 4.0f / 3.0f;
};
GameView game_view(const AppConfig& cfg, int width, int height);

}  // namespace nf::app
