// Driving mission session: build, tick, draw, text HUD, pause, headless shots.
#include "app/session_drive.hpp"
#include "app/campaign_results.hpp"
#include "app/movie.hpp"
#include "app/paris_intro_view.hpp"

#include <unordered_map>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <tuple>
#include <utility>
#include <vector>

#include "audio/driving_mixer.hpp"
#include "assets/menu_validate.hpp"
#include "assets/big_archive.hpp"
#include "assets/eagl_anim.hpp"
#include "assets/eagl_model.hpp"
#include "driving/actor_render.hpp"
#include "driving/drive_session.hpp"
#include "driving/driving_level.hpp"
#include "driving/input_script.hpp"
#include "driving/mission.hpp"
#include "driving/paris_audio.hpp"
#include "driving/particles.hpp"
#include "driving/scene_renderer.hpp"
#include "driving/snow_tracks.hpp"
#include "driving/vehicle_params.hpp"
#include "game/drone_render.hpp"
#include "game/local_pad.hpp"
#include "game/plr_stats.hpp"
#include "render/post_fx.hpp"
#include "render/gl.hpp"
#include "ui/frontend.hpp"
#include "ui/hud.hpp"
#include "ui/prompts.hpp"

namespace nf::app {
namespace driving_app = nf::driving;

namespace {


constexpr std::uint32_t kSubHudAtlas = 0x03ffff82;
constexpr std::uint32_t kSubHudTargetAtlas = 0x03ffff83;
constexpr std::uint32_t kPageEndMission = 0x40000042;

void load_driving_hud_atlases(driving_app::DrivingLevel& level, SpriteLibrary& sprites) {
    const auto bytes = level.read_file("data\\gfx\\data\\hudNTSC.gal");
    const Bytes all(bytes);
    // The driving HUD GAL embeds the base and targeting SHPS atlases in separate libraries.
    int found = 0;
    for (std::size_t i = 0; i + 16 <= all.size() && found < 2; i += 16) {
        if (std::string_view(reinterpret_cast<const char*>(all.data() + i), 4) != "SHPS") continue;
        const auto size = load<std::uint32_t>(all, i + 4);
        if (size < 16 || size > all.size() - i) continue;
        auto ssh = parse_ssh(all.subspan(i, size));
        i += (size + 15) / 16 * 16 - 16;
        const std::uint32_t id = ssh.find("hbor") ? kSubHudAtlas : ssh.find("zone") ? kSubHudTargetAtlas : 0;
        if (!id) continue;
        for (auto& image : ssh.images)
            if (image.name == "MAIN" && image.width == 256 && image.height == 256) {
                sprites.add(id, {0, image.width, image.height, 1, 1, std::move(image.rgba)});
                ++found;
                break;
            }
    }
    if (found != 2) throw FormatError("Driving HUD atlases are missing");
}

PadState drive_pad(SDL_Gamepad* gamepad, bool gunner, bool submarine) {
    PadState pad;
    const bool* k = SDL_GetKeyboardState(nullptr);
    auto key = [&](SDL_Scancode a, SDL_Scancode b = SDL_SCANCODE_UNKNOWN) {
        return k[a] || (b != SDL_SCANCODE_UNKNOWN && k[b]);
    };
    const SDL_MouseButtonFlags mouse = SDL_GetMouseState(nullptr, nullptr);
    pad.buttons = input_bindings().keyboard_buttons(InputContext::Driving, k, mouse);
    const int steer = int(key(SDL_SCANCODE_D, SDL_SCANCODE_RIGHT)) - int(key(SDL_SCANCODE_A, SDL_SCANCODE_LEFT));
    if (steer != 0) pad.lx = steer < 0 ? 0 : 255;
    if (gamepad) {
        pad.buttons |= input_bindings().gamepad_buttons(InputContext::Driving, gamepad);
        auto axis = [&](SDL_GamepadAxis id, std::uint8_t& value, bool invert = false) {
            const int raw = SDL_GetGamepadAxis(gamepad, id);
            if (std::abs(raw) > 8000)
                value = std::uint8_t(std::clamp((invert ? -raw : raw) / 128 + 128, 0, 255));
        };
        axis(SDL_GAMEPAD_AXIS_LEFTX, pad.lx);
        // The original submarine dives when the left stick is pushed forward.
        if (gunner || submarine) axis(SDL_GAMEPAD_AXIS_LEFTY, pad.ly, submarine);
        if (gunner) {
            axis(SDL_GAMEPAD_AXIS_RIGHTX, pad.rx);
            axis(SDL_GAMEPAD_AXIS_RIGHTY, pad.ry);
        }
    }
    if (gunner) {
        const int pitch = int(key(SDL_SCANCODE_S, SDL_SCANCODE_DOWN)) - int(key(SDL_SCANCODE_W, SDL_SCANCODE_UP));
        if (pitch != 0) pad.ly = pitch < 0 ? 0 : 255;
        if (k[SDL_SCANCODE_SPACE]) pad.buttons |= kPadR1;
        if (k[SDL_SCANCODE_LSHIFT]) pad.buttons |= kPadL1;
    } else if (submarine) {
        const int pitch = int(key(SDL_SCANCODE_LCTRL, SDL_SCANCODE_RCTRL)) - int(key(SDL_SCANCODE_SPACE));
        if (pitch != 0) pad.ly = pitch < 0 ? 0 : 255;
    }
    return pad;
}

// Small untextured octahedron for projectiles/pickups (same stand-in as nfdrive).
driving_app::SceneMesh drive_marker(float r, std::uint32_t color) {
    driving_app::SceneMesh m;
    driving_app::MeshBatch b;
    const float v[6][3] = {{r, 0, 0}, {-r, 0, 0}, {0, r, 0}, {0, -r, 0}, {0, 0, r}, {0, 0, -r}};
    for (auto& p : v) b.vertices.push_back({{p[0], p[1], p[2]}, {0, 0}, color});
    const int t[8][3] = {{0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4}, {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}};
    for (auto& tri : t) {
        b.indices.push_back(tri[0]);
        b.indices.push_back(tri[1]);
        b.indices.push_back(tri[2]);
    }
    m.batches.push_back(std::move(b));
    return m;
}

// Frontend/drive-menu pad: the shared menu bindings from the keyboard plus a gamepad.
// Height of a rider's actor origin above the enemy sled's origin (the port's; the seat marker is not read).

// The chalet's guests by special-ped id (records of 76 bytes at 0x36a2c8 in DRIVING.ELF: idle clip, reaction
// clip, character string). A table here until the host reads the executable's own.
struct ChaletGuestActor {
    int id;
    std::string_view actor, idle, react;
};
constexpr ChaletGuestActor kChaletGuestActors[] = {
    {1, "1.p_fjack.b_fjacka.100", "S_SLP_Fem_Sitting0", "S_SLP_Fem_React0"},
    {2, "1.p_fjack.b_fjackb.100", "S_SLP_Fem_Sitting1", "S_SLP_Fem_React1"},
    {3, "1.p_fswet.b_fsweta.100", "S_SLP_Fem_Sitting2", "S_SLP_Fem_React2"},
    {4, "0.p_mbord.b_mborda.100", "S_SLP_Male_Sitting0", "S_SLP_Male_React0"},
    {5, "0.p_mbord.b_mbordb.100", "S_SLP_Male_Sitting1", "S_SLP_Male_React1"},
    {6, "0.p_mswet.b_msweta.100", "S_SLP_Male_Sitting2", "S_SLP_Male_React2"},
};
// The three snow soldiers of the character table at 0x327ba8, entries 21..23. That a soldier's record picks
// its entry with the word at +0x5C is inferred from the values (21, 22, 23), not read in the code.
constexpr std::string_view kSoldierActors[] = {
    "2.h_snow.h_snow.t_snow.100", "2.h_snowt.h_snowt.t_snow.100", "2.h_snowt.h_snowt1.t_snow.100"};
// Scripted entrances by the soldier record's code at +0x70 (table 0x327ac8), clips of bank `mefs`.
constexpr std::pair<int, std::string_view> kSoldierEntries[] = {
    {31, "S_MEFS_MG_2RTF_1"}, {32, "S_MEFS_MG_2RTF_2"}, {33, "S_MEFS_B_Walk2RTFL90"}, {34, "S_MEFS_B_Walk2RTFR90"},
    {35, "S_MEFS_MG_Duck2Fire2Duck2RTF"}, {36, "S_MEFS_MG_Duck2RTF"}, {38, "S_MEFS_MG_Hide2RTFR90"},
    {39, "S_MEFS_MG_JOG2Wave2RTF"}, {41, "S_MEFS_MG_RunFire2RTF0"}, {42, "S_MEFS_MG_RunToAlarm"},
    {43, "S_MEFS_MG_L902RTF_1"}, {44, "S_MEFS_MG_L902RTF_2"}, {45, "S_MEFS_MG_SomersaultL"},
    {46, "S_MEFS_MG_SomersaultR"}, {47, "S_MEFS_MG_R902RTF_1"}, {48, "S_MEFS_MG_R902RTF_2"},
};
Vec3 unit(const Vec3& v) {
    const float size = length(v);
    return size > 1e-6f ? v * (1.0f / size) : Vec3{};
}
// World position of a point of a character's own floor plane (x, z in its model space).
Vec3 actor_floor_point(const Mat4& world, const Vec3& model) {
    return {world[0] * model[0] + world[8] * model[2] + world[12], world[13],
            world[2] * model[0] + world[10] * model[2] + world[14]};
}

PadState drive_menu_pad(SDL_Gamepad* gamepad) { return input_bindings().sample(InputContext::Menu, gamepad); }

// Build a seated pose on the ACTION humanoid rig. The DRIVING rider animation
// bank has a different format. Seat and grip positions are in sled space.
Palette seated_rider(const CharacterBank& bank, const SkinDef& skin, bool gunner) {
    const Skeleton& skeleton = *bank.skeleton(skin.skeleton);
    const Palette bind = bind_palette(skin, skeleton);
    Pose pose = rest_pose(skeleton, &skin);
    if (skin.parent.size() <= 0x38) return bind;
    for (std::size_t i = 0; i < skin.parent.size(); ++i) {
        const auto parent = skin.bone_parent(i);
        const Vec3 p = transform_point(bind.world[i], {});
        pose.translation[i] = parent == 0x7f ? p : p - transform_point(bind.world[parent], {});
    }
    const auto pitch = [](float angle) { return Quat{std::sin(angle * 0.5f), 0, 0, std::cos(angle * 0.5f)}; };
    const auto turn_between = [](const Vec3& from, const Vec3& to) {
        const Vec3 axis = cross(from, to);
        const float w = length(from) * length(to) + dot(from, to);
        const float norm = std::sqrt(dot(axis, axis) + w * w);
        return Quat{axis[0] / norm, axis[1] / norm, axis[2] / norm, w / norm};
    };
    pose.rotation[1] = pitch(gunner ? 0.14f : 0.28f);
    pose.rotation[5] = pitch(gunner ? -0.10f : -0.18f);
    for (const auto& [hip, knee, sign] : {std::tuple{0x31, 0x32, -1.0f}, std::tuple{0x35, 0x36, 1.0f}}) {
        pose.rotation[hip] = turn_between(pose.translation[knee], {0.13f * sign, -0.10f, 0.42f});
        pose.rotation[knee] = pitch(1.64f);
    }
    for (const auto& [shoulder, elbow, wrist, sign] :
         {std::tuple{0x13, 0x14, 0x15, 1.0f}, std::tuple{0x1f, 0x20, 0x23, -1.0f}}) {
        pose.rotation[shoulder] = turn_between(pose.translation[elbow], {0.04f * sign, -0.20f, 0.23f});
        const Mat4 shoulder_rotation = quat_trans_to_mat(pose.rotation[shoulder], {});
        const Vec3 reach{-0.10f * sign, gunner ? 0.05f : 0.11f, 0.24f};
        const Vec3 local_reach{
            dot(reach, {shoulder_rotation[0], shoulder_rotation[1], shoulder_rotation[2]}),
            dot(reach, {shoulder_rotation[4], shoulder_rotation[5], shoulder_rotation[6]}),
            dot(reach, {shoulder_rotation[8], shoulder_rotation[9], shoulder_rotation[10]}),
        };
        pose.rotation[elbow] = turn_between(pose.translation[wrist], local_reach);
    }
    return build_palette(skin, pose);
}

// Where a vehicle model's body part sits in its assembled frame (the `in` bind table's record of part 0).
// The attribute file's seat markers are taken to be offsets from this point; that reading puts the riders on
// their seats, the link itself was not traced in the game's code.
Vec3 vehicle_body_origin(const CarpFile& carp) {
    const CarpEntry* table = carp.find("in", 0);
    if (!table) return {};
    const Bytes records = carp.payload(*table);
    for (std::size_t i = 0; i < table->count && (i + 1) * 64 <= records.size(); ++i)
        if (load<std::uint16_t>(records, i * 64 + 28) == 0)
            return {load<float>(records, i * 64 + 48), load<float>(records, i * 64 + 52), load<float>(records, i * 64 + 56)};
    return {};
}

Vec3 seat_marker(driving_app::DrivingLevel& level, std::string_view car, std::string_view key, const Vec3& origin) {
    const auto v = level.vehicle_attributes(car).get_vec4(key);
    return origin + Vec3{v[0], v[1], v[2]};
}

// Rotation about the vertical through `pivot`, turning +z towards +x.
Mat4 yaw_about(const Vec3& pivot, float yaw) {
    Mat4 turn = driving_app::actor_world_matrix(pivot, yaw);
    const Vec3 back = transform_point(turn, pivot * -1.0f);
    turn[12] = back[0], turn[13] = back[1], turn[14] = back[2];
    return turn;
}

driving_app::SceneMesh pursuit_sled_mesh(driving_app::DrivingLevel& level) {
    const auto bytes = level.read_file("data\\car\\model\\small_snowmobile.crp");
    const CarpFile carp(bytes);
    const auto parts = driving_app::build_vehicle_parts(carp, carp.load_elf(), true);
    return driving_app::build_bound_vehicle_body(carp, parts, 9);
}
}  // namespace

struct DriveSessionApp::Impl {
    Impl(AppContext& c, Window& w, ui::Renderer& u, ui::TextRenderer& t, std::string l, std::string car,
         const AppConfig& cfg, bool muted, std::optional<driving_app::DrivingCheckpoint> start,
         audio::AudioSystem* menu_sound)
        : ctx(c), window(w), ui(u), text(t), level_name(std::move(l)), car_name(std::move(car)),
          config(cfg), mute(muted), checkpoint(start), menu_audio(menu_sound) {}

    AppContext& ctx;
    Window& window;
    ui::Renderer& ui;
    ui::TextRenderer& text;
    std::string level_name, car_name;
    AppConfig config;
    bool mute;
    std::optional<driving_app::DrivingCheckpoint> checkpoint;
    audio::AudioSystem* menu_audio;

    std::unique_ptr<driving_app::DrivingLevel> level;
    const driving_app::LevelDesc* desc = nullptr;
    std::unique_ptr<driving_app::Mission> mission;
    std::unique_ptr<driving_app::SceneRenderer> renderer;
    std::unique_ptr<PostFx> postfx;   // enhanced lighting (AppConfig::enhanced_lighting), else null
    std::optional<driving_app::SceneRenderer::Handle> sea_plane;   // opaque sea under the island's flight levels
    float object_sun = 1.0f;          // underwater: smoothed sunlight share at the player (caustics on moving objects)
    bool vehicle_reflections = false; // the player's car has paint / glass finishes to reflect in
    std::unique_ptr<ParisIntroView> paris_view;
    driving_app::SceneRenderer::Handle track_handle{};
    driving_app::SceneRenderer::Handle sky_handle{}, snow_underlay{};
    driving_app::SceneRenderer::Handle body_handle{}, gunner_body_handle{};
    std::vector<driving_app::SceneRenderer::Handle> island_launcher_handles;
    std::vector<driving_app::SceneRenderer::Handle> island_finale_props;
    PlrStats island_completed_stats;
    float island_completed_seconds = 0.0f;
    std::vector<driving_app::SceneRenderer::Handle> sub_part_handles;
    driving_app::SceneRenderer::Handle wheel_handles[4]{};
    struct AiHandles {
        driving_app::SceneRenderer::Handle body{};
        driving_app::SceneRenderer::Handle wheels[4]{};
    };
    std::vector<AiHandles> ai_handles;
    driving_app::SceneRenderer::Handle shot_handle{};
    driving_app::SceneRenderer::Handle vanquish_missile_flame{};
    driving_app::SceneRenderer::Handle pickup_handle{};
    std::optional<driving_app::SceneRenderer::Handle> descent_mine;
    std::array<driving_app::SceneRenderer::Handle, 2 * driving_app::kDescentSensorGrids.size()> descent_grid{};
    std::array<driving_app::SceneRenderer::Handle, driving_app::kDescentSensorGrids.size()> descent_grid_inactive{};
    std::array<driving_app::SceneRenderer::Handle, 2 * driving_app::kDescentGates.size()> descent_gate{};
    std::array<driving_app::SceneRenderer::Handle, driving_app::kIslandGates.size()> island_gates{};
    std::array<driving_app::SceneRenderer::Handle, driving_app::kIslandCanyonMeshes.size()> island_canyon_meshes{};
    std::array<driving_app::SceneRenderer::Handle, driving_app::kIslandSentinelCount> island_sleeves{};
    std::array<std::vector<driving_app::SceneRenderer::Handle>, driving_app::kIslandSentinelCount> island_sentinels;
    driving_app::SceneRenderer::Handle island_laser{};
    std::array<driving_app::SceneRenderer::Handle, driving_app::kDescentWreckParts.size()> descent_wreck{};
    std::array<driving_app::SceneRenderer::Handle, driving_app::kDescentCharges.size()> descent_charges{};
    std::array<audio::DrivingAudio::VoiceId, driving_app::kDescentSensorGrids.size()> descent_grid_hum{};
    std::unique_ptr<driving_app::ParticleSystem> particles;
    std::unique_ptr<driving_app::ParticleRenderer> particle_renderer;
    std::unique_ptr<driving_app::SnowTracks> snow_tracks;
    std::unique_ptr<driving_app::SnowTrackRenderer> snow_track_renderer;
    SDL_Gamepad* gamepad = nullptr;
    std::array<std::vector<driving_app::SceneRenderer::Handle>, 6> garage_doors;
    driving_app::SceneRenderer::Handle garage_intact{}, garage_wreck{}, garage_bomb{}, hill_token{};
    std::map<std::size_t, std::vector<driving_app::SceneRenderer::Handle>> scripted_props;
    std::vector<driving_app::SceneRenderer::Handle> barrel_handles, garage_fragments;
    std::array<driving_app::SceneRenderer::Handle, 4> bomb_digits{};
    std::array<driving_app::SceneRenderer::Handle, 2> castle_gate{};
    driving_app::SceneRenderer::Handle drain_grate{}, bridge_intact{}, bridge_ends{}, ravine_armor{};
    std::vector<driving_app::SceneRenderer::Handle> bridge_debris;
    std::vector<driving_app::SceneRenderer::Handle> paris_crane_ramp;
    driving_app::SceneRenderer::Handle chalet_door{}, chalet_door_exterior{};
    std::array<driving_app::SceneRenderer::Handle, 3> chalet_windows{};
    std::array<std::vector<driving_app::SceneRenderer::Handle>, 2> chalet_rails;
    SshFile helicopter_shapes;
    driving_app::SceneRenderer::Handle helicopter_body{}, helicopter_rotor{};
    driving_app::SceneRenderer::Handle gun_handle{}, gun_mount{}, muzzle_flash{};
    unsigned alpine_shots_seen = 0, flash_variant = 0;
    std::unique_ptr<Hud> health_hud;
    int shown_bond_tokens = 0;
    std::unique_ptr<CharacterBank> guard_bank;
    std::unique_ptr<CharacterRenderer> guard_renderer;
    std::vector<AnimSet> guard_anim_sets;
    std::vector<std::unique_ptr<CharacterInstance>> guards;
    Palette pursuit_rider;
    std::unique_ptr<CharacterBank> riders_bank;
    std::unique_ptr<CharacterRenderer> riders_renderer;
    struct SledRider {
        const SkinDef* skin = nullptr;
        Palette pose;
        Vec3 seat;
    };
    std::array<SledRider, 2> riders;
    driving_app::SceneRenderer::Handle pursuit_sled{};
    // The two-seat enemy sled (`supersnow`, the model Bond rides): the body, and the turret gun apart so it
    // can turn. Seat points are the models' own markers, in each model's assembled frame.
    // The script's other road vehicles (the van and the 4x4 of the road collision), by model name. `origin` is
    // the body's place in the assembled model, which is the point the script's splines move.
    struct SceneCar {
        driving_app::SceneRenderer::Handle handle{};
        std::unique_ptr<SshFile> shapes;
        Vec3 origin{};
    };
    std::map<std::string, SceneCar, std::less<>> scene_cars;
    driving_app::SceneRenderer::Handle crew_sled{}, crew_sled_gun{};
    SshFile crew_sled_shapes;
    bool have_crew_sled = false;
    Vec3 turret_pivot{}, rider_seat{0, 0.80f, 0}, driver_seat{0, 0.80f, 0}, gunner_seat{0, 0.80f, -0.8f};
    // The driving game's own rider: model `h_snow`, skeleton 2, clips from the banks `sm` (single-seat
    // rider) and `essm` (the two-seater's driver and gunner).
    std::unique_ptr<driving_app::ActorRenderer> actor_renderer;
    driving_app::ActorRenderer::Handle rider_actor{};
    std::optional<EaglSkeleton> rider_skeleton;
    std::optional<EaglBank> rider_clips, crew_clips;
    struct RiderAnim {
        std::unique_ptr<EaglPlayer> player;
        float hurt_seen = -10;
        bool dead = false;
        // The armed rider of a single-seat sled (AICharacterEnemySnow).
        enum class State { Neutral, Arming, Armed, Firing, Unarming, Hurting } state = State::Neutral;
        int next_fire = 0;                 // tick count before which no new fire clip starts
        float arm = 0, head = 0;           // how far the gun arm and the head are turned, radians
        float arm_weight = 0, head_weight = 0, head_rate = 0;
        int look_ticks = 0, look_hold = 0;
        std::optional<Mat4> dropped;       // the gun where the death clip let go of it
        float dropped_at = 0;
    };
    int rider_ticks = 0;
    std::vector<RiderAnim> rider_anims;   // two per guard: crew slot 0 and 1
    unsigned rider_pick = 0;
    // The other characters of the driving game, by character string ("<skeleton>.<model>.<textures>.<scale>").
    struct ActorKit {
        driving_app::ActorRenderer::Handle handle{};
        std::unique_ptr<EaglSkeleton> skeleton;
    };
    std::map<std::string, ActorKit, std::less<>> actor_kits;
    // The chalet's seated guests: bank `slp`, one looped sitting clip and one reaction each.
    std::optional<EaglBank> guest_clips;
    struct GuestAnim {
        const ActorKit* kit = nullptr;
        std::unique_ptr<EaglPlayer> player;
        const EaglClip* idle = nullptr;
        const EaglClip* react = nullptr;
        bool reacted = false;
    };
    std::vector<GuestAnim> guest_anims;
    // Soldiers on foot: bank `fsmg` or `fsb` by weapon, deaths from `fs`, scripted entrances from `mefs`.
    std::optional<EaglBank> soldier_mg, soldier_bazooka, soldier_deaths, soldier_entries;
    struct SoldierAnim {
        const ActorKit* kit = nullptr;
        std::unique_ptr<EaglPlayer> player;
        float hurt_seen = -10, fired_seen = -10;
        bool armed = false, fired = false, dead = false, in_place = false;
        // The frame the clips play in: always for a script soldier, and for the others once dead.
        bool fixed = false;
        Vec3 base{};
        float base_yaw = 0;
        // The weapon once it has left the hand: where it is and how fast it is falling.
        std::optional<Mat4> dropped;
        float dropped_at = 0;
        // A script soldier's state machine (AICharacterEnemyGround's states), run on the clips.
        enum class State { Initial, Neutral, Arming, Armed, Aiming, Firing, Reloading, Unarming, Hurting, Dodging, Avoiding, Dying };
        State state = State::Neutral;
        bool puppet = false, first_burst = true, stepped = false, stepped_out = false, must_step = false;
        int rounds = 25, last_step = -1;
        float next_fire = 0;
        EaglPose probe;
    };
    unsigned soldier_seed = 0x5eed1234u;
    std::vector<SoldierAnim> soldier_anims;
    std::array<SshFile, 2> gun_shapes;
    std::array<driving_app::SceneRenderer::Handle, 2> soldier_guns{};
    std::array<bool, 2> have_gun{};
    SshFile pursuit_shapes;
    std::unique_ptr<audio::DrivingAudio> drive_audio;
    std::optional<MenuFile> pause_menu;
    std::array<std::shared_ptr<const EaStream>, std::size(driving_app::AlpineEscape::kSpeech)> alpine_speech;
    // The mission's stream archives, kept open so a stream the script names is read when it is first asked for.
    std::unique_ptr<DrivingMission> alpine_streams;
    std::unique_ptr<BigArchive> alpine_speech_archive;
    std::map<std::string, std::shared_ptr<const EaStream>, std::less<>> alpine_stream_cache;
    audio::DrivingAudio::VoiceId sled_idle = 0, sled_cruise = 0, sled_snow = 0, heli_voice = 0;
    audio::DrivingAudio::VoiceId police_siren = 0;
    audio::DrivingAudio::VoiceId island_player_gun = 0;
    std::map<std::string, std::shared_ptr<const EaStream>, std::less<>> driving_radio;
    std::map<std::string_view, std::shared_ptr<const EaStream>> paris_scores;
    std::array<std::shared_ptr<const EaStream>, 2> descent_chase_score;
    static constexpr std::pair<int, std::string_view> kIslandRouteRadio[] = {
        {30, "jex1_r_q_1z.asf"}, {63, "jex1_r_alu_2b.asf"}, {36, "jex1_r_alu_13b.asf"},
    };
    std::array<std::shared_ptr<const EaStream>, 3> island_score;
    std::string_view paris_score;
    float paris_music_volume = 0.0f;
    float island_music_volume = 0.0f;
    Vec3 island_audio_position{};
    bool island_score_started = false, island_score_ended = false;
    std::array<bool, std::size(kIslandRouteRadio)> island_radio_played{};
    float guard_foot_offset = 0.0f;

    bool build() {
        desc = driving_app::find_level(level_name);
        if (!desc) {
            std::fprintf(stderr, "nightfire: unknown driving level %s\n", level_name.c_str());
            return false;
        }
        const bool alpine = desc->viv == "MIS3" && (car_name.empty() || car_name == "supersnow");
        const auto options = checkpoint_options();
        const auto point = checkpoint ? std::ranges::find(options, *checkpoint, &driving_app::DrivingCheckpointOption::checkpoint)
                                      : options.end();
        if (checkpoint && point == options.end()) {
            std::fprintf(stderr, "nightfire: this checkpoint requires the original mission vehicle\n");
            return false;
        }
        using Alpine = driving_app::AlpineEscape;
        constexpr auto& shutters = Alpine::kShutters;
        std::vector<driving_app::DetachedTrackMesh> props{
            {Alpine::kGrateInstance, {}},
            {Alpine::kGateLeaves[0], {}},
            {Alpine::kGateLeaves[1], {}},
            {Alpine::kIntactGarageInstance, {}},
            {Alpine::kWreckGarageInstance, {}},
            {Alpine::kBombInstance, {}},
            {Alpine::kHillTokenInstance, {}},
            {Alpine::kBridgeInstance, {}},
            {Alpine::kRavineArmorInstance, {}},
            {Alpine::kChaletDoorInstance, {}},
            {Alpine::kChaletDoorExteriorInstance, {}},
            {Alpine::kChaletWindowInstances[0], {}},
            {Alpine::kChaletWindowInstances[1], {}},
            {Alpine::kChaletWindowInstances[2], {}},
        };
        for (const auto shutter : shutters) props.push_back({shutter, {}});
        const std::span<driving_app::DetachedTrackMesh> detached = alpine
            ? std::span<driving_app::DetachedTrackMesh>(props)
            : std::span<driving_app::DetachedTrackMesh>{};
        level = std::make_unique<driving_app::DrivingLevel>(ctx.gamedir, *desc, detached);
        mission = std::make_unique<driving_app::Mission>(*level, car_name, alpine,
            checkpoint.value_or(driving_app::DrivingCheckpoint::Garage), config.difficulty);
        gl::set_texture_filtering(config.use_texture_filtering());
        gl::set_texture_mod_dir(config.texture_mods ? std::filesystem::path(ctx.gamedir) / "texture-overrides" : std::filesystem::path());
        renderer = std::make_unique<driving_app::SceneRenderer>(level->shapes(), desc->track, ctx.gamedir);
        renderer->set_fog(level->fog_colour(), level->fog_start(), level->fog_end());
        renderer->set_ambient(level->ambient());
        if (mission->paris_intro()) paris_view = std::make_unique<ParisIntroView>(ctx, *level, *renderer);
        if (desc->viv == "MIS11" || desc->viv == "MIS13A" || mission->island_finale()) {
            try {
                load_driving_hud_atlases(*level, ctx.assets.sprites);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "%s HUD: %s\n", desc->viv.data(), e.what());
            }
        }
        if (config.use_enhanced_lighting() && level->water_lighting()) track_handle = renderer->upload(bake_sun_exposure());
        else track_handle = renderer->upload(level->track());
        if (config.use_enhanced_lighting()) {
            postfx = std::make_unique<PostFx>(window.msaa_samples());
            renderer->set_enhanced(true);
            if (desc->viv == "MIS13B" || desc->viv == "MIS13C") build_sea_plane();
        }
        for (const auto& prop : level->island_finale_meshes())
            island_finale_props.push_back(renderer->upload(prop.mesh));
        if (desc->viv == "MIS13A") {
            for (std::size_t i = 0; i < island_gates.size(); ++i)
                island_gates[i] = renderer->upload(level->island_gate(i));
            for (std::size_t i = 0; i < island_canyon_meshes.size(); ++i)
                island_canyon_meshes[i] = renderer->upload(level->island_canyon_mesh(i));
            for (std::size_t i = 0; i < island_sentinels.size(); ++i) {
                island_sleeves[i] = renderer->upload(level->island_sentinel(i));
                for (const auto& piece : level->render_extras().island_sentinels[i])
                    island_sentinels[i].push_back(renderer->upload(piece.mesh));
            }
            island_laser = renderer->upload(drive_marker(0.5f, 0xF85D2BFF));
        }
        if (desc->viv == "MIS11") {
            const auto& meshes = level->descent_grid_meshes();
            for (std::size_t i = 0; i < meshes.size(); ++i) descent_grid[i] = renderer->upload(meshes[i].mesh);
            for (std::size_t i = 0; i < descent_grid_inactive.size(); ++i)
                descent_grid_inactive[i] = renderer->upload(meshes[i * 2].inactive);
            const auto gates = level->descent_gate_meshes();
            for (std::size_t i = 0; i < gates.size(); ++i) descent_gate[i] = renderer->upload(gates[i].mesh);
            const auto wreck = level->descent_wreck_meshes();
            for (std::size_t i = 0; i < wreck.size(); ++i) descent_wreck[i] = renderer->upload(wreck[i].mesh);
            const auto charges = level->descent_charge_meshes();
            for (std::size_t i = 0; i < charges.size(); ++i) descent_charges[i] = renderer->upload(charges[i].mesh);
        }
        for (const auto& piece : level->render_extras().paris_crane_ramp)
            paris_crane_ramp.push_back(renderer->upload(piece.mesh));
        const driving_app::DriveSession& s = mission->session();
        renderer->upload_track_props(s.track_props());
        if (checkpoint) {
            const Vec3 pos = s.player_position();
            std::printf("%s checkpoint: %s at %.2f, %.2f, %.2f\n", level_name.c_str(), point->key.data(), pos[0], pos[1], pos[2]);
            std::fflush(stdout);
        }
        if (level->snow_track()) {
            renderer->set_key_light(level->key_light_direction(), level->key_light_colour());
            sky_handle = renderer->upload(level->render_extras().sky);
            snow_underlay = renderer->upload(driving_app::build_snow_underlay(s.collision(), level->track()));
        } else if (desc->viv == "MIS01" || desc->viv == "MIS13A" || mission->island_finale()) {
            renderer->set_key_light(level->key_light_direction(), level->key_light_colour());
            sky_handle = renderer->upload(level->render_extras().sky);
        } else if (const auto& water = level->water_lighting()) {
            renderer->set_key_light(level->key_light_direction(), level->key_light_colour());
            renderer->set_water_lighting(*water);
        }
        if (postfx) {
            // Every player vehicle gets what the island truck was given by hand: reflective paint on its
            // opaque panels and reflective glass, both fed by the environment cube map.
            driving_app::SceneMesh body = s.body_mesh();
            for (auto& batch : body.batches)
                if (batch.finish == driving_app::VehicleFinish::Matte)
                    batch.finish = batch.translucent ? driving_app::VehicleFinish::Glass : driving_app::VehicleFinish::Paint;
            driving_app::smooth_vehicle_normals(body);
            body_handle = renderer->upload(body, {&s.car_shapes()});
            vehicle_reflections = true;
            renderer->set_vehicle_sun(level->key_light_direction(), level->key_light_colour());
        } else {
            body_handle = renderer->upload(s.body_mesh(), {&s.car_shapes()});
        }
        if (s.has_island_launchers()) {
            renderer->set_vehicle_sun(level->key_light_direction(), level->key_light_colour());
            for (std::size_t i = 0; i < 2 * driving_app::DriveSession::kIslandLauncherParts; ++i)
                island_launcher_handles.push_back(renderer->upload(s.island_launcher_mesh(i), {&s.car_shapes()}));
        }
        for (std::size_t i = 0; i < s.sub_part_count(); ++i)
            sub_part_handles.push_back(renderer->upload(s.sub_part_mesh(i), {&s.car_shapes()}));
        if (mission->alpine() || desc->viv == "MIS4" || desc->viv == "MIS01") {
            health_hud = std::make_unique<Hud>(ctx.assets, ctx.hud_data);
            health_hud->disable_all();
            health_hud->enable(HudPane::Health, true);
            HudState initial;
            initial.crosshair_enabled = false;
            health_hud->update(initial);
        }
        if (const auto* opening = mission->alpine()) {
            snow_tracks = std::make_unique<driving_app::SnowTracks>(level->track(), opening->guards().size() + 1);
            snow_track_renderer = std::make_unique<driving_app::SnowTrackRenderer>();
            gunner_body_handle = renderer->upload(s.gunner_body_mesh(), {&s.car_shapes()});
            auto upload = [&](std::size_t instance) {
                return renderer->upload(std::ranges::find(props, instance, &driving_app::DetachedTrackMesh::instance)->mesh);
            };
            for (std::size_t i = 0; i < std::size(shutters); ++i)
                if (const auto slats = level->render_extras().shutters.find(shutters[i]);
                    slats != level->render_extras().shutters.end())
                    for (const auto& slat : slats->second) garage_doors[i].push_back(renderer->upload(slat.mesh));
            drain_grate = upload(Alpine::kGrateInstance);
            castle_gate[0] = upload(Alpine::kGateLeaves[0]);
            castle_gate[1] = upload(Alpine::kGateLeaves[1]);
            garage_intact = upload(Alpine::kIntactGarageInstance);
            garage_wreck = upload(Alpine::kWreckGarageInstance);
            for (const auto& fragment : level->render_extras().garage_debris)
                garage_fragments.push_back(renderer->upload(fragment.mesh));
            garage_bomb = upload(Alpine::kBombInstance);
            for (std::size_t i = 0; i < bomb_digits.size(); ++i)
                bomb_digits[i] = renderer->upload(level->render_extras().bomb_digits[i]);
            hill_token = upload(Alpine::kHillTokenInstance);
            bridge_intact = upload(Alpine::kBridgeInstance);
            ravine_armor = upload(Alpine::kRavineArmorInstance);
            chalet_door = upload(Alpine::kChaletDoorInstance);
            chalet_door_exterior = upload(Alpine::kChaletDoorExteriorInstance);
            for (std::size_t i = 0; i < chalet_windows.size(); ++i)
                chalet_windows[i] = upload(Alpine::kChaletWindowInstances[i]);
            for (std::size_t i = 0; i < chalet_rails.size(); ++i)
                for (const auto& piece : level->render_extras().chalet_rails[i])
                    chalet_rails[i].push_back(renderer->upload(piece.mesh));
            bridge_ends = renderer->upload(level->render_extras().bridge_ends);
            for (const auto& fragment : level->render_extras().bridge_debris)
                bridge_debris.push_back(renderer->upload(fragment.mesh));
            const auto helicopter_bytes = level->read_file("data\\car\\model\\openheli.crp");
            const CarpFile helicopter_carp(helicopter_bytes);
            const auto helicopter_parts = driving_app::build_vehicle_parts(helicopter_carp, helicopter_carp.load_elf(), true);
            helicopter_shapes = parse_ssh(level->read_file("data\\car\\model\\openheli.ssh"));
            constexpr int omit_rotors[] = {3, 4};
            constexpr int omit_hull[] = {0, 1, 2};
            helicopter_body = renderer->upload(
                driving_app::build_bound_vehicle_body(helicopter_carp, helicopter_parts, 11, omit_rotors), {&helicopter_shapes});
            helicopter_rotor = renderer->upload(
                driving_app::build_bound_vehicle_body(helicopter_carp, helicopter_parts, 3, omit_hull), {&helicopter_shapes});
            for (const auto& barrel : level->render_extras().barrels)
                barrel_handles.push_back(renderer->upload(barrel.mesh));
            gun_handle = renderer->upload(s.mounted_gun_mesh(), {&s.car_shapes()});
            gun_mount = renderer->upload(s.gun_mount_mesh(), {&s.car_shapes()});
            muzzle_flash = renderer->upload(drive_marker(1.0f, 0xFF50BFFF));
            if (const auto* snow_guard = ctx.mp_data.find_character(6)) {
                guard_bank = open_character_bank(ctx.files, "07000024.bin");
                if (const SkinDef* skin = guard_bank->skin(snow_guard->skin.skin_hash)) {
                    guard_renderer = std::make_unique<CharacterRenderer>(*guard_bank);
                    Vec3 lo{}, hi{};
                    guard_renderer->bounds(*skin, 0, lo, hi);
                    guard_foot_offset = std::max(0.0f, -lo[1]);
                    pursuit_rider = seated_rider(*guard_bank, *skin, false);
                    guard_anim_sets = read_anim_sets(ctx.action_elf);
                    const auto rifle = std::ranges::find(guard_anim_sets, "Rifle", &AnimSet::name);
                    for (std::size_t i = 0; i < opening->guards().size(); ++i) {
                        auto& character = guards.emplace_back(std::make_unique<CharacterInstance>(*guard_bank, *skin));
                        if (rifle != guard_anim_sets.end()) character->set_anim_set(&*rifle);
                    }
                }
            }
            try {
                BigArchive actors(std::filesystem::path(ctx.gamedir) / "DRIVING" / (std::string(desc->viv) + ".VIV"));
                const auto file = [&](const std::string& path) {
                    const BigEntry* entry = actors.find(path);
                    return entry ? actors.read(*entry) : std::vector<std::uint8_t>{};
                };
                const EaglModel model = EaglModel::load(file("data\\actors\\models\\h_snow1.dat"),
                                                        file("data\\actors\\models\\h_snow1.rel"));
                rider_skeleton = load_skeleton_for(actors, model, 2);
                rider_clips = EaglBank::load(file("data\\actors\\anims\\sm.dat"), file("data\\actors\\anims\\sm.rel"));
                crew_clips = EaglBank::load(file("data\\actors\\anims\\essm.dat"), file("data\\actors\\anims\\essm.rel"));
                const auto textures = load_actor_textures(actors, model, guess_actor("h_snow", actors));
                if (rider_skeleton && rider_skeleton->bones.size() <= driving_app::ActorRenderer::kMaxBones) {
                    actor_renderer = std::make_unique<driving_app::ActorRenderer>();
                    rider_actor = actor_renderer->upload(model, textures);
                }
                const auto bank = [&](const std::string& name) -> std::optional<EaglBank> {
                    const auto dat = file("data\\actors\\anims\\" + name + ".dat");
                    if (dat.empty()) return std::nullopt;
                    return EaglBank::load(dat, file("data\\actors\\anims\\" + name + ".rel"));
                };
                // The first level of detail of each character; the original's two coarser ones are not used.
                const auto kit = [&](const std::string& actor) {
                    const auto parsed = parse_actor_string(actor);
                    if (!parsed || !actor_renderer || actor_kits.contains(actor)) return;
                    const std::string base = "data\\actors\\models\\" + parsed->model + "1";
                    const EaglModel body = EaglModel::load(file(base + ".dat"), file(base + ".rel"));
                    auto skeleton = load_skeleton_for(actors, body, parsed->skeleton);
                    if (!skeleton || skeleton->bones.size() > driving_app::ActorRenderer::kMaxBones) return;
                    actor_kits[actor] = {actor_renderer->upload(body, load_actor_textures(actors, body, *parsed)),
                                         std::make_unique<EaglSkeleton>(std::move(*skeleton))};
                };
                try {
                    for (const auto& guest : kChaletGuestActors) kit(std::string(guest.actor));
                    guest_clips = bank("slp");
                } catch (const std::exception&) {
                    guest_clips.reset();
                }
                try {
                    for (const auto actor : kSoldierActors) kit(std::string(actor));
                    soldier_mg = bank("fsmg");
                    soldier_bazooka = bank("fsb");
                    soldier_deaths = bank("fs");
                    soldier_entries = bank("mefs");
                } catch (const std::exception&) {
                    soldier_mg.reset();
                }
            } catch (const std::exception&) {
                actor_renderer.reset();   // fall back to the borrowed on-foot figure
            }
            pursuit_shapes = parse_ssh(level->read_file("data\\car\\model\\small_snowmobile.ssh"));
            // The soldiers' weapons: small vehicle-style models, `ssmg` for the machine gun and `bazooka`
            // (its second part, the rocket, is not drawn).
            constexpr std::string_view weapons[] = {"ssmg", "bazooka"};
            for (std::size_t w = 0; w < 2; ++w) try {
                const std::string base = "data\\actors\\weapons\\" + std::string(weapons[w]);
                const auto bytes = level->read_file(base + ".crp");
                const CarpFile carp(bytes);
                const auto parts = driving_app::build_vehicle_parts(carp, carp.load_elf(), true);
                if (parts.empty()) continue;
                gun_shapes[w] = parse_ssh(level->read_file(base + ".ssh"));
                soldier_guns[w] = renderer->upload(parts.front().mesh, {&gun_shapes[w]});
                have_gun[w] = true;
            } catch (const std::exception&) {
            }
            pursuit_sled = renderer->upload(pursuit_sled_mesh(*level), {&pursuit_shapes});
            try {
                const auto small_bytes = level->read_file("data\\car\\model\\small_snowmobile.crp");
                rider_seat = seat_marker(*level, "small_snowmobile", "AIC_ESNOW_POS", vehicle_body_origin(CarpFile(small_bytes)));
                const auto bytes = level->read_file("data\\car\\model\\supersnow.crp");
                const CarpFile carp(bytes);
                const auto parts = driving_app::build_vehicle_parts(carp, carp.load_elf(), true);
                crew_sled_shapes = parse_ssh(level->read_file("data\\car\\model\\supersnow.ssh"));
                // Parts 0x0c and 0x0d are the gun on its post; everything else up to 0x11 is the sled.
                constexpr int gun_parts[] = {0x0c, 0x0d};
                std::vector<int> others;
                for (int id = 0; id <= 0x11; ++id)
                    if (std::ranges::find(gun_parts, id) == std::end(gun_parts)) others.push_back(id);
                crew_sled = renderer->upload(driving_app::build_bound_vehicle_body(carp, parts, 0x11, gun_parts), {&crew_sled_shapes});
                crew_sled_gun = renderer->upload(driving_app::build_bound_vehicle_body(carp, parts, 0x11, others), {&crew_sled_shapes});
                const Vec3 origin = vehicle_body_origin(carp);
                driver_seat = seat_marker(*level, "supersnow", "AIC_EVDRI_POS", origin);
                gunner_seat = seat_marker(*level, "supersnow", "AIC_EVGUN_POS", origin);
                // The gun swings about the gunner's own post, so he stays behind it at every angle. Which
                // axis the original turns it on was not read.
                turret_pivot = {gunner_seat[0], 0, gunner_seat[2]};
                have_crew_sled = true;
            } catch (const std::exception&) {
            }
            riders_bank = open_character_bank(ctx.files, "07000007.bin");
            riders_renderer = std::make_unique<CharacterRenderer>(*riders_bank);
            riders[0].skin = riders_bank->skin(0x0500003b);  // Zoe
            riders[0].seat = {0, 1.20f, 0.24f};
            riders[1].skin = riders_bank->skin(0x0500000d);  // Bond's tuxedo skin
            riders[1].seat = {0, 1.31f, -0.72f};
            for (std::size_t i = 0; i < riders.size(); ++i)
                if (riders[i].skin) riders[i].pose = seated_rider(*riders_bank, *riders[i].skin, i == 1);
        }
        for (int w = 0; w < 4; ++w) wheel_handles[w] = renderer->upload(s.wheel_meshes()[w], {&s.car_shapes()});
        for (const driving_app::AiCar& a : mission->ai()) {
            AiHandles h;
            if (a.model >= 0) {
                const driving_app::CarModel& m = mission->models()[std::size_t(a.model)];
                h.body = renderer->upload(m.body, {&m.shapes});
                for (int w = 0; w < 4; ++w) h.wheels[w] = renderer->upload(m.wheels[w], {&m.shapes});
            }
            ai_handles.push_back(h);
        }
        shot_handle = renderer->upload(drive_marker(0.5f, 0xFF33CCFF));
        if (desc->viv == "MIS4") {
            vanquish_missile_flame = renderer->upload(drive_marker(1.0f, 0xFF1988FF));
        }
        pickup_handle = renderer->upload(drive_marker(1.2f, 0xFF33FF66));
        renderer->upload_pickups(level->render_extras().pickup_meshes);
        if (const int mine = mission->descent_mine_model(); mine >= 0) {
            const auto& model = mission->models()[std::size_t(mine)];
            descent_mine = renderer->upload(model.body, {&model.shapes});
        }
        particles = std::make_unique<driving_app::ParticleSystem>(
            driving_app::ParticleSystem::Config::for_archive(desc->viv));
        particle_renderer = std::make_unique<driving_app::ParticleRenderer>(*level);
        std::printf("%.*s: mission ready (car %s)\n", int(desc->name.size()), desc->name.data(),
                    mission->session().car().c_str());
        return true;
    }

    float drive_audio_headroom() const {
        // The Paris carrier rotor, rifle and score play together in the tutorial.
        return desc->viv == "MIS01" ? 0.68f : 0.75f;
    }

    float start_car_audio(DrivingMission& data) {
        audio::VehicleConfig vehicle;
        float music_mix = 1.0f;
        for (const auto& p : data.mix_presets("data\\audio\\" + std::string(desc->track) + ".ini")) {
            if (p.name == "Player Car") vehicle.mix.player_car = p.volume;
            else if (p.name == "Asphalt") vehicle.mix.asphalt = p.volume;
            else if (p.name == "OffRoad") vehicle.mix.off_road = p.volume;
            else if (p.name == "Skids") vehicle.mix.skids = p.volume;
            else if (p.name == "Scrapes") vehicle.mix.scrapes = p.volume;
            else if (p.name == "Music") music_mix = p.volume;
        }
        const auto attrs = level->vehicle_attributes(mission->session().car());
        vehicle.sfx_volume = attrs.get_float("SFX_VOLUME", 1.0f);
        vehicle.skid_multiple = attrs.get_float("SFX_SKIDMULTIPLE", 1.0f);
        drive_audio->start_vehicle(vehicle);
        return music_mix * config.music_volume / 100.0f * drive_audio_headroom();
    }

    void load_driving_radio(BigArchive& speech, std::string_view name) {
        if (driving_radio.contains(name)) return;
        if (const auto* entry = speech.find(name))
            driving_radio.emplace(std::string(name),
                std::make_shared<const EaStream>(DrivingMission::read_stream(speech, *entry)));
    }

    void start_vanquish_audio(DrivingMission& data) {
        using Channel = audio::DrivingAudio::Channel;
        const float volume = start_car_audio(data);
        // The opening event (253) queues the intro once, then repeats the loop.
        // Start the queue at dispatch since the current mission spawns beyond that volume.
        if (auto* music = data.music(); music && config.music_volume > 0) {
            for (const auto name : {"alps_intro.asf", "alps_loop.asf"}) {
                if (const auto* entry = music->find(name))
                    drive_audio->queue_stream(Channel::Music,
                        std::make_shared<const EaStream>(DrivingMission::read_stream(*music, *entry)),
                        {.volume = volume, .loop = std::string_view(name) == "alps_loop.asf"});
            }
        }
        if (auto speech = data.open_speech("EN"); speech && config.sfx_volume > 0) {
            for (const auto& cue : driving_app::kVanquishRadioCues) load_driving_radio(*speech, cue.stream);
            constexpr std::string_view scripted_cues[] = {
                driving_app::kVanquishBondSting, driving_app::kVanquishBridgeMix, driving_app::kVanquishCargoMix,
                driving_app::kVanquishDispatchRadio, driving_app::kVanquishApproachRadio, driving_app::kVanquishHurryRadio,
                driving_app::kVanquishPursuerRadio, driving_app::kVanquishFailureRadio,
            };
            for (const auto name : scripted_cues) load_driving_radio(*speech, name);
        }
    }

    void set_paris_score(std::string_view cue) {
        using Channel = audio::DrivingAudio::Channel;
        using namespace driving_app;
        if (paris_score == cue) return;
        paris_score = cue;
        if (const auto track = paris_scores.find(cue); track != paris_scores.end())
            drive_audio->play_stream(Channel::Music, track->second,
                                     {.volume = paris_music_volume, .loop = cue != kParisSniperMusic});
    }

    void start_paris_audio(DrivingMission& data) {
        using namespace driving_app;
        paris_music_volume = start_car_audio(data);
        if (auto* music = data.music(); music && paris_music_volume > 0.0f) {
            for (auto name : {kParisSniperMusic, kParisSniperLoop, kParisChaseMusic}) {
                if (const auto* entry = music->find(name))
                    paris_scores.emplace(name, std::make_shared<const EaStream>(DrivingMission::read_stream(*music, *entry)));
            }
        }
        if (checkpoint && checkpoint != DrivingCheckpoint::ParisHelicopter)
            set_paris_score(kParisChaseMusic);
        if (auto speech = data.open_speech("EN"); speech && config.sfx_volume > 0) {
            for (const auto& entry : speech->entries())
                if (entry.path.starts_with("par_r_")) load_driving_radio(*speech, entry.path);
            for (const auto name : {kParisChainPassMix, kParisChainFailMix, kParisConstructionMix, kParisCornerMix,
                                    kParisNukeMix, kParisSplashMix, kParisBondMoveSting, kParisBondLogoSting})
                load_driving_radio(*speech, name);
        }
    }

    void start_descent_audio(DrivingMission& data) {
        using Channel = audio::DrivingAudio::Channel;
        if (auto* music = data.music(); music && config.music_volume > 0) {
            if (const auto* entry = music->find("iap_skulkall.asf"))
                drive_audio->play_stream(Channel::Music,
                    std::make_shared<const EaStream>(DrivingMission::read_stream(*music, *entry)),
                    {.volume = config.music_volume / 100.0f * drive_audio_headroom(), .loop = true});
            constexpr std::string_view chase[] = {"iap_chasestart.asf", "iap_chaseloop.asf"};
            for (std::size_t i = 0; i < std::size(chase); ++i)
                if (const auto* entry = music->find(chase[i]))
                    descent_chase_score[i] = std::make_shared<const EaStream>(DrivingMission::read_stream(*music, *entry));
        }
        if (auto speech = data.open_speech("EN"); speech && config.sfx_volume > 0) {
            for (const auto& entry : speech->entries())
                if (entry.path.starts_with("iap_r_")) load_driving_radio(*speech, entry.path);
            load_driving_radio(*speech, driving_app::kVanquishBondSting);
        }
    }

    void start_island_audio(DrivingMission& data) {
        using Channel = audio::DrivingAudio::Channel;
        // MIS13A's native mix has no Engine bank and sets Player Car to zero.
        // The same vehicle mixer still supplies road contact, skids and scrapes.
        island_music_volume = start_car_audio(data);
        island_audio_position = mission->session().player_position();
        if (auto* music = data.music(); music && island_music_volume > 0.0f) {
            constexpr std::string_view cues[] = {"suvintro.asf", "suvloop.asf", "suvend.asf"};
            for (std::size_t i = 0; i < std::size(cues); ++i)
                if (const auto* entry = music->find(cues[i]))
                    island_score[i] = std::make_shared<const EaStream>(DrivingMission::read_stream(*music, *entry));
        }
        const float gain = config.sfx_volume / 100.0f * drive_audio_headroom();
        if (gain <= 0.0f) return;
        if (auto speech = data.open_speech("EN")) {
            for (const auto& entry : speech->entries())
                if (entry.path.starts_with("jex1_r_")) load_driving_radio(*speech, entry.path);
            for (const auto* name : {"007logo.asf", "bondmove.asf", "waterfalljump.asf"})
                load_driving_radio(*speech, name);
            float ambience = 1.0f;
            for (const auto& mix : data.mix_presets("data\\audio\\junglea_mis13a.ini"))
                if (mix.name == "Ambience") ambience = mix.volume;
            if (const auto* entry = speech->find("junglbeach.asf"))
                drive_audio->play_stream(Channel::Music,
                    std::make_shared<const EaStream>(DrivingMission::read_stream(*speech, *entry)),
                    {.volume = gain * ambience, .loop = true});
        }
    }

    void tick_island_cues(std::span<const driving_app::SoundEvent> sounds) {
        using Channel = audio::DrivingAudio::Channel;
        const Vec3 player = mission->session().player_position();
        const Vec3 previous = std::exchange(island_audio_position, player);
        const auto& triggers = mission->data().triggers;
        const auto reached = [&](int element) {
            const auto trigger = std::ranges::find(triggers, element, &driving_app::Trigger::element);
            if (trigger == triggers.end()) return false;
            const Vec3 step = player - previous;
            const float step_length2 = dot(step, step);
            const float t = step_length2 > 0.0f && step_length2 < 100.0f
                ? std::clamp(dot(trigger->pos - previous, step) / step_length2, 0.0f, 1.0f) : 1.0f;
            return length(previous + step * t - trigger->pos) <= trigger->radius;
        };
        const auto requested = [&](std::string_view cue) {
            return std::ranges::find(sounds, cue, &driving_app::SoundEvent::name) != sounds.end();
        };
        if (!island_score_ended && (reached(115) || reached(117) || requested("suvend.asf"))) {
            island_score_ended = true;
            if (island_score[2])
                drive_audio->play_stream(Channel::Music, island_score[2], {.volume = island_music_volume});
        } else if (!island_score_started && !island_score_ended && (reached(114) || requested("suvintro.asf"))) {
            island_score_started = true;
            // EL114 starts suvintro, then queues the looping score.
            if (island_score[0])
                drive_audio->play_stream(Channel::Music, island_score[0], {.volume = island_music_volume});
            else if (island_score[1])
                drive_audio->stop_stream(Channel::Music);
            if (island_score[1])
                drive_audio->queue_stream(Channel::Music, island_score[1], {.volume = island_music_volume, .loop = true});
        }
        const float gain = config.sfx_volume / 100.0f * drive_audio_headroom();
        if (gain <= 0.0f) return;
        for (std::size_t i = 0; i < std::size(kIslandRouteRadio); ++i) {
            const auto [element, cue] = kIslandRouteRadio[i];
            if (island_radio_played[i] || (!requested(cue) && !reached(element))) continue;
            island_radio_played[i] = true;
            if (const auto clip = driving_radio.find(cue); clip != driving_radio.end())
                drive_audio->queue_stream(Channel::Speech, clip->second, {.volume = gain});
        }
    }

    void tick_descent_audio(std::span<const driving_app::SoundEvent> sounds) {
        using Channel = audio::DrivingAudio::Channel;
        if (descent_chase_score[0] && std::ranges::find(sounds, "iap_chasestart.asf",
                                                        &driving_app::SoundEvent::name) != sounds.end()) {
            const float volume = config.music_volume / 100.0f * drive_audio_headroom();
            drive_audio->play_stream(Channel::Music, descent_chase_score[0], {.volume = volume});
            if (descent_chase_score[1])
                drive_audio->queue_stream(Channel::Music, descent_chase_score[1], {.volume = volume, .loop = true});
        }
        const float gain = config.sfx_volume / 100.0f * drive_audio_headroom();
        if (gain <= 0) return;
        const auto torpedo = mission->descent_torpedo_camera();
        const auto& camera = torpedo ? *torpedo : mission->session().camera_pose();
        const Vec3 forward = camera.target - camera.eye;
        const Vec3 right = cross(camera.up, forward);
        for (std::size_t i = 0; i < descent_grid_hum.size(); ++i) {
            auto& voice = descent_grid_hum[i];
            const auto& mesh = level->descent_grid_meshes()[i * 2].mesh;
            const Vec3 offset = (mesh.min + mesh.max) * 0.5f - camera.eye;
            const float range = std::clamp((75.0f - length(offset)) / 65.0f, 0.0f, 1.0f);
            if (mission->descent_grid_online(i) && range > 0) {
                const float azimuth = std::atan2(dot(offset, right), dot(offset, forward)) / 6.2831853f;
                const float volume = gain * range * 0.75f;
                if (voice)
                    drive_audio->set_voice(voice, {.volume = volume, .azimuth = azimuth});
                else
                    voice = drive_audio->play_sample("Generic", "SFX_iap_stlasergrid",
                                                     {.volume = volume, .azimuth = azimuth});
            } else if (voice) {
                drive_audio->stop_voice(voice);
                voice = 0;
            }
        }
        for (const auto& sound : sounds) {
            if (sound.speech) {
                if (const auto clip = driving_radio.find(sound.name); clip != driving_radio.end())
                    drive_audio->queue_stream(audio::DrivingAudio::Channel::Speech, clip->second,
                                              {.volume = gain * sound.volume});
                continue;
            }
            const Vec3 offset = sound.pos - camera.eye;
            const audio::DrivingPlayParams params{
                .volume = gain * sound.volume / (1.0f + length(offset) * 0.045f),
                .azimuth = std::atan2(dot(offset, right), dot(offset, forward)) / 6.2831853f, .loop = false};
            std::string_view name = sound.name;
            if (name == "SFX_ExplosionTrans") name = "SFX_iap_MedExp";
            if (name == "SFX_alarm") name = "SFX_iap_alarm";
            for (const auto role : {"Weapons", "Generic", "Collisions", "Smackables", "Actors", "Common"})
                if (drive_audio->play_sample(role, name, params)) break;
        }
    }

    void start_audio() {
        const bool wheeled = (desc->viv == "MIS4" || desc->viv == "MIS01" || desc->viv == "MIS13A") &&
                             mission->session().kind() == driving_app::PlayerKind::Car;
        const bool descent = desc->viv == "MIS11";
        const bool finale = mission->island_finale();
        if ((!mission->alpine() && !wheeled && !descent && !finale) || mute ||
            (config.sfx_volume == 0 && (!(wheeled || descent || finale) || config.music_volume == 0))) return;
        try {
            if (const auto dir = find_driving_dir(ctx.gamedir)) {
                DrivingMission data(*dir, std::string(desc->viv));
                // Kept open so a stream a mission script names can be read when it is first asked for.
                alpine_streams = std::make_unique<DrivingMission>(*dir, std::string(desc->viv));
                alpine_speech_archive = alpine_streams->open_speech("EN");
                drive_audio = std::make_unique<audio::DrivingAudio>();
                drive_audio->load_level(data, desc->track);
                if (!drive_audio->open_device()) {
                    drive_audio.reset();
                    return;
                }
                if (wheeled) {
                    if (desc->viv == "MIS01") start_paris_audio(data);
                    else if (desc->viv == "MIS13A") start_island_audio(data);
                    else start_vanquish_audio(data);
                    return;
                }
                if (descent) {
                    start_descent_audio(data);
                    return;
                }
                if (finale) {
                    if (const auto speech = data.open_speech("EN"))
                        for (const auto& clip : speech->entries())
                            if (clip.path.starts_with("jex2_r_") || clip.path.starts_with("jex3_r_") ||
                                clip.path == "007logo.asf")
                                load_driving_radio(*speech, clip.path);
                    if (mission->island_flight())
                        drive_audio->play_sample("Generic", "SFX_jex2_BultraliteLdLW.ptc",
                            {.volume = config.sfx_volume / 100.0f * 0.30f, .loop = true});
                    if (auto* music = data.music()) {
                        const auto* entry = music->find(mission->island_flight() ? "jex2_battleall.asf" : "jex3_fodall.asf");
                        if (const auto* token = music->find("007logo.asf"))
                            load_driving_radio(*music, token->path);
                        if (entry)
                            drive_audio->play_stream(audio::DrivingAudio::Channel::Music,
                                std::make_shared<const EaStream>(DrivingMission::read_stream(*music, *entry)),
                                {.volume = config.music_volume / 100.0f * drive_audio_headroom(), .loop = true});
                    }
                    return;
                }
                const float volume = config.sfx_volume / 100.0f;
                sled_idle = drive_audio->play_sample("Engine", "SFX_Idle", {.volume = 0.53f * volume});
                sled_cruise = drive_audio->play_sample("Engine", "SFX_sno_cruz", {.volume = 0.005f});
                sled_snow = drive_audio->play_sample("Generic", "SFX_sno_snowRN", {.volume = 0.005f});
                if (auto archive = data.open_speech("EN")) {
                    for (std::size_t i = 0; i < alpine_speech.size(); ++i)
                        if (const auto* entry = archive->find(driving_app::AlpineEscape::kSpeech[i]))
                            alpine_speech[i] = std::make_shared<const EaStream>(DrivingMission::read_stream(*archive, *entry));
                }
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "nightfire: driving audio: %s\n", e.what());
        }
    }

    void tick_island_finale_audio(std::span<const driving_app::SoundEvent> sounds) {
        const float gain = config.sfx_volume / 100.0f * drive_audio_headroom();
        if (gain <= 0.0f) return;
        for (const auto& sound : sounds) {
            if (const auto clip = driving_radio.find(sound.name); clip != driving_radio.end()) {
                drive_audio->queue_stream(audio::DrivingAudio::Channel::Speech, clip->second, {.volume = gain});
                continue;
            }
            const float distance = mission->island_camera() ? length(sound.pos - mission->island_camera()->eye) : 0.0f;
            const audio::DrivingPlayParams params{.volume = gain * sound.volume / (1.0f + distance * 0.012f)};
            for (std::string_view bank : {"Weapons", "Generic", "Smackables", "Common", "Actors"})
                if (drive_audio->play_sample(bank, sound.name, params)) break;
        }
    }

    void tick_wheeled_audio(std::span<const driving_app::SoundEvent> sounds) {
        using namespace driving_app;
        using Channel = audio::DrivingAudio::Channel;
        const bool paris = desc->viv == "MIS01";
        const bool island = desc->viv == "MIS13A";
        if (island) tick_island_cues(sounds);
        if (paris) {
            for (const auto cue : {kParisSniperMusic, kParisSniperLoop, kParisChaseMusic})
                if (std::ranges::find(sounds, cue, &driving_app::SoundEvent::name) != sounds.end()) set_paris_score(cue);
        }
        const auto* intro = mission->paris_intro();
        const bool sniper_seat = intro && intro->active();
        const float gain = config.sfx_volume / 100.0f * drive_audio_headroom();
        const auto& session = mission->session();
        const auto& vehicle = session.vehicle();
        audio::VehicleState state;
        state.rpm = session.player_rpm();
        state.speed = std::abs(session.player_speed());
        state.gas = vehicle.throttle();
        for (int i = 0; i < 4; ++i) {
            const auto& wheel = vehicle.wheels()[i];
            using driving_app::Surface;
            int type = int(wheel.surface);
            if (wheel.surface == Surface::Wood) type = audio::surface::kWood;
            if (wheel.surface == Surface::Railroad) type = audio::surface::kRail;
            state.surface[i] = wheel.in_contact ? type : audio::surface::kNone;
            if (i < 2) state.front_slip = std::max(state.front_slip, wheel.slip);
            else state.back_slip = std::max(state.back_slip, wheel.slip);
        }
        drive_audio->update_vehicle(state, {.volume = sniper_seat ? 0.0f : gain});
        if (std::ranges::find(sounds, driving_app::kVanquishFadeMusic, &driving_app::SoundEvent::name) != sounds.end())
            drive_audio->stop_stream(Channel::Music, 0.3f);
        if (gain <= 0.0f) return;
        const auto& camera = sniper_seat ? intro->camera()
            : mission->paris_chase_camera() ? *mission->paris_chase_camera() : session.camera_pose();
        const Vec3 forward = camera.target - camera.eye;
        const Vec3 right = cross(camera.up, forward);
        auto bearing = [&](const Vec3& offset) {
            return std::atan2(dot(offset, right), dot(offset, forward)) / 6.2831853f;
        };
        auto chase_voice = [&](audio::DrivingAudio::VoiceId& voice, const driving_app::AiCar* source,
                               std::string_view sample, float volume, float falloff) {
            if (!source) {
                if (voice) drive_audio->stop_voice(std::exchange(voice, 0));
                return;
            }
            const Vec3 offset = source->driver->position() - camera.eye;
            const float level = gain * volume / (1.0f + length(offset) * falloff);
            if (!voice) voice = drive_audio->play_sample("Generic", sample, {.volume = level, .azimuth = bearing(offset)});
            else drive_audio->set_voice(voice, {.volume = level, .azimuth = bearing(offset)});
        };
        const driving_app::AiCar* police = nullptr;
        const driving_app::AiCar* heli = nullptr;
        float police_range = 130.0f, heli_range = 180.0f;
        for (const auto& car : mission->ai()) {
            if (!car.live()) continue;
            const float distance = length(car.driver->position() - camera.eye);
            if (car.car == "alpine_police" && !car.smoke_evaded && distance < police_range) {
                police = &car;
                police_range = distance;
            }
            if (car.driver->role() == driving_app::AiRole::Heli && distance < heli_range) {
                heli = &car;
                heli_range = distance;
            }
        }
        chase_voice(police_siren, police, "SFX_alp_copsiren", 0.7f, 0.035f);
        if (sniper_seat) {
            // Follow the carrier through the sniper lesson and its exterior camera cuts.
            const Mat4& rotor = intro->helicopter();
            const Vec3 offset = Vec3{rotor[12], rotor[13], rotor[14]} - camera.eye;
            const float distance = length(offset);
            const float volume = gain * 0.50f / (1.0f + std::max(0.0f, distance - 7.0f) * 0.035f);
            const float azimuth = distance > 7.0f ? bearing(offset) : 0.0f;
            if (!heli_voice)
                heli_voice = drive_audio->play_sample("Generic", "SFX_par_Heli", {.volume = volume, .azimuth = azimuth});
            else drive_audio->set_voice(heli_voice, {.volume = volume, .azimuth = azimuth});
        } else {
            chase_voice(heli_voice, heli, paris ? "SFX_par_Heli" : "SFX_sno_heli", 0.67f, 0.044f);
        }

        for (const auto& sound : sounds) {
            if (sound.name == kVanquishFadeMusic || sound.name == kParisSniperMusic ||
                sound.name == kParisSniperLoop || sound.name == kParisChaseMusic ||
                sound.name == kParisPursuerExplosion) continue;
            if (island && (sound.name == "suvintro.asf" || sound.name == "suvloop.asf" ||
                           sound.name == "suvend.asf")) continue;
            if (sound.speech) {
                if (island && std::ranges::find(kIslandRouteRadio, sound.name,
                        &std::pair<int, std::string_view>::second) != std::end(kIslandRouteRadio)) continue;
                // A line the mission's script names that was not loaded up front.
                if (!driving_radio.contains(sound.name) && alpine_speech_archive) load_driving_radio(*alpine_speech_archive, sound.name);
                if (const auto clip = driving_radio.find(sound.name); clip != driving_radio.end()) {
                    const audio::DrivingStreamParams params{.volume = gain * sound.volume};
                    const std::string_view cue = sound.name;
                    if (cue == kVanquishBridgeMix || cue == kVanquishCargoMix || cue == kParisChainPassMix ||
                        cue == kParisChainFailMix || cue == kParisConstructionMix || cue == kParisCornerMix ||
                        cue == kParisNukeMix || (island && cue == "waterfalljump.asf"))
                        // NIS mixes are timed against the scene, so start at its first frame.
                        drive_audio->play_stream(Channel::Speech, clip->second, params);
                    else
                        drive_audio->queue_stream(Channel::Speech, clip->second, params);
                }
                continue;
            }
            std::string_view name = sound.name;
            // The simulation emits shared effect names. The local banks use the original aliases.
            if (name == "SFX_HMachGun1" && !island) name = "SFX_par_hmachgun1";
            else if (name == "SFX_HMachGun2" && !island) name = "SFX_par_hmachgun2";
            else if (island && name == "SFX_HMachGun1" && length(sound.pos - session.player_position()) < 7.0f)
                name = "SFX_jex1_mntmachFire";
            else if (name == "SFX_UMissileTrans") name = "SFX_MissileFire";
            else if (name == "SFX_RocketTrans") name = "SFX_RocketFire";
            else if (name == "SFX_SmokeTrans") name = "SFX_par_smkscrnFire";
            else if (name == "SFX_ExplosionTrans") name = paris ? "SFX_LrgExp" : "SFX_jex2_LrgExp";
            else if (name == "SFX_PowerUpTrans") name = "SFX_PowerupWeap";
            const bool rifle = name.starts_with("SFX_par_Sniper") || name.starts_with("SFX_par_sniper");
            const Vec3 offset = sniper_seat && rifle ? Vec3{} : sound.pos - camera.eye;
            const audio::DrivingPlayParams params{
                .volume = gain * sound.volume / (1.0f + length(offset) * 0.055f),
                .azimuth = bearing(offset), .loop = false};
            if (name == "SFX_jex1_mntmachFire") {
                // The bank sample is a full burst, longer than the simulation's MG cadence.
                if (!drive_audio->voice_playing(island_player_gun))
                    island_player_gun = drive_audio->play_sample("Weapons", name, params);
                continue;
            }
            for (const auto role : {"Weapons", "Generic", "Collisions", "Smackables", "Actors", "Common", "Ambience"})
                if (drive_audio->play_sample(role, name, params)) break;
        }
    }

    void tick(const PadState& pad) {
        const auto* alpine = mission->alpine();
        const bool running = mission->state() == driving_app::MissionState::Running;
        const bool door_broken = alpine && alpine->chalet_door_broken();
        const bool window_broken = alpine && alpine->chalet_window_broken();
        mission->tick(pad);
        if (particles) particles->tick(mission->session(), *mission);
        const auto sounds = mission->drain_sfx();
        if (!alpine) {
            if (particles)
                for (const auto& sound : sounds) {
                    if (sound.name == "SFX_jex3_NukeSubExplo.ptc")
                        particles->burst_explosion(sound.pos + Vec3{0, 4.0f, 0}, 7.0f);
                    if (sound.name == driving_app::kParisPursuerExplosion)
                        particles->burst_explosion(sound.pos, 2.1f);
                    if ((desc->viv == "MIS4" || desc->viv == "MIS01" || desc->viv == "MIS11" || mission->island_finale()) &&
                        sound.name == "SFX_ExplosionTrans") {
                        const auto* intro = mission->paris_intro();
                        particles->burst_explosion(sound.pos, mission->island_finale() ? 3.8f : intro && intro->active() ? 2.1f : 0.8f);
                    }
                }
            if (health_hud) {
                HudState state;
                const auto& hud = mission->hud();
                state.health = 100.0f * (1.0f - hud.damage01);
                state.crosshair_enabled = false;
                state.bond_moment = hud.bond_tokens > shown_bond_tokens;
                shown_bond_tokens = hud.bond_tokens;
                health_hud->update(state);
            }
            if (drive_audio && running) {
                if (desc->viv == "MIS11") tick_descent_audio(sounds);
                else if (mission->island_finale()) tick_island_finale_audio(sounds);
                else tick_wheeled_audio(sounds);
            }
            return;
        }
        if (running) {
            const auto& session = mission->session();
            snow_tracks->tick(driving_app::kTickDt);
            snow_tracks->sample(0, session.player_position(), session.collision());
            for (std::size_t i = 0; i < alpine->guards().size(); ++i) {
                const auto& guard = alpine->guards()[i];
                if (!guard.sled) continue;
                const auto position = guard.active && guard.health > 0 ? std::optional{guard.position} : std::nullopt;
                snow_tracks->sample(i + 1, position, session.collision());
            }
        }
        if (particles && running) {
            for (const auto& blast : alpine->blasts()) {
                // The game's own explosion effects where the level carries their atlas; the bridge-sized
                // one for the garage and the bridge, the small snow one for barrels and grenades.
                const std::string_view effect = !blast.effect.empty() ? blast.effect
                    : blast.scale > 2.0f ? "snowbridgeexplosion" : blast.scale >= 0.5f ? "snowspecificexplosion" : "";
                if (!(particle_renderer && particle_renderer->has_effects() && !effect.empty() &&
                      particles->spawn_effect(effect, blast.center)))
                    particles->burst_explosion(blast.center, blast.scale);
            }
            // One shot in three draws a bullet streak (BulletStreakCount 3).
            if (alpine->shots_fired() != alpine_shots_seen) {
                alpine_shots_seen = alpine->shots_fired();
                if (alpine_shots_seen % 3 == 0 && !alpine->exterior())
                    particles->add_tracer(alpine->camera().eye + Vec3{0, -0.33f, 0}, alpine->shot_end());
            }
            const auto direction = mission->session().player_forward();
            if (!door_broken && alpine->chalet_door_broken())
                particles->burst_prop_debris(driving_app::AlpineEscape::kChaletDoor, direction, false);
            if (!window_broken && alpine->chalet_window_broken())
                particles->burst_prop_debris(driving_app::AlpineEscape::kChaletWindow, direction, true);
        }
        HudState state;
        state.health = 100.0f * (1.0f - mission->hud().damage01);
        state.armor = alpine->armor_points();
        state.crosshair_enabled = false;
        if (alpine->took_damage() && mission->state() == driving_app::MissionState::Running)
            // The shared HUD fades one alpha step per tick. Clear each hit
            // before a guard's next burst so it does not tint the whole chase.
            state.damage = HudDamage{0xF, 48};
        health_hud->update(state);
        for (std::size_t i = 0; i < guards.size(); ++i) {
            const auto& g = alpine->guards()[i];
            if (!g.active || g.health <= 0 || g.sled) continue;
            guards[i]->update_locomotion(g.step_distance, 0.10f);
            guards[i]->advance(driving_app::kTickDt);
            guards[i]->take_events();
        }
        if (auto* live = mission->alpine(); live && actor_renderer && rider_clips && crew_clips) {
            // Riders play the game's own clips: an idle loop, a random injury clip restarted on every hit,
            // and on death the thrown-clear clip (shot) or the blown-off one (sled destroyed). The
            // two-seater's crew stay aboard: the gunner slumps, the driver holds a long injury.
            rider_anims.resize(live->guards().size() * 2);
            ++rider_ticks;
            const Vec3 bond = mission->session().player_position();
            for (std::size_t i = 0; i < live->guards().size(); ++i) {
                const auto& g = live->guards()[i];
                if (!g.sled || g.element < 0 || !g.active) continue;
                for (int r = 0; r < g.rider_count; ++r) {
                    const auto& crew = g.riders[std::size_t(r)];
                    RiderAnim& anim = rider_anims[i * 2 + std::size_t(r)];
                    const bool single = crew.type == 14, gunner = crew.type == 15;
                    const EaglBank& bank = single ? *rider_clips : *crew_clips;
                    const auto clip = [&](std::string_view name) { return bank.find(name); };
                    const EaglClip* idle = clip(single ? "S_SM_D_Idle_Loop" : gunner ? "S_ESSM_G_Idle0" : "S_ESSM_D_Idle0");
                    if (!idle) continue;
                    if (!anim.player) {
                        anim.player = std::make_unique<EaglPlayer>(*rider_skeleton);
                        anim.player->play(*idle, true);
                    }
                    // The armed rider of a single-seat sled shoots for himself (AICharacterEnemySnow): the
                    // clips set his pace and their Fire events are his shots.
                    const bool shooter = single && crew.armed && rider_clips->find("S_SM_D_Relax2RTF") &&
                                         rider_clips->find("S_SM_D_RTF2Relax") && rider_clips->find("S_SM_D_Fire0");
                    if (shooter) live->rider_puppet(i);
                    using State = RiderAnim::State;
                    const bool dead = single ? g.health <= 0 : crew.health <= 0 || g.health <= 0;
                    const unsigned pick = rider_pick++;
                    // TargetIsInRange 0x11f528: inside his range and within a third of a turn of where he
                    // faces. The bearing is positive towards the side yaw grows to.
                    const Vec3 to = bond - g.position;
                    const float bearing = std::remainder(std::atan2(to[0], to[2]) - g.yaw, 6.2831853f);
                    const bool in_range = dot(to, to) <= crew.range * crew.range && std::abs(bearing) < 2.0943951f;
                    if (dead && !anim.dead) {
                        anim.dead = true;
                        constexpr std::string_view shot[] = {"S_SM_D_Sniped0", "S_SM_D_Sniped1"};
                        constexpr std::string_view blown[] = {"S_SM_D_Explosion0", "S_SM_D_Explosion1"};
                        const EaglClip* end = single ? clip((g.blown_off ? blown : shot)[pick % 2])
                                            : clip(gunner ? "S_ESSM_G_Death0" : "S_ESSM_D_InjLong");
                        if (end && single) anim.player->play(*end);
                        else if (end) anim.player->cross_fade(*end);
                    } else if (!dead && crew.hurt_at > anim.hurt_seen) {
                        anim.hurt_seen = crew.hurt_at;
                        constexpr std::string_view rider[] = {"S_SM_D_InjQuick0", "S_SM_D_InjLong0", "S_SM_D_Injury0",
                                                              "S_SM_D_Injury1", "S_SM_D_Injury2"};
                        const EaglClip* hurt = single ? clip(rider[pick % 5])
                            : clip(gunner ? (pick % 2 ? "S_ESSM_G_InjQuick" : "S_ESSM_G_InjLong")
                                          : (pick % 2 ? "S_ESSM_D_InjQuick" : "S_ESSM_D_InjLong"));
                        if (hurt) anim.player->cross_fade(*hurt);
                        anim.state = State::Hurting;
                    } else if (!dead && !shooter && anim.player->finished() && anim.player->clip() != idle) {
                        anim.player->cross_fade(*idle, true);
                    } else if (!dead && shooter) {
                        // DoNeutral 0x11e770, DoArmed 0x11e9a0, DoFiring 0x11ef30: raise the gun when the
                        // target comes into range, start one fire clip every 60 ticks while the script lets
                        // him fire, lower it when the target leaves. A hit drops back to neutral.
                        const float aim_error = std::abs(std::remainder(bearing - anim.arm, 6.2831853f));
                        switch (anim.state) {
                        case State::Hurting:
                            if (!anim.player->finished()) break;
                            anim.state = State::Neutral;
                            anim.player->play(*idle, true);
                            break;
                        case State::Neutral:
                            if (!in_range) break;
                            anim.state = State::Arming;
                            anim.player->play(*clip("S_SM_D_Relax2RTF"));
                            break;
                        case State::Arming:
                        case State::Firing:
                            if (anim.player->finished()) anim.state = State::Armed;
                            break;
                        case State::Armed:
                            if (!in_range) {
                                anim.state = State::Unarming;
                                anim.player->play(*clip("S_SM_D_RTF2Relax"));
                            } else if (!g.hold_fire && rider_ticks >= anim.next_fire) {
                                // One of Fire0, Fire1, Fire2, Fire3, Fire0; always Fire0, which has no
                                // shots, while the gun is more than 2 degrees off the target.
                                constexpr std::string_view fire[] = {"S_SM_D_Fire0", "S_SM_D_Fire1", "S_SM_D_Fire2",
                                                                     "S_SM_D_Fire3", "S_SM_D_Fire0"};
                                const EaglClip* burst = clip(aim_error < 0.0349f ? fire[pick % 5] : fire[0]);
                                anim.next_fire = rider_ticks + 60;
                                if (burst) {
                                    anim.state = State::Firing;
                                    anim.player->play(*burst);
                                }
                            }
                            break;
                        case State::Unarming:
                            if (!anim.player->finished()) break;
                            anim.state = State::Neutral;
                            anim.player->play(*idle, true);
                            break;
                        }
                        // DoAiming 0x11ead0 turns his head towards the target 3 degrees a tick, within 90
                        // either side, and his gun arm 2 degrees a tick until the weapon points at it. The
                        // original does both by overriding the Neck and RShoulder bones' orientation; how
                        // those overrides compose was not settled, so here the head and the arm are turned
                        // about the vertical instead. The head looks and looks away for random spells of up
                        // to 3 seconds, blending over 20 ticks, as read; the arm's blend rate is the port's.
                        const bool up = anim.state == State::Arming || anim.state == State::Armed || anim.state == State::Firing;
                        anim.arm_weight = std::clamp(anim.arm_weight + (up ? 0.05f : -0.05f), 0.0f, 1.0f);
                        const float arm_goal = up ? std::clamp(bearing, -2.0943951f, 2.0943951f) : 0.0f;
                        anim.arm += std::clamp(arm_goal - anim.arm, -0.0349f, 0.0349f);
                        if (in_range) {
                            const float head_goal = std::clamp(bearing, -1.5707963f, 1.5707963f);
                            if (std::abs(head_goal - anim.head) > 0.0262f) anim.head += head_goal > anim.head ? 0.0524f : -0.0524f;
                            if ((anim.head_weight <= 0 || anim.head_weight >= 1) && ++anim.look_ticks > anim.look_hold) {
                                anim.look_ticks = 0;
                                anim.look_hold = int((pick * 2654435761u) >> 16) % 180;
                                anim.head_rate = anim.head_weight <= 0 ? 0.05f : -0.05f;
                            }
                        }
                        anim.head_weight += anim.head_rate;
                        if (anim.head_weight <= 0 || anim.head_weight >= 1) {
                            anim.head_weight = std::clamp(anim.head_weight, 0.0f, 1.0f);
                            anim.head_rate = 0;
                        }
                    }
                    if (dead) anim.arm_weight = anim.head_weight = 0;
                    anim.player->advance(driving_app::kTickDt, [&](const EaglEvent& event) {
                        if (shooter && !dead && event.name.find("WeaponEvents_Fire") != std::string::npos)
                            live->guard_shot(i, mission->session());
                    });
                }
            }
        }
        if (auto* live = mission->alpine(); live && actor_renderer && guest_clips) {
            // The seated guests: the sitting clip restarted whenever it ends, then the one reaction clip, cut
            // to without a blend (the two share their first pose). The reaction's last frame is held; what
            // five of the six go on to do afterwards in the original is not known.
            const auto& seated = live->chalet_guests();
            if (guest_anims.size() != seated.size()) {
                guest_anims.clear();
                guest_anims.resize(seated.size());
                for (std::size_t i = 0; i < seated.size(); ++i) {
                    const auto actor = std::ranges::find(kChaletGuestActors, seated[i].id, &ChaletGuestActor::id);
                    if (actor == std::end(kChaletGuestActors)) continue;
                    const auto kit = actor_kits.find(actor->actor);
                    GuestAnim& anim = guest_anims[i];
                    anim.idle = guest_clips->find(actor->idle);
                    anim.react = guest_clips->find(actor->react);
                    if (kit == actor_kits.end() || !anim.idle) continue;
                    anim.kit = &kit->second;
                    anim.player = std::make_unique<EaglPlayer>(*anim.kit->skeleton);
                    anim.player->play(*anim.idle, true);
                }
            }
            for (std::size_t i = 0; i < seated.size(); ++i) {
                GuestAnim& anim = guest_anims[i];
                if (!anim.player) continue;
                if (seated[i].reacted_at >= 0 && !anim.reacted) {
                    anim.reacted = true;
                    if (anim.react) anim.player->play(*anim.react);
                }
                anim.player->advance(driving_app::kTickDt);
            }
        }
        if (auto* live = mission->alpine(); live && actor_renderer && soldier_mg && soldier_deaths) {
            // Soldiers on foot (AICharacterEnemyGround), on the game's own clips. A script soldier's whole
            // state machine runs here, because the clips decide when each state ends and where he stands.
            soldier_anims.resize(live->guards().size());
            const Vec3 bond = mission->session().player_position();
            for (std::size_t i = 0; i < live->guards().size(); ++i) {
                const auto& g = live->guards()[i];
                SoldierAnim& anim = soldier_anims[i];
                if (g.sled) continue;
                const bool bazooka = g.weapon == 2 && soldier_bazooka;
                const EaglBank& bank = bazooka ? *soldier_bazooka : *soldier_mg;
                const auto clip = [&](std::string_view name) {
                    return bank.find(std::string(bazooka ? "S_FSB_" : "S_FSMG_").append(name));
                };
                // PlayZoneInjuryAnim 0x11d9f0: a blast takes one of seven explosion deaths; a soldier who must
                // die in place one of four; otherwise the table by zone, where the upper-body zones are
                // rolled again and a head hit takes a body death three times in four.
                const auto death_clip = [&](unsigned pick) {
                    constexpr std::string_view by_zone[8][3] = {
                        {"DeathAbdo2"}, {"DeathHead0", "DeathHead1"}, {"DeathUpBodyR0", "DeathAbdo4"},
                        {"DeathUpBodyL0", "DeathUpBodyL2"}, {"DeathAbdo0"}, {"DeathAbdo1", "DeathAbdo2", "DeathAbdo3"},
                        {"DeathLegR0"}, {"DeathLegL0"}};
                    constexpr std::string_view in_place[] = {"DeathLegL0", "DeathUpBodyL0", "DeathUpBodyL2", "DeathUpBodyR0"};
                    std::string name = "S_FS_";
                    if (g.blown_off) {
                        name += "DeathExplosion" + std::to_string(pick % (g.claustrophobic ? 6u : 7u));
                    } else if (g.claustrophobic) {
                        name += in_place[pick % 4];
                    } else {
                        unsigned zone = unsigned(std::clamp(g.hit_zone, 0, 7));
                        if (zone == 1 && (pick >> 3) % 4 != 0) zone = 2 + (pick >> 5) % 4;
                        else if (zone >= 2 && zone <= 4) zone = 2 + (pick >> 5) % 4;
                        const auto& row = by_zone[zone];
                        name += row[pick % (row[2].empty() ? row[1].empty() ? 1u : 2u : 3u)];
                    }
                    return soldier_deaths->find(name);
                };
                const auto hurt_clip = [&](unsigned pick) {
                    constexpr std::string_view mg[8][3] = {
                        {"InjAbdo0"}, {"InjHead0"}, {"InjUpBodyR0"}, {"InjUpBodyL0", "InjUpBodyL1", "InjUpBodyL2"},
                        {"InjHead0"}, {"InjAbdo0"}, {"InjLegR0"}, {"InjLegL0"}};
                    constexpr std::string_view rocket[8][3] = {
                        {"InjAbdo0"}, {"InjHead0", "InjHead1"}, {"InjUpBodyR0"}, {"InjUpBodyL0", "InjUpBodyL1", "InjUpBodyL2"},
                        {"InjHead0"}, {"InjAbdo0"}, {"InjLegR0"}, {"InjLegL0", "InjLegL1"}};
                    const auto& row = (bazooka ? rocket : mg)[g.claustrophobic ? 3 : std::clamp(g.hit_zone, 0, 7)];
                    return clip(row[pick % (row[2].empty() ? row[1].empty() ? 1u : 2u : 3u)]);
                };
                if (g.element >= 0) {
                    // A script soldier. Every clip plays in a frame (`base`, `base_yaw`); when a clip is
                    // replaced the frame is moved so the new clip's first root pose lands on the old clip's
                    // current one, which is how an entrance, a turn, a side-step or a run carries him.
                    using State = SoldierAnim::State;
                    const auto random = [&] {
                        soldier_seed = soldier_seed * 1664525u + 1013904223u;
                        return soldier_seed >> 8;
                    };
                    const auto chance = [&] { return float(random() & 0xffff) / 65536.0f; };
                    const auto turn_of = [](const EaglPose& pose) { return 2.0f * std::atan2(pose.rotation[0].y, pose.rotation[0].w); };
                    const auto wrap = [](float a) { return std::remainder(a, 6.2831853f); };
                    const auto frame = [&] { return driving_app::actor_world_matrix(anim.base, anim.base_yaw); };
                    const auto hold_root = [&](const Vec3& held, const Vec3& root) {
                        const Vec3 at = actor_floor_point(driving_app::actor_world_matrix({0, 0, 0}, anim.base_yaw), root);
                        anim.base = {held[0] - at[0], anim.base[1], held[2] - at[2]};
                    };
                    const auto start = [&](const EaglClip* next, bool fade) {
                        if (!next) return;
                        if (anim.player->clip()) {
                            const EaglPose& now = anim.player->pose();
                            sample(*next, 0, anim.probe);
                            const Vec3 from = now.translation[0], to = anim.probe.translation[0];
                            const float turn = wrap(turn_of(now) - turn_of(anim.probe));
                            if (std::abs(turn) > 0.05f || std::hypot(from[0] - to[0], from[2] - to[2]) > 0.05f) {
                                const Vec3 held = actor_floor_point(frame(), from);
                                anim.base_yaw += turn;
                                hold_root(held, to);
                                fade = false;
                            }
                        }
                        if (fade) anim.player->cross_fade(*next);
                        else anim.player->play(*next);
                    };
                    // CurrentPositionRotateY: turn the frame about where he stands.
                    const auto rotate = [&](float delta) {
                        const Vec3 root = anim.player->pose().translation[0];
                        const Vec3 held = actor_floor_point(frame(), root);
                        anim.base_yaw += delta;
                        hold_root(held, root);
                    };
                    if (!anim.player) {
                        if (!g.active || g.health <= 0) continue;
                        const auto kit = actor_kits.find(kSoldierActors[std::size_t(std::clamp(g.look, 21, 23) - 21)]);
                        const EaglClip* stand = clip("DefaultPose");
                        if (kit == actor_kits.end() || !stand) continue;
                        anim.kit = &kit->second;
                        anim.player = std::make_unique<EaglPlayer>(*anim.kit->skeleton);
                        anim.probe.bind(*anim.kit->skeleton);
                        anim.puppet = anim.fixed = true;
                        anim.base = g.position;
                        anim.base_yaw = g.facing;
                        anim.rounds = bazooka ? 0 : 25;
                        const auto entry = std::ranges::find(kSoldierEntries, g.entry, &std::pair<int, std::string_view>::first);
                        const EaglClip* entrance = entry != std::end(kSoldierEntries) && soldier_entries
                            ? soldier_entries->find(entry->second) : nullptr;
                        anim.state = entrance ? State::Initial : State::Neutral;
                        anim.player->play(entrance ? *entrance : *stand);
                    }
                    if (anim.state == State::Dying) {
                        anim.player->advance(driving_app::kTickDt);
                        continue;
                    }
                    if (g.health <= 0) {
                        anim.dead = true;
                        anim.in_place = g.claustrophobic;
                        anim.state = State::Dying;
                        start(death_clip(random()), true);
                        continue;
                    }
                    if (!g.active) continue;
                    anim.base[1] = g.position[1];
                    const Vec3 stands = actor_floor_point(frame(), anim.player->pose().translation[0]);
                    // Bearing error of the weapon (or of the body) to a point, in radians.
                    const auto angle_to = [&](const Vec3& target, bool weapon) {
                        float heading = anim.base_yaw + turn_of(anim.player->pose());
                        if (const int hand = anim.kit->skeleton->find_bone("RWeapon"); weapon && hand >= 0) {
                            std::array<Mat4, driving_app::ActorRenderer::kMaxBones> bones{};
                            const std::size_t count = anim.kit->skeleton->bones.size();
                            eagl_model_matrices(*anim.kit->skeleton, anim.player->pose(), std::span(bones).first(count));
                            heading = anim.base_yaw + std::atan2(bones[std::size_t(hand)][8], bones[std::size_t(hand)][10]);
                        }
                        return wrap(std::atan2(target[0] - stands[0], target[2] - stands[2]) - heading);
                    };
                    // ThreatenedByVehicle 0x11cf80: any vehicle whose corridor (half width + 6 to each side,
                    // four lengths ahead and behind) he stands in, moving or not. The sled's half width and
                    // length are the port's.
                    Vec3 car_forward{};
                    bool car_left = false;
                    const auto threatened = [&] {
                        if (g.kind == 10) return false;
                        const auto inside = [&](const Vec3& at, const Vec3& forward) {
                            const Vec3 offset = stands - at;
                            const float lateral = dot(unit(cross(Vec3{0, 1, 0}, forward)), offset);
                            if (std::abs(lateral) > 0.6f + 6.0f || std::abs(dot(forward, offset)) >= 4.0f * 3.0f) return false;
                            car_forward = forward;
                            car_left = lateral < 0;
                            return true;
                        };
                        if (inside(bond, mission->session().player_forward())) return true;
                        for (const auto& other : live->guards())
                            if (other.sled && other.active && other.health > 0 &&
                                inside(other.position, {std::sin(other.yaw), 0, std::cos(other.yaw)})) return true;
                        return false;
                    };
                    const EaglClip* run = clip("Run0");
                    const EaglClip* stance = clip(bazooka ? "DefaultPose" : "Fire0");
                    if (g.hurt_at > anim.hurt_seen) {
                        anim.hurt_seen = g.hurt_at;
                        anim.state = State::Hurting;
                        start(hurt_clip(random()), true);
                    } else if (anim.state != State::Dodging && anim.state != State::Hurting && run && threatened()) {
                        // HandleInterrupts 0x11c640: out of any other state he runs.
                        anim.state = State::Dodging;
                        start(run, true);
                    }
                    const bool done = anim.player->finished();
                    const bool in_range = length(bond - stands) < g.range;
                    switch (anim.state) {
                    case State::Initial:
                    case State::Arming:
                    case State::Hurting:
                    case State::Reloading:
                        if (done) anim.state = State::Armed;
                        break;
                    case State::Neutral:
                        if (in_range) {
                            anim.state = State::Arming;
                            start(clip(bazooka ? "Relax2SRTF" : "Relax2RTF"), true);
                        }
                        break;
                    case State::Unarming:
                        if (done) anim.state = State::Neutral;
                        break;
                    case State::Aiming:
                        // DoAiming 0x11bf80: each tick the frame turns by the weapon's error x dt x 10 while
                        // the 45-degree turn clip plays; DoFiring does the same at x 0.5.
                        rotate(angle_to(bond, true) * driving_app::kTickDt * 10.0f);
                        if (done) anim.state = State::Armed;
                        break;
                    case State::Firing:
                        rotate(angle_to(bond, true) * driving_app::kTickDt * 0.5f);
                        if (done) anim.state = State::Armed;
                        break;
                    case State::Avoiding:
                        if (done) {
                            // The original steps back when he has left his avoid zone; the zone is not
                            // kept here, so every side-step out is answered by one back.
                            if (anim.stepped) anim.stepped_out = !anim.stepped_out;
                            anim.must_step = anim.stepped_out;
                            anim.state = State::Armed;
                        }
                        break;
                    case State::Dodging:
                        // DoRunning 0x11c2c0: he turns to a point 3 units out of the vehicle's corridor on
                        // his side of it and runs on the clip's own travel until the corridor is clear.
                        if (!anim.player->fading() && threatened()) {
                            Vec3 side{car_forward[2], 0, -car_forward[0]};
                            if (car_left) side = side * -1.0f;
                            rotate(angle_to(stands + side * 3.0f, false) * driving_app::kTickDt * 10.0f);
                        }
                        if (done) {
                            if (threatened()) start(run, false);
                            else anim.state = State::Armed, start(stance, false);
                        }
                        break;
                    case State::Dying:
                        break;
                    case State::Armed: {
                        // DoArmed 0x11bbf0, in its order: out of range, reload, turn, avoid, fire.
                        const float off = angle_to(bond, true);
                        if (!in_range) {
                            anim.state = State::Unarming;
                            start(clip("RTF2Relax"), false);
                        } else if (!bazooka && anim.rounds < 1) {
                            anim.rounds = 25;
                            anim.state = State::Reloading;
                            start(clip("Reload0"), false);
                        } else if (std::abs(off) > 0.218166f) {
                            // TargetIsAcquired 0x11cd68: within 12.5 degrees. One 45-degree clip a side,
                            // whatever the angle; the clip that turns him the right way is found by its
                            // own root rotation.
                            const EaglClip* left = clip("StandTurnL45");
                            const EaglClip* right = clip("StandTurnR45");
                            const auto turns = [&](const EaglClip* turn) {
                                if (!turn) return 0.0f;
                                sample(*turn, 0, anim.probe);
                                const float first = turn_of(anim.probe);
                                sample(*turn, float(turn->frames - 1), anim.probe);
                                return wrap(turn_of(anim.probe) - first);
                            };
                            anim.state = State::Aiming;
                            start(turns(left) * off > 0 ? left : right, false);
                        } else {
                            // AvoidThreat 0x11d608: a machine-gunner the script gave an avoid zone ducks or
                            // side-steps when the player's aim passes through him (or one tick in a
                            // hundred anyway). The body volume tested is the port's.
                            bool avoid = false, duck = false;
                            if (g.avoids && !bazooka) {
                                const Vec3 eye = live->camera().eye, aim = unit(live->sight() - eye);
                                const Vec3 centre = stands + Vec3{0, 0.95f, 0};
                                if (anim.must_step || chance() < 0.01f) {
                                    avoid = true;
                                    duck = chance() < 0.5f;
                                } else if (dot(aim, unit(centre - eye)) >= 0.70687f) {
                                    const Vec3 point = eye + aim * dot(centre - eye, aim);
                                    avoid = std::hypot(point[0] - centre[0], point[2] - centre[2]) < 0.525f &&
                                            std::abs(point[1] - centre[1]) < 0.9f;
                                    duck = point[1] - centre[1] > 0.5f;
                                }
                            }
                            if (avoid) {
                                anim.state = State::Avoiding;
                                anim.stepped = !(duck && chance() < 0.5f);
                                if (!anim.stepped) {
                                    start(clip(random() & 1 ? "Duck" : "DuckFire"), false);
                                } else {
                                    int choice = int(random() & 1);
                                    if (anim.must_step && anim.last_step == choice) choice ^= 1;
                                    anim.last_step = choice;
                                    anim.must_step = false;
                                    constexpr std::string_view steps[] = {"SideStepL", "SideStepR", "SideStepFireL", "SideStepFireR"};
                                    start(clip(steps[choice + 2 * int(random() & 1)]), false);
                                }
                            } else if (!g.hold_fire && live->clock() >= anim.next_fire) {
                                // One round of the 25 goes with each fire animation, not each shot.
                                anim.state = State::Firing;
                                anim.rounds -= 1;
                                anim.next_fire = live->clock() + 1.0f;
                                constexpr std::string_view fire[] = {"Fire1", "Fire0", "Fire2", "Fire3", "Fire0", "Fire4"};
                                const bool up = bond[1] - g.position[1] > 0.5f * length(bond - stands);
                                const EaglClip* burst = up ? clip(bazooka ? (random() & 1 ? "FireUp0" : "FireUp1")
                                                                           : (random() & 1 ? "FireUp0" : "FireUp1"))
                                    : clip(bazooka ? "Fire0" : fire[anim.first_burst ? 0 : (random() * 6u >> 24) % 6]);
                                anim.first_burst = false;
                                start(burst, false);
                            }
                        }
                        break;
                    }
                    }
                    // Every Fire event of whatever clip is playing is one shot at the sled.
                    anim.player->advance(driving_app::kTickDt, [&](const EaglEvent& event) {
                        if (event.name.find("WeaponEvents_Fire") != std::string::npos) live->guard_shot(i, mission->session());
                    });
                    live->guard_puppet(i, actor_floor_point(frame(), anim.player->pose().translation[0]), anim.base_yaw);
                    continue;
                }
                if (!anim.player) {
                    if (!g.active || g.health <= 0) continue;
                    const auto kit = actor_kits.find(kSoldierActors[std::size_t(std::clamp(g.look, 21, 23) - 21)]);
                    const EaglClip* stand = clip("DefaultPose");
                    if (kit == actor_kits.end() || !stand) continue;
                    anim.kit = &kit->second;
                    anim.player = std::make_unique<EaglPlayer>(*anim.kit->skeleton);
                    anim.player->play(*stand, true);
                }
                // A soldier the port stages itself (a checkpoint start, where no script runs): it stands
                // and walks where the mission code puts it.
                const unsigned pick = rider_pick++;
                if (g.health <= 0 && !anim.dead) {
                    anim.dead = true;
                    anim.base = g.position, anim.base_yaw = g.yaw;
                    anim.fixed = true;
                    anim.in_place = g.claustrophobic;
                    if (const EaglClip* death = death_clip(pick)) anim.player->cross_fade(*death);
                } else if (anim.dead) {
                } else if (g.hurt_at > anim.hurt_seen) {
                    anim.hurt_seen = g.hurt_at;
                    anim.armed = true;
                    if (const EaglClip* hurt = hurt_clip(pick)) anim.player->cross_fade(*hurt);
                } else if (g.step_distance > 0.001f) {
                    const EaglClip* run = clip("Run0");
                    if (run && anim.player->clip() != run) anim.player->cross_fade(*run, true);
                    anim.armed = false;
                } else if (!anim.armed) {
                    // Neutral to Arming when the target comes into range.
                    if (g.active && length(bond - g.position) < g.range) {
                        anim.armed = true;
                        if (const EaglClip* arm = clip(bazooka ? "Relax2SRTF" : "Relax2RTF")) anim.player->cross_fade(*arm);
                    } else if (const EaglClip* stand = clip("DefaultPose"); stand && anim.player->clip() != stand) {
                        anim.player->cross_fade(*stand, true);
                    }
                } else if (g.fired_at > anim.fired_seen && anim.player->finished()) {
                    // The first burst is always Fire1; later ones are drawn from the table of six.
                    constexpr std::string_view fire[] = {"Fire1", "Fire0", "Fire2", "Fire3", "Fire0", "Fire4"};
                    const EaglClip* burst = clip(bazooka ? "Fire0" : fire[anim.fired ? pick % 6 : 0]);
                    anim.fired = true;
                    if (burst) anim.player->play(*burst);
                }
                if (g.fired_at > anim.fired_seen) anim.fired_seen = g.fired_at;
                anim.player->advance(driving_app::kTickDt);
            }
        }
        if (drive_audio) {
            const float gain = config.sfx_volume / 100.0f;
            const float speed = mission->session().player_speed();
            const float motor = std::clamp(speed / 12.0f, 0.0f, 1.0f);
            drive_audio->set_voice(sled_idle, {.volume = gain * 0.53f * (1.0f - motor), .pitch = 1.0f + 0.35f * motor});
            drive_audio->set_voice(sled_cruise, {.volume = gain * 0.57f * motor, .pitch = 0.82f + 0.026f * speed});
            drive_audio->set_voice(sled_snow, {.volume = gain * 0.23f * motor, .pitch = 0.82f + 0.019f * speed});
            const auto& camera = alpine->camera();
            const Vec3 forward = camera.target - camera.eye;
            const Vec3 right = cross(camera.up, forward);
            if (const auto& heli = alpine->helicopter()) {
                if (!drive_audio->voice_playing(heli_voice))
                    heli_voice = drive_audio->play_sample("Generic", "SFX_sno_heli", {.volume = 0.0f});
                const Vec3 offset = Vec3{(*heli)[12], (*heli)[13], (*heli)[14]} - camera.eye;
                const float azimuth = std::atan2(dot(offset, right), dot(offset, forward)) / 6.2831853f;
                const float distance = length(offset);
                drive_audio->set_voice(heli_voice, {.volume = gain * 0.67f / (1.0f + distance * 0.044f), .azimuth = azimuth});
            } else if (heli_voice) {
                drive_audio->stop_voice(heli_voice);
                heli_voice = 0;
            }
            for (const auto& sound : sounds) {
                if (sound.speech) {
                    // A stream the script names: music from the mission's music archive, anything else from
                    // its speech archive, read on first use.
                    const bool music = sound.bank.starts_with("music");
                    BigArchive* archive = music ? (alpine_streams ? alpine_streams->music() : nullptr)
                                                : alpine_speech_archive.get();
                    auto cached = alpine_stream_cache.find(sound.name);
                    if (cached == alpine_stream_cache.end() && archive) {
                        std::shared_ptr<const EaStream> stream;
                        try {
                            if (const auto* entry = archive->find(sound.name))
                                stream = std::make_shared<const EaStream>(DrivingMission::read_stream(*archive, *entry));
                        } catch (const std::exception&) {
                        }
                        cached = alpine_stream_cache.emplace(sound.name, std::move(stream)).first;
                    }
                    if (cached == alpine_stream_cache.end() || !cached->second) continue;
                    if (music) {
                        if (config.music_volume > 0)
                            drive_audio->queue_stream(audio::DrivingAudio::Channel::Music, cached->second,
                                {.volume = config.music_volume / 100.0f * drive_audio_headroom(), .loop = sound.bank == "music-loop"});
                    } else {
                        drive_audio->queue_stream(audio::DrivingAudio::Channel::Speech, cached->second,
                                                  {.volume = sound.volume * gain});
                    }
                    continue;
                }
                const Vec3 offset = sound.pos - camera.eye;
                const float distance = length(offset);
                const float volume = sound.volume * (config.sfx_volume / 100.0f) / (1.0f + distance * 0.055f);
                const float azimuth = std::atan2(dot(offset, right), dot(offset, forward)) / 6.2831853f;
                const audio::DrivingPlayParams params{.volume = volume, .azimuth = azimuth, .loop = false};
                if (!sound.bank.empty()) {
                    drive_audio->play_bank_sample(sound.bank, sound.name, params);
                    continue;
                }
                if (!drive_audio->play_sample("Weapons", sound.name, params) &&
                    !drive_audio->play_sample("Generic", sound.name, params) &&
                    !drive_audio->play_sample("Collisions", sound.name, params) &&
                    !drive_audio->play_sample("Smackables", sound.name, params))
                    drive_audio->play_sample("Actors", sound.name, params);
            }
        }
    }

    void draw_gunner_hud(const driving_app::AlpineEscape& alpine, ui::TextStyle style, const Mat4& vp) {
        if (alpine.exterior()) return;
        health_hud->draw(ui, text);
        style.font = 2;
        style.color = 0x745E3CFF;
        style.align = ui::Align::Right;
        const float right = 320.0f + ui.canvas_width() * 0.5f;
        const int ammo = alpine.grenade_selected() ? alpine.grenade_ammo() : alpine.ammo();
        text.draw(right - 30.0f, 367, std::to_string(ammo) + (alpine.grenade_selected() ? "\nJL-7C" : "\nJL-7"), style);
        const ui::Color sight = alpine.locked() ? ui::Color{0x73, 0xB0, 0x34, 0x80}
                                              : ui::Color{0xB0, 0x24, 0x17, 0x80};
        float x = 320, y = 223.75f;
        const Vec3& p = alpine.sight();
        if (const float w = vp[3] * p[0] + vp[7] * p[1] + vp[11] * p[2] + vp[15]; w > 0.1f) {
            const Vec3 clip = transform_point(vp, p) * (1.0f / w);
            x = 320.0f + clip[0] * ui.canvas_width() * 0.5f;
            y = (1.0f - clip[1]) * ui::kScreenH * 0.5f;
        }
        ui.fill({x - 5, y - 0.75f, 3, 1.5f}, sight);
        ui.fill({x + 2, y - 0.75f, 3, 1.5f}, sight);
        ui.fill({x - 0.7f, y - 4.75f, 1.5f, 3}, sight);
        ui.fill({x - 0.7f, y + 2.25f, 1.5f, 3}, sight);
        style.align = ui::Align::Center;
        if (mission->hud().time_s < 5.5f) text.draw(320, 99, mission->hud().objective, style);
        if (alpine.show_ravine_objective()) text.draw(320, 104, std::string("NEW OBJECTIVE\n") + alpine.objective(), style);
        if (alpine.gate_waiting() && !alpine.gate_destroyed())
            text.draw(320, 99, alpine.grenade_selected() ? "Aim at the gate and fire" : "C / R2   Select JL-7C", style);
        if (mission->hud().message_timer > 0) text.draw(320, 385, mission->hud().message, style);
        if (alpine.token_notice() > 0) {
            style.color = 0xFFE4A3FF;
            text.draw(320, 106, "007 Token Collected", style);
        }
    }

    void draw_animated_track(std::span<const driving_app::TrackAnimatedPiece> pieces,
                             std::span<const driving_app::SceneRenderer::Handle> handles,
                             float frame, const Mat4& vp) {
        for (std::size_t i = 0; i < pieces.size(); ++i) {
            const auto& piece = pieces[i];
            const float f = std::min(frame, float(piece.frames.size() - 1));
            const std::size_t first = std::size_t(f), next = std::min(first + 1, piece.frames.size() - 1);
            const float t = f - float(first);
            const auto& a = piece.frames[first];
            const auto& b = piece.frames[next];
            const Mat4 local = quat_trans_to_mat(slerp(a.rotation, b.rotation, t), a.position + (b.position - a.position) * t);
            renderer->draw(handles[i], vp, mul(piece.placement, local));
        }
    }

    void draw_bridge(const driving_app::AlpineEscape& alpine, const Mat4& vp) {
        if (alpine.bridge_destroyed()) {
            renderer->draw(bridge_ends, vp);
            draw_animated_track(level->render_extras().bridge_debris, bridge_debris, alpine.bridge_blast_age() * 15.0f, vp);
        } else {
            renderer->draw(bridge_intact, vp);
        }
        if (const auto& heli = alpine.helicopter()) {
            constexpr float quarter_turn = 1.5707963f;
            const Mat4 model = mul(*heli, drone::drone_model_matrix({}, quarter_turn));
            renderer->draw(helicopter_body, vp, model);
            // Spin the original main rotor around its bind-table hub.
            constexpr Vec3 hub{0, 0, -0.24f};
            const Mat4 spin = drone::drone_model_matrix(hub, alpine.clock() * 34.0f);
            Mat4 origin = identity();
            origin[14] = -hub[2];
            renderer->draw(helicopter_rotor, vp, mul(model, mul(spin, origin)));
        }
        if (const auto rocket = alpine.bridge_rocket()) {
            Vec3 direction = driving_app::AlpineEscape::kBridgeCenter - *rocket;
            direction = direction * (1.0f / length(direction));
            Vec3 right = cross(Vec3{0, 1, 0}, direction);
            right = right * (1.0f / length(right));
            const Vec3 up = cross(direction, right);
            const Mat4 trail{right[0] * .18f, right[1] * .18f, right[2] * .18f, 0,
                             up[0] * .18f, up[1] * .18f, up[2] * .18f, 0,
                             direction[0] * 2.8f, direction[1] * 2.8f, direction[2] * 2.8f, 0,
                             (*rocket)[0], (*rocket)[1], (*rocket)[2], 1};
            renderer->draw(shot_handle, vp, trail, false);
        }
        if (const auto round = alpine.helicopter_round()) {
            Mat4 model = drone::drone_model_matrix(*round, 0);
            model[0] = model[5] = model[10] = 0.29f;
            renderer->draw(shot_handle, vp, model, false);
        }
        if (!alpine.ravine_armor_collected()) renderer->draw(ravine_armor, vp);
    }

    void draw_chalet(const driving_app::AlpineEscape& alpine, const Mat4& vp) {
        if (!alpine.chalet_door_broken()) {
            renderer->draw(chalet_door_exterior, vp);
            renderer->draw(chalet_door, vp);
        } else if (alpine.chalet_door_age() < 0.95f) {
            const float t = alpine.chalet_door_age();
            const Vec3 anchor = driving_app::AlpineEscape::kChaletDoor;
            const Vec3 travel = {t * 3.7f, t * (2.0f - t * 5.0f), -t * 5.1f};
            const Mat4 spin = drone::drone_model_matrix(anchor + travel, t * 4.5f);
            Mat4 local = identity();
            for (int axis = 0; axis < 3; ++axis) local[12 + axis] = -anchor[axis];
            renderer->draw(chalet_door, vp, mul(spin, local));
        }
        if (!alpine.chalet_window_broken())
            for (const auto window : chalet_windows) renderer->draw(window, vp);
        for (std::size_t i = 0; i < chalet_rails.size(); ++i) {
            const float frame = alpine.chalet_rail_broken(i) ? alpine.chalet_rail_age(i) * 15.0f : 0.0f;
            draw_animated_track(level->render_extras().chalet_rails[i], chalet_rails[i], frame, vp);
        }
    }

    void draw_vehicle_lock(const Mat4& view_projection, const std::optional<Vec3>& aim) {
        if (!aim) return;
        const auto& p = *aim;
        const float w = view_projection[3] * p[0] + view_projection[7] * p[1] +
                        view_projection[11] * p[2] + view_projection[15];
        if (w <= 0.1f) return;
        const Vec3 clip = transform_point(view_projection, p) * (1.0f / w);
        if (std::abs(clip[0]) >= 0.97f || std::abs(clip[1]) >= 0.95f) return;
        const float x = 320.0f + clip[0] * ui.canvas_width() * 0.5f;
        const float y = (1.0f - clip[1]) * ui::kScreenH * 0.5f;
        const ui::Color red{0x80, 0x15, 0x0B, 0x80};
        for (const float dx : {-13.0f, 11.0f})
            for (const float dy : {-13.0f, 11.0f}) {
                ui.fill({x + dx + (dx > 0 ? -6.0f : 0.0f), y + dy, 8, 2}, red);
                ui.fill({x + dx, y + dy + (dy > 0 ? -6.0f : 0.0f), 2, 8}, red);
            }
    }

    void draw_road_hud(const driving_app::DrivingHud& hud, ui::TextStyle style, const Mat4& vp) {
        health_hud->draw(ui, text);
        draw_vehicle_lock(vp, mission->vanquish_missile_target());
        style.font = 2;
        style.color = 0x745E3CFF;
        style.align = ui::Align::Center;
        const int remaining = static_cast<int>(std::ceil(hud.time_remaining));
        char clock[16];
        std::snprintf(clock, sizeof clock, "%d:%02d", remaining / 60, remaining % 60);
        ui.fill({287, 30, 66, 32}, {14, 14, 20, 84});
        ui::TextStyle timer = style;
        timer.scale_x = timer.scale_y = 1.35f;
        text.draw(320, 52, clock, timer);
        if (hud.enemies_remaining >= 0)
            text.draw(320, 77, "Enemies remaining: " + std::to_string(hud.enemies_remaining), style);
        if (const auto* intro = mission->paris_intro(); hud.time_s - (intro ? intro->seconds() : 0.0f) < 4.0f &&
            !hud.objective.empty()) {
            const float width = text.measure(hud.objective, style).width + 24.0f;
            ui.fill({320.0f - width / 2.0f, 96.0f, width, 54.0f}, {14, 14, 20, 56});
            ui::TextStyle title = style;
            title.color = 0x806023FF;
            text.draw(320, 118, "NEW OBJECTIVE", title);
            text.draw(320, 140, hud.objective, style);
        }
        using driving_app::SecondaryKind;
        std::string_view name;
        switch (hud.secondary) {
            case SecondaryKind::Missiles: name = "Missile"; break;
            case SecondaryKind::Rockets: name = "Rocket"; break;
            case SecondaryKind::Torpedoes: name = "Torpedo"; break;
            case SecondaryKind::RemoteTorpedoes: name = "Remote Torpedo"; break;
            case SecondaryKind::Cannon: name = "Cannon"; break;
            case SecondaryKind::Mines: name = "Mine"; break;
            case SecondaryKind::None: break;
        }
        if (!name.empty()) {
            style.align = ui::Align::Right;
            const float right = 320.0f + ui.canvas_width() * 0.5f;
            const std::string readout = hud.machine_gun_selected ? "\nMachine Gun"
                : std::to_string(hud.secondary_ammo) + "\n" + std::string(name);
            text.draw(right - 30.0f, 367, readout, style);
        }
        if (hud.emp_selected || hud.smoke_available || hud.smoke_time > 0.0f) {
            style.align = ui::Align::Right;
            const float right = 320.0f + ui.canvas_width() * 0.5f;
            const char* label = hud.emp_selected ? (hud.gadget_emp > 0 ? "~L EMP" : "EMP recharging")
                                                : (hud.smoke_time > 0.0f ? "Smoke deployed" : "~L Smoke screen");
            text.draw(right - 30.0f, 415, label, style);
        } else if (desc->viv == "MIS01") {
            style.align = ui::Align::Right;
            text.draw(290.0f + ui.canvas_width() * 0.5f, 415, hud.speed_text(), style);
        }
        if (hud.message_timer > 0 && !hud.message.empty()) {
            style.align = ui::Align::Center;
            text.draw(320, 397, hud.message, style);
        }
    }

    void draw_driving_iris(float left, float damage, ui::Color tint) {
        // Seven blades and four mirrored rim quadrants from the driving HUD GAL.
        struct IrisBlade { float x, y; ui::Rect source; };
        constexpr IrisBlade iris[] = {
            {56, 363, {117, 193, 52, 33}}, {68, 386, {122, 152, 43, 40}},
            {72, 394, {221, 92, 34, 52}},  {37, 405, {0, 193, 65, 41}},
            {26, 394, {65, 193, 52, 40}},  {26, 367, {201, 168, 40, 52}},
            {46, 361, {216, 0, 36, 51}},
        };
        const float healthy_blades = std::clamp(1.0f - damage, 0.0f, 1.0f) * float(std::size(iris));
        for (std::size_t i = 0; i < std::size(iris); ++i) {
            const auto& blade = iris[i];
            const float fill = std::clamp(healthy_blades - float(i), 0.0f, 1.0f);
            ui.draw(kSubHudAtlas, {left + blade.x, 327.0f + (blade.y - 361.0f) * 0.94f, blade.source.w, blade.source.h * 0.94f},
                    blade.source, {tint.r, tint.g, tint.b, static_cast<std::uint8_t>(16.0f + 96.0f * fill)});
        }
        for (int dx : {-1, 1})
            for (int dy : {-1, 1}) {
                ui.draw(kSubHudAtlas, {left + (dx < 0 ? 24.0f : 68.0f), dy < 0 ? 327.0f : 367.0f, 44, 40},
                        {dx < 0 ? 195.0f : 152.0f, dy < 0 ? 107.0f : 64.0f,
                         float(dx) * 43.0f, float(dy) * 43.0f}, {tint.r, tint.g, tint.b, 0x60});
            }
    }

    void draw_sub_hud(const driving_app::DrivingHud& hud) {
        const float left = (ui::kScreenW - ui.canvas_width()) * 0.5f;
        const float right = ui::kScreenW - left;
        draw_driving_iris(left, hud.damage01, {0x3B, 0x80, 0x73, 0xFF});
        if (hud.secondary != driving_app::SecondaryKind::RemoteTorpedoes) {
            constexpr ui::Color sight{0x72, 0x76, 0x78, 0x1C};
            ui.draw(kSubHudAtlas, {305.5f, 202.5f, 29, 29}, {161, 226, 29, 29}, sight);
            for (int dx : {-1, 1})
                for (int dy : {-1, 1}) {
                    ui.draw(kSubHudTargetAtlas, {dx < 0 ? 186.0f : 438.0f, dy < 0 ? 185.0f : 229.0f, 16, 32},
                            {dx < 0 ? 96.0f : 112.0f, dy < 0 ? 105.0f : 137.0f,
                             float(-dx) * 16.0f, float(-dy) * 32.0f}, sight);
                }
        }

        ui::TextStyle style{.font = 2, .color = 0x786348FF, .drop_shadow = true, .align = ui::Align::Right,
                            .scale_x = 1.24f};
        if (hud.secondary == driving_app::SecondaryKind::Torpedoes ||
            hud.secondary == driving_app::SecondaryKind::RemoteTorpedoes) {
            text.draw(right - 32.0f, 382.0f, std::to_string(hud.secondary_ammo), style);
            text.draw(right - 32.0f, 401.0f,
                      hud.secondary == driving_app::SecondaryKind::RemoteTorpedoes ? "Remote Torpedo" : "Torpedo", style);
        }
        style.align = ui::Align::Center;
        if (hud.dock_charges_planted >= 0) {
            constexpr int total = int(driving_app::kDescentCharges.size() - driving_app::kDescentSiloChargeCount);
            std::string status = "Dock Q-Charges " + std::to_string(hud.dock_charges_planted) + "/" + std::to_string(total);
            if (hud.dock_charge_target && !hud.q_charge_ready) {
                const Vec3 delta = *hud.dock_charge_target - mission->session().player_position();
                const Vec3 forward = mission->session().player_forward();
                const float bearing = std::atan2(delta[0] * forward[2] - delta[2] * forward[0],
                                                  delta[0] * forward[0] + delta[2] * forward[2]);
                const char* direction = std::abs(bearing) > 2.4f ? "behind" :
                                        bearing > 0.45f ? "right" : bearing < -0.45f ? "left" : "ahead";
                status += "  |  " + std::to_string(int(std::lround(length(delta)))) + " m " + direction;
                const int depth = int(std::lround(delta[1]));
                if (std::abs(depth) >= 3)
                    status += ", " + std::to_string(std::abs(depth)) + (depth < 0 ? " m deeper" : " m higher");
            }
            ui::TextStyle tracker = style;
            tracker.color = 0xEAC890FF;
            text.draw(320, 337, status, tracker);
        }
        if (hud.q_charge_ready) text.draw(320, 360, "Press ~L to deploy Q-Charge", style);
        if (hud.objective_timer > 0 && !hud.objective.empty()) {
            style.scale_x = 1.32f;
            const float width = std::max(330.0f, text.measure(hud.objective, style).width + 18.0f);
            ui.fill({320.0f - width * 0.5f, 96.0f, width, 54.0f}, {0x04, 0x09, 0x12, 0x45});
            ui::TextStyle title = style;
            title.color = 0x80591CFF;
            text.draw(320, 119, "NEW OBJECTIVE", title);
            text.draw(320, 141, hud.objective, style);
        } else if (hud.message_timer > 0 && !hud.message.empty()) {
            text.draw(320.0f, 119.0f, hud.message, style);
        }
    }

    void draw_island_hud(const driving_app::DrivingHud& hud, const Mat4& vp) {
        const float left = (ui::kScreenW - ui.canvas_width()) * 0.5f;
        draw_driving_iris(left, hud.damage01, {0x79, 0x80, 0x53, 0xFF});
        if (hud.armor01 > 0.0f) {
            ui.fill({left + 43, 413, 51, 4}, {54, 36, 17, 220});
            ui.fill({left + 44, 414, 49 * hud.armor01, 2}, {246, 186, 75, 255});
        }
        ui::TextStyle style{.font = 2, .color = 0xC7AD7CFF, .drop_shadow = true, .align = ui::Align::Right};
        const float right = ui::kScreenW - left - 32.0f;
        if (hud.machine_gun_selected) {
            text.draw(right, 401, "Machine Gun", style);
        } else if (hud.secondary == driving_app::SecondaryKind::Missiles) {
            text.draw(right, 382, std::to_string(hud.secondary_ammo), style);
            text.draw(right, 401, "Missile", style);
            if (hud.secondary_ammo > 0) draw_vehicle_lock(vp, mission->island_missile_target());
        }
        style.align = ui::Align::Center;
        if (hud.objective_timer > 0.0f && !hud.objective.empty())
            text.draw(320, 100, hud.objective, style);
        if (!hud.island_interaction.empty()) {
            text.draw(320, 346, hud.island_interaction, style);
            if (hud.island_transfer >= 0.0f) {
                ui.fill({247, 369, 146, 8}, {33, 30, 23, 215});
                ui.fill({249, 371, 142 * hud.island_transfer, 4}, {199, 173, 124, 255});
            }
        }
        if (hud.message_timer > 0.0f && !hud.message.empty())
            text.draw(320, 385, hud.message, style);
    }

    void draw_island_finale_hud(const driving_app::DrivingHud& hud, const Mat4& vp) {
        const float left = (ui::kScreenW - ui.canvas_width()) * 0.5f;
        draw_driving_iris(left, hud.damage01, {0x3B, 0x97, 0x96, 0xFF});
        constexpr ui::Color sight{0xCF, 0x37, 0x23, 0xDD};
        ui.fill({306, 211, 9, 1}, sight);
        ui.fill({325, 211, 9, 1}, sight);
        ui.fill({319.5f, 198, 1, 9}, sight);
        ui.fill({319.5f, 216, 1, 9}, sight);
        draw_vehicle_lock(vp, mission->island_finale_lock_position());
        ui::TextStyle label{.font = 2, .color = 0xEAC890FF, .drop_shadow = true, .align = ui::Align::Right};
        const float right = ui::kScreenW - left - 32.0f;
        const bool flight = mission->island_flight();
        const std::string_view weapon = hud.machine_gun_selected ? (flight ? "Pulse" : "SNT - Pulse")
            : flight ? "D1600 Rockets" : "SNT - Main";
        text.draw(right, 401, weapon, label);
        text.draw(right, 382, std::to_string(hud.secondary_ammo), label);
        label.align = ui::Align::Center;
        text.draw(320, 85, hud.objective, label);
        if (hud.time_s < 10.0f) text.draw(320, 374, "Fire ~R    Switch weapon ~L", label);
        if (hud.message_timer > 0.0f) text.draw(320, 392, hud.message, label);
    }

    void draw_torpedo_camera(const driving_app::DrivingHud& hud) {
        const float width = ui.canvas_width(), left = (ui::kScreenW - width) * 0.5f;
        for (int y = 0; y < ui::kScreenH; y += 3)
            ui.fill({left, float(y), width, 1}, {0x00, 0x00, 0x00, 0x27});
        constexpr ui::Color line{0x7B, 0x6C, 0x65, 0x58};
        for (const float x : {98.0f, 542.0f}) for (const float y : {76.0f, 342.0f}) {
            ui.fill({x < 320 ? x : x - 62, y, 62, 1}, line);
            ui.fill({x, y < 200 ? y : y - 60, 1, 60}, line);
        }
        const ui::TextStyle label{.font = 2, .color = 0x8B6B50AF, .scale_x = 0.8f, .scale_y = 0.8f};
        text.draw(126, 94, "Guided Torpedo Camera", label);
        if (int(hud.time_s * 4) % 2 == 0) ui.fill({113, 88, 7, 7}, {0x32, 0xFF, 0x59, 0xFF});
    }

    void draw_descent_radio(const driving_app::DrivingHud& hud) {
        if (hud.radio_timer <= 0 || hud.radio_subtitle.empty()) return;
        const ui::TextStyle subtitle{.font = 2, .color = 0xEAC890FF, .drop_shadow = true,
                                    .align = ui::Align::Center};
        text.draw(320, 417, hud.radio_subtitle, subtitle);
    }

    // The island's sea is painted on the sky dome, which has no depth, and its near-shore patches are
    // translucent, so from the air the terrain below sea level shows as if the water were missing. An opaque
    // plane just under the authored surface hides it. Sea level, texture, tiling and tint come from the
    // level's own flat ocean batch.
    void build_sea_plane() {
        const driving_app::MeshBatch* source = nullptr;
        for (const auto& batch : level->track().batches) {
            if (batch.shape.rfind("ocn", 0) != 0 || batch.vertices.size() < 3) continue;
            float lo = batch.vertices[0].pos[1], hi = lo;
            for (const auto& v : batch.vertices) lo = std::min(lo, v.pos[1]), hi = std::max(hi, v.pos[1]);
            if (hi - lo < 0.3f && (!source || batch.vertices.size() > source->vertices.size())) source = &batch;
        }
        if (!source || source->indices.size() < 3) return;
        const auto& a = source->vertices[source->indices[0]];
        const auto& b = source->vertices[source->indices[1]];
        const float span = std::hypot(b.pos[0] - a.pos[0], b.pos[2] - a.pos[2]);
        const float tiling = span > 1e-3f ? std::hypot(b.uv[0] - a.uv[0], b.uv[1] - a.uv[1]) / span : 0.02f;
        const float sea = a.pos[1] - 0.2f, reach = 9000.0f;
        const Vec3 centre = (level->track().min + level->track().max) * 0.5f;
        driving_app::SceneMesh mesh;
        auto& plane = mesh.batches.emplace_back();
        plane.shape = source->shape;
        constexpr int kCells = 24;   // subdivided so per-vertex fog depth stays accurate across the plane
        for (int z = 0; z <= kCells; ++z)
            for (int x = 0; x <= kCells; ++x) {
                const float px = centre[0] + reach * (2.0f * float(x) / kCells - 1.0f);
                const float pz = centre[2] + reach * (2.0f * float(z) / kCells - 1.0f);
                plane.vertices.push_back({{px, sea, pz}, {px * tiling, pz * tiling}, a.rgba | 0xFF000000u});
            }
        for (std::uint32_t z = 0; z < kCells; ++z)
            for (std::uint32_t x = 0; x < kCells; ++x) {
                const std::uint32_t i = z * (kCells + 1) + x;
                plane.indices.insert(plane.indices.end(), {i, i + 1, i + kCells + 1, i + 1, i + kCells + 2, i + kCells + 1});
            }
        sea_plane = renderer->upload(mesh);
    }

    // Share of the surface sunlight that reaches `point`: rays towards the key light (one straight, four
    // slightly spread for a soft edge) tested against the track collision up to the surface.
    float sun_exposure(const Vec3& point) const {
        const Vec3 key = driving_app::vnormalized(level->key_light_direction());
        if (key[1] < 0.05f) return 1.0f;
        const Vec3 side = driving_app::vnormalized(cross(key, Vec3{0, 0, 1})), across = cross(key, side);
        const auto& collision = mission->session().collision();
        int clear = 0;
        constexpr float kSpread[5][2] = {{0, 0}, {0.14f, 0}, {-0.14f, 0}, {0, 0.14f}, {0, -0.14f}};
        for (const auto& s : kSpread) {
            const Vec3 ray = driving_app::vnormalized(key + side * s[0] + across * s[1]);
            const float reach = std::clamp((8.0f - point[1]) / std::max(ray[1], 0.05f), 2.0f, 700.0f);
            driving_app::SegmentHit hit;
            if (!collision.segment_hit(point + ray * 0.45f, point + ray * reach, hit)) ++clear;
        }
        return float(clear) / 5.0f;
    }

    // Deep Descent: caustics come from the surface, so cave ceilings and walls with rock overhead must not
    // show them. The map has no such flag; this derives it once from the collision mesh, per world vertex.
    driving_app::SceneMesh bake_sun_exposure() const {
        driving_app::SceneMesh mesh = level->track();
        std::unordered_map<std::uint64_t, float> cache;   // vertices are shared between batches
        for (auto& batch : mesh.batches) {
            if (batch.translucent) continue;
            for (auto& v : batch.vertices) {
                const auto cell = [](float x) { return std::uint64_t(std::int64_t(std::floor(x * 4.0f)) & 0x1FFFFF); };
                const std::uint64_t key = cell(v.pos[0]) | cell(v.pos[1]) << 21 | cell(v.pos[2]) << 42;
                auto [it, fresh] = cache.try_emplace(key, 1.0f);
                if (fresh) it->second = sun_exposure({v.pos[0], v.pos[1], v.pos[2]});
                v.sun = it->second;
            }
        }
        return mesh;
    }

    void draw_frame() {
        int w, h;
        window.begin_frame(w, h);
        const auto torpedo_camera = mission->descent_torpedo_camera();
        renderer->set_guided_camera(torpedo_camera.has_value());
        // The drive camera uses the selected native window aspect; UI elements draw
        // over the full window unless the saved original 4:3 pillarbox option is on.
        const GameView gv = game_view(config, w, h);
        const int gl_y = h - gv.y - gv.h;
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, w, h);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (postfx) {
            // Murky water has no crisp contact shadows.
            postfx->settings.ambient_occlusion = config.ambient_occlusion && !level->water_lighting();
            postfx->settings.fxaa = config.fxaa;
            postfx->begin(w, h);
            gl::set_alpha_to_coverage(window.msaa_samples() > 0);
        }
        renderer->set_time(mission->hud().time_s);
        if (postfx && level->water_lighting()) {
            // Ease towards the sample so the sub does not flicker at a cave mouth.
            object_sun += (sun_exposure(mission->session().player_position()) - object_sun) * 0.08f;
            renderer->set_sun_exposure(track_handle, object_sun);
        }
        glEnable(GL_SCISSOR_TEST);
        glViewport(gv.x, gl_y, gv.w, gv.h);
        glScissor(gv.x, gl_y, gv.w, gv.h);
        auto fog = level->fog_colour();
        if (torpedo_camera) fog = {fog[0] * 1.08f + 0.027f, fog[1] * 0.10f, fog[2] * 0.14f};
        glClearColor(fog[0], fog[1], fog[2], 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        const auto* alpine = mission->alpine();
        const auto* paris_intro = mission->paris_intro();
        if (paris_intro && !paris_intro->active()) paris_intro = nullptr;
        const auto& vanquish_scene = mission->vanquish_scene_camera();
        const auto& paris_scene = mission->paris_chase_camera();
        const auto& descent_scene = mission->descent_scene_camera();
        const auto& island_scene = mission->island_camera();
        const driving_app::CameraPose& c = paris_intro ? paris_intro->camera() : paris_scene ? *paris_scene : vanquish_scene ? *vanquish_scene
            : descent_scene ? *descent_scene : island_scene ? *island_scene : torpedo_camera ? *torpedo_camera
            : (alpine ? alpine->camera() : mission->session().camera_pose());
        const Mat4 view = driving_app::drive_view_matrix(c.eye, c.target, c.up);
        const Mat4 projection = perspective(c.fovy, gv.aspect, c.znear, c.zfar);
        const Mat4 vp = mul(projection, view);
        if (level->snow_track()) {
            const auto& player = mission->session();
            renderer->set_view_lights(c.eye, level->render_extras().lamps, player.player_position(), player.player_forward());
            renderer->draw_sky(sky_handle, vp, c.eye, mission->hud().time_s);
            renderer->draw(snow_underlay, vp, identity(), true, 0.0f, c.znear);
        } else if (desc->viv == "MIS13A" || mission->island_finale()) {
            renderer->set_street_lights(c.eye, c.target, level->render_extras().street_lamps, true);
            renderer->draw_sky(sky_handle, vp, c.eye, mission->hud().time_s);
        } else if (desc->viv == "MIS01") {
            renderer->draw_sky(sky_handle, vp, c.eye);
            renderer->set_street_lights(c.eye, c.target, level->render_extras().street_lamps);
        } else if (level->water_lighting()) {
            renderer->set_water_view(c.eye, mission->hud().time_s, mission->underwater_searchlights());
        }
        if (!island_launcher_handles.empty() || vehicle_reflections)
            renderer->update_vehicle_reflections(track_handle,
                level->render_extras().sky.batches.empty() ? std::nullopt : std::optional{sky_handle},
                mission->session().player_position(), c.eye, mission->hud().damage01);
        if (sea_plane) renderer->draw(*sea_plane, vp);   // before the track: its translucent shore water blends over it
        renderer->draw(track_handle, vp);
        for (std::size_t i = 0; i < island_finale_props.size(); ++i)
            if (const auto pose = mission->island_finale_prop_pose(i))
                renderer->draw(island_finale_props[i], vp, *pose);
        if (desc->viv == "MIS13A") {
            for (std::size_t i = 0; i < island_gates.size(); ++i)
                renderer->draw(island_gates[i], vp, mission->island_gate_matrix(i));
            for (std::size_t i = 0; i < island_canyon_meshes.size(); ++i)
                if (mission->island_canyon_piece_visible(i))
                    renderer->draw(island_canyon_meshes[i], vp, mission->island_canyon_matrix(i));
            for (std::size_t i = 0; i < island_sentinels.size(); ++i) {
                if (mission->island_sentinel_raised(i)) renderer->draw(island_sleeves[i], vp);
                for (std::size_t j = 0; j < island_sentinels[i].size(); ++j)
                    if (mission->island_sentinel_piece_visible(i, j))
                        renderer->draw(island_sentinels[i][j], vp, mission->island_sentinel_piece_matrix(i, j));
            }
            if (const auto laser = mission->island_sentinel_beam()) {
                const auto& [from, to] = *laser;
                const Vec3 beam = to - from;
                const Vec3 axis = beam * (1.0f / std::max(0.01f, length(beam)));
                const Vec3 side = cross(Vec3{0, 1, 0}, axis) * 0.14f;
                const Vec3 up = cross(axis, side);
                const Vec3 center = (to + from) * 0.5f;
                renderer->draw(island_laser, vp,
                    {side[0], side[1], side[2], 0, up[0], up[1], up[2], 0,
                     beam[0], beam[1], beam[2], 0, center[0], center[1], center[2], 1}, false);
            }
        }
        if (desc->viv == "MIS11") for (std::size_t i = 0; i < driving_app::kDescentSensorGrids.size(); ++i) {
            renderer->draw(mission->descent_grid_online(i) ? descent_grid[i * 2] : descent_grid_inactive[i], vp);
            if (mission->descent_grid_powered(i)) renderer->draw(descent_grid[i * 2 + 1], vp);
        }
        if (desc->viv == "MIS11") for (std::size_t i = 0; i < descent_gate.size(); ++i)
            renderer->draw(descent_gate[i], vp, mission->descent_gate_matrix(i));
        if (desc->viv == "MIS11") for (std::size_t i = 0; i < descent_wreck.size(); ++i)
            renderer->draw(descent_wreck[i], vp, mission->descent_wreck_matrix(i));
        if (desc->viv == "MIS11") for (std::size_t i = 0; i < descent_charges.size(); ++i)
            if (mission->descent_charge_planted(i)) renderer->draw(descent_charges[i], vp);
        if (!paris_crane_ramp.empty()) {
            const auto* intro = mission->paris_intro();
            draw_animated_track(level->render_extras().paris_crane_ramp, paris_crane_ramp,
                                intro ? intro->crane_ramp_frame() : 0.0f, vp);
        }
        renderer->draw_track_props(vp, mission->session().track_impacts());
        if (snow_track_renderer) snow_track_renderer->draw(*snow_tracks, vp);
        const bool riding = alpine && !alpine->exterior();
        // Clip the seat and inner cowling close to Bond's eyes. When the
        // sled pitches into a dip those polygons otherwise cover the trail.
        if (paris_intro) {
            paris_view->draw_helicopter(*renderer, *paris_intro, vp);
            if (const auto aston = paris_intro->player_pose()) renderer->draw(body_handle, vp, *aston);
        } else if (mission->island_finale()) {
            if (mission->island_flight() && mission->island_finale_cinematic())
                if (const auto pose = mission->island_finale_player_pose()) renderer->draw(body_handle, vp, *pose);
        } else if (!mission->descent_hide_player()) {
            renderer->draw(riding ? gunner_body_handle : body_handle, vp, mission->session().body_matrix(),
                           true, riding ? 0.92f : 0.0f);
            for (std::size_t i = 0; i < sub_part_handles.size(); ++i)
                renderer->draw(sub_part_handles[i], vp, mission->session().sub_part_matrix(i));
            for (std::size_t i = 0; i < island_launcher_handles.size(); ++i)
                if (mission->island_launcher_part_visible(i))
                    renderer->draw(island_launcher_handles[i], vp, mission->island_launcher_matrix(i));
        }
        if (alpine) {
            if (alpine->garage_destroyed()) {
                // The level's own key tracks throw the pieces and leave them as the wreck.
                draw_animated_track(level->render_extras().garage_debris, garage_fragments,
                                    alpine->garage_blast_age() * 15.0f, vp);
            } else {
                renderer->draw(garage_intact, vp);
            }
            if (alpine->timer_cut()) {
                renderer->draw(garage_bomb, vp, identity(), false);
                renderer->draw(bomb_digits[alpine->timer_digit()], vp, identity(), false);
            }
            for (std::size_t i = 0; i < barrel_handles.size(); ++i)
                if (!alpine->barrels()[i].destroyed) renderer->draw(barrel_handles[i], vp);
            if (alpine->token_visible()) {
                const Vec3 anchor = driving_app::AlpineEscape::kHillToken;
                const float t = alpine->clock();
                const Mat4 spin = drone::drone_model_matrix(anchor + Vec3{0, 0.17f * std::sin(t * 4.0f), 0}, t * 2.6f);
                Mat4 local = identity();
                for (int i = 0; i < 3; ++i) local[12 + i] = -anchor[i];
                renderer->draw(hill_token, vp, mul(spin, local));
            }
            draw_bridge(*alpine, vp);
            draw_chalet(*alpine, vp);
            if (!alpine->grate_broken()) renderer->draw(drain_grate, vp);
            if (!alpine->gate_destroyed()) {
                constexpr Vec3 hinges[] = {{1637.731f, -169.308f, 284.806f}, {1637.759f, -169.224f, 272.411f}};
                for (std::size_t i = 0; i < castle_gate.size(); ++i) {
                    const float angle = alpine->gate_closure() * (i == 0 ? 1.5707963f : -1.5707963f);
                    const float c = std::cos(angle), s = std::sin(angle);
                    const Vec3 h = hinges[i];
                    const Mat4 leaf{c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0,
                                    h[0] - c * h[0] - s * h[2], 0, h[2] + s * h[0] - c * h[2], 1};
                    renderer->draw(castle_gate[i], vp, leaf);
                }
            }
            if (alpine->grenade().life > 0) {
                Mat4 shot = identity();
                const auto& p = alpine->grenade().pos;
                for (int a = 0; a < 3; ++a) {
                    shot[a * 5] = 0.25f;
                    shot[12 + a] = p[a];
                }
                renderer->draw(shot_handle, vp, shot, false);
            }
            const Vec3 right{view[0], view[4], view[8]};
            const Vec3 up{view[1], view[5], view[9]};
            const CharacterLighting snow_lighting{.tint={0.55f, 0.59f, 0.67f}};
            if (actor_renderer) {
                // The chalet's guests, lit warm by the lodge. Drawn out to the distance the original keeps
                // them alive at (250 units).
                const driving_app::ActorLight lodge{{0.62f, 0.52f, 0.40f}, {0.2f, 0.9f, 0.3f}, {0.40f, 0.34f, 0.26f}};
                for (std::size_t i = 0; i < guest_anims.size() && i < alpine->chalet_guests().size(); ++i) {
                    const GuestAnim& anim = guest_anims[i];
                    const auto& guest = alpine->chalet_guests()[i];
                    if (!anim.player || length(guest.position - alpine->camera().eye) > 250.0f) continue;
                    std::array<Mat4, driving_app::ActorRenderer::kMaxBones> bones{}, skin{};
                    const std::size_t count = anim.kit->skeleton->bones.size();
                    eagl_model_matrices(*anim.kit->skeleton, anim.player->pose(), std::span(bones).first(count));
                    eagl_skin_matrices(*anim.kit->skeleton, std::span<const Mat4>(bones).first(count), std::span(skin).first(count));
                    actor_renderer->draw(anim.kit->handle, std::span<const Mat4>(skin).first(count),
                                         driving_app::actor_world_matrix(guest.position, guest.yaw), vp, lodge);
                }
            }
            if (alpine->exterior()) {
                const Mat4 sled = mission->session().body_matrix();
                for (const auto& rider : riders) {
                    if (!rider.skin) continue;
                    Mat4 seat = identity();
                    std::copy(rider.seat.begin(), rider.seat.end(), seat.begin() + 12);
                    riders_renderer->draw_projected(vp, right, up, *rider.skin, rider.pose, mul(sled, seat),
                                                    0, {}, snow_lighting);
                }
            }
            for (const auto& guard : alpine->guards()) {
                if (!guard.sled || !guard.active) continue;
                const bool down = guard.health <= 0;
                Mat4 model = drone::drone_model_matrix(down ? guard.sled_wreck : guard.position, guard.yaw);
                if (down) {
                    const float c = std::cos(guard.sled_roll), s = std::sin(guard.sled_roll);
                    const Mat4 roll{c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, 0, 0.18f, 0, 1};
                    model = mul(model, roll);
                }
                if (guard.two_seat && have_crew_sled) {
                    // The turret gun turns on its post to the angle the vehicle AI holds.
                    renderer->draw(crew_sled, vp, model);
                    renderer->draw(crew_sled_gun, vp, mul(model, yaw_about(turret_pivot, -guard.turret * 6.2831853f)));
                } else {
                    renderer->draw(pursuit_sled, vp, model);
                }
            }
            for (const auto& actor : alpine->scene_actors()) {
                if (!actor.active || actor.helicopter) continue;
                auto car = scene_cars.find(actor.model);
                if (car == scene_cars.end()) {
                    // Loaded when first seen; a model that will not load is remembered as absent.
                    car = scene_cars.emplace(std::string(actor.model), SceneCar{}).first;
                    try {
                        const std::string base = "data\\car\\model\\" + std::string(actor.model);
                        const auto bytes = level->read_file(base + ".crp");
                        const CarpFile carp(bytes);
                        const auto parts = driving_app::build_vehicle_parts(carp, carp.load_elf(), true);
                        car->second.shapes = std::make_unique<SshFile>(parse_ssh(level->read_file(base + ".ssh")));
                        car->second.origin = vehicle_body_origin(carp);
                        car->second.handle = renderer->upload(driving_app::build_bound_vehicle_body(carp, parts, 0x40),
                                                              {car->second.shapes.get()});
                    } catch (const std::exception&) {
                        car->second.shapes.reset();
                    }
                }
                if (!car->second.shapes) continue;
                // The spline's pose faces along its first column; the model faces +z.
                const Mat4& p = actor.pose;
                const Vec3 forward{p[0], p[1], p[2]}, up{p[4], p[5], p[6]}, right = cross(up, forward);
                Mat4 model{right[0], right[1], right[2], 0, up[0], up[1], up[2], 0,
                           forward[0], forward[1], forward[2], 0, p[12], p[13], p[14], 1};
                const Vec3 shift = transform_point(model, car->second.origin * -1.0f);
                model[12] = shift[0], model[13] = shift[1], model[14] = shift[2];
                renderer->draw(car->second.handle, vp, model);
            }
            for (std::size_t i = 0; i < guards.size(); ++i) {
                const auto& guard = alpine->guards()[i];
                if (!guard.active) continue;
                if (guard.sled && guard.element >= 0 && actor_renderer) {
                    // The game's own rider model in its own pose, its root on the sled model's seat marker
                    // (AIC_ESNOW_POS, or AIC_EVDRI_POS and AIC_EVGUN_POS on the two-seater).
                    const driving_app::ActorLight light{{0.40f, 0.44f, 0.52f}, {0.3f, 0.8f, 0.5f}, {0.34f, 0.36f, 0.42f}};
                    const bool wrecked = guard.health <= 0;
                    const Mat4 sled = drone::drone_model_matrix(wrecked ? guard.sled_wreck : guard.position, guard.yaw);
                    for (int r = 0; r < guard.rider_count; ++r) {
                        const std::size_t slot = i * 2 + std::size_t(r);
                        if (slot >= rider_anims.size() || !rider_anims[slot].player) continue;
                        RiderAnim& anim = rider_anims[slot];
                        const auto& crew = guard.riders[std::size_t(r)];
                        const bool thrown = crew.type == 14 && wrecked;
                        const Vec3 seat = transform_point(sled, crew.type == 14 ? rider_seat : crew.type == 15 ? gunner_seat : driver_seat);
                        // The rear gunner is turned to face along the turret (SSnow::DoAiming 0x120160).
                        const bool turns = crew.type == 15 && crew.health > 0 && !wrecked;
                        const Mat4 world = thrown ? driving_app::actor_world_matrix(guard.body, guard.body_yaw)
                            : driving_app::actor_world_matrix(seat, guard.yaw - (turns ? guard.turret * 6.2831853f : 0.0f));
                        std::array<Mat4, driving_app::ActorRenderer::kMaxBones> bones{}, skin{};
                        const std::size_t count = rider_skeleton->bones.size();
                        eagl_model_matrices(*rider_skeleton, anim.player->pose(), std::span(bones).first(count));
                        // Head and gun arm turned towards the target, each about the vertical through its joint.
                        const auto turn = [&](std::string_view joint, float angle) {
                            const int root = rider_skeleton->find_bone(joint);
                            if (root < 0 || std::abs(angle) < 1e-4f) return;
                            const Mat4& at = bones[std::size_t(root)];
                            const Mat4 spin = yaw_about({at[12], at[13], at[14]}, angle);
                            for (std::size_t b = std::size_t(root); b < count; ++b) {
                                int up = int(b);
                                while (up > root) up = rider_skeleton->bones[std::size_t(up)].parent;
                                if (up == root) bones[b] = mul(spin, bones[b]);
                            }
                        };
                        turn("Neck", anim.head * anim.head_weight);
                        turn("RShoulder", anim.arm * anim.arm_weight);
                        eagl_skin_matrices(*rider_skeleton, std::span<const Mat4>(bones).first(count), std::span(skin).first(count));
                        actor_renderer->draw(rider_actor, std::span<const Mat4>(skin).first(count), world, vp, light);
                        // His machine gun on the weapon bone, let go at the death clip's DropWeapon frame
                        // (frame 1 of the shot clips, 10 or 5 of the blown-off ones). Its fall is the port's.
                        const int hand = rider_skeleton->find_bone("RWeapon");
                        if (crew.type == 14 && crew.armed && have_gun[0] && hand >= 0) {
                            Mat4 held = mul(world, bones[std::size_t(hand)]);
                            if (anim.dead) {
                                const std::string_view name = anim.player->clip() ? anim.player->clip()->name : std::string_view{};
                                const float drop = name == "S_SM_D_Explosion0" ? 10.0f : name == "S_SM_D_Explosion1" ? 5.0f : 1.0f;
                                if (!anim.dropped && anim.player->frame() >= drop) {
                                    anim.dropped = held;
                                    anim.dropped_at = alpine->clock();
                                }
                                if (anim.dropped) {
                                    const float t = alpine->clock() - anim.dropped_at;
                                    held = *anim.dropped;
                                    held[13] = std::max(guard.sled_wreck[1] + 0.06f, held[13] - 4.9f * t * t);
                                }
                            }
                            renderer->draw(soldier_guns[0], vp, held);
                        }
                    }
                    continue;
                }
                if (!guard.sled && i < soldier_anims.size() && soldier_anims[i].player && actor_renderer) {
                    // A soldier on foot in the game's own model and pose. A soldier who must die in place
                    // keeps his root where it was: the clip's travel is taken back out.
                    SoldierAnim& anim = soldier_anims[i];
                    const driving_app::ActorLight light{{0.40f, 0.44f, 0.52f}, {0.3f, 0.8f, 0.5f}, {0.34f, 0.36f, 0.42f}};
                    Mat4 world = anim.fixed ? driving_app::actor_world_matrix(anim.base, anim.base_yaw)
                                            : driving_app::actor_world_matrix(guard.position, guard.yaw);
                    if (anim.dead && anim.in_place) {
                        const Vec3 moved = actor_floor_point(world, anim.player->pose().translation[0]);
                        world[12] -= moved[0] - world[12];
                        world[14] -= moved[2] - world[14];
                    }
                    std::array<Mat4, driving_app::ActorRenderer::kMaxBones> bones{}, skin{};
                    const std::size_t count = anim.kit->skeleton->bones.size();
                    eagl_model_matrices(*anim.kit->skeleton, anim.player->pose(), std::span(bones).first(count));
                    eagl_skin_matrices(*anim.kit->skeleton, std::span<const Mat4>(bones).first(count), std::span(skin).first(count));
                    actor_renderer->draw(anim.kit->handle, std::span<const Mat4>(skin).first(count), world, vp, light);
                    // The weapon rides the right hand's weapon bone until a death clip's DropWeapon event,
                    // then falls straight to the ground. How it sits on the bone and how it falls are the port's.
                    const std::size_t gun = guard.weapon == 2 ? 1 : 0;
                    const int hand = anim.kit->skeleton->find_bone("RWeapon");
                    if (have_gun[gun] && hand >= 0) {
                        Mat4 held = mul(world, bones[std::size_t(hand)]);
                        if (anim.dead) {
                            if (!anim.dropped && anim.player->frame() >= 1.0f) {
                                anim.dropped = held;
                                anim.dropped_at = alpine->clock();
                            }
                            if (anim.dropped) {
                                const float t = alpine->clock() - anim.dropped_at;
                                held = *anim.dropped;
                                held[13] = std::max(world[13] + 0.06f, held[13] - 4.9f * t * t);
                            }
                        }
                        renderer->draw(soldier_guns[gun], vp, held);
                    }
                    continue;
                }
                const auto& pose = *guards[i];
                const bool down = guard.health <= 0;
                const Vec3 root = down ? guard.position
                    : guard.position + Vec3{0, guard.sled ? 0.94f : guard_foot_offset, 0};
                Mat4 model = drone::drone_model_matrix(root, guard.yaw);
                if (down) {
                    const float c = std::cos(guard.fall_angle), s = std::sin(guard.fall_angle);
                    const Mat4 tilt{1, 0, 0, 0, 0, c, s, 0, 0, -s, c, 0, 0, 0, 0, 1};
                    model = mul(model, tilt);
                }
                guard_renderer->draw_projected(vp, right, up, pose.skin(),
                    guard.sled && !down ? pursuit_rider : pose.palette(), model, 0, {}, snow_lighting);
            }
        }
        if (!paris_intro && !mission->island_finale())
            for (int i = 0; i < 4; ++i) renderer->draw(wheel_handles[i], vp, mission->session().wheel_matrix(i));
        for (std::size_t i = 0; i < mission->ai().size() && i < ai_handles.size(); ++i) {
            const driving_app::AiCar& a = mission->ai()[i];
            if (paris_intro) {
                const auto& actors = paris_intro->actors();
                const auto actor = std::ranges::find(actors, a.roster_slot, &driving_app::ParisIntro::Actor::roster_slot);
                if (actor != actors.end() && actor->visible && a.model >= 0) {
                    renderer->draw(ai_handles[i].body, vp, actor->pose);
                    if (mission->models()[std::size_t(a.model)].has_wheels)
                        for (int w = 0; w < 4; ++w)
                            renderer->draw(ai_handles[i].wheels[w], vp, mission->ai_wheel_matrix(i, w));
                }
                continue;
            }
            if (desc->viv == "MIS4" && a.roster_slot == 17) {
                if (const auto plane = mission->vanquish_plane_pose(); plane && a.model >= 0)
                    renderer->draw(ai_handles[i].body, vp, *plane);
                continue;
            }
            if (mission->island_finale()) {
                if (a.model >= 0)
                    if (const auto pose = mission->island_finale_actor_pose(i))
                        renderer->draw(ai_handles[i].body, vp, *pose);
                continue;
            }
            if (!a.active || a.model < 0) continue;
            if (a.driver && a.driver->role() == driving_app::AiRole::Heli) {
                if ((desc->viv == "MIS4" || desc->viv == "MIS13A") && !a.live()) continue;
                renderer->draw(ai_handles[i].body, vp, mission->heli_matrix(*a.driver));
                continue;
            }
            renderer->draw(ai_handles[i].body, vp, mission->ai_body_matrix(i));
            if (mission->models()[std::size_t(a.model)].has_wheels)
                for (int k = 0; k < 4; ++k)
                    renderer->draw(ai_handles[i].wheels[k], vp, mission->ai_wheel_matrix(i, k));
        }
        // Props the script animates: intact until their animation plays, then the pieces on their tracks.
        for (const auto& [instance, pieces] : level->render_extras().scripted_props) {
            const float frame = alpine ? alpine->prop_frame(instance) : -1.0f;
            auto& handles = scripted_props[instance];
            if (handles.empty())
                for (const auto& piece : pieces) handles.push_back(renderer->upload(piece.mesh));
            for (std::size_t k = 0; k < pieces.size(); ++k) {
                const auto& piece = pieces[k];
                if (!(frame < 0 ? piece.shown_before : piece.shown_after)) continue;
                const float f = std::clamp(frame, 0.0f, float(piece.frames.size() - 1));
                const std::size_t first = std::size_t(f), next = std::min(first + 1, piece.frames.size() - 1);
                const auto& a = piece.frames[first];
                const auto& b = piece.frames[next];
                const float t = f - float(first);
                Mat4 pose = mul(piece.placement, quat_trans_to_mat(
                    slerp(a.rotation, b.rotation, t), a.position + (b.position - a.position) * t));
                if (const Vec3 push = alpine ? alpine->prop_push(instance) : Vec3{};
                    frame >= 0 && piece.frames.size() == 1 && dot(push, push) > 0.01f) {
                    // A smashed fence: the original's physics throws the pieces. This is a plain toss along
                    // the sled's travel, spread by piece, falling until it has dropped half a metre.
                    const float seconds = frame / 15.0f;
                    const float spread = float((k * 37 + instance * 11) % 9) / 4.0f - 1.0f;
                    const Vec3 side = cross(Vec3{0, 1, 0}, push);
                    const Vec3 velocity = push * (0.45f + 0.08f * float(k % 4)) + side * (0.22f * spread) +
                                          Vec3{0, 2.6f + 0.5f * float(k % 3), 0};
                    Vec3 offset = velocity * seconds + Vec3{0, -4.9f * seconds * seconds, 0};
                    if (offset[1] < -0.5f) {
                        const float land = (velocity[1] + std::sqrt(velocity[1] * velocity[1] + 9.8f)) / 9.8f;
                        offset = velocity * land + Vec3{0, -4.9f * land * land, 0};
                    }
                    pose[12] += offset[0];
                    pose[13] += offset[1];
                    pose[14] += offset[2];
                }
                renderer->draw(handles[k], vp, pose);
            }
        }
        // The shutters are blended (their material is "texalpha=deepA") and write no depth, so they go after
        // everything that can stand behind them: the yard's cars and the soldiers.
        if (alpine && !alpine->garage_destroyed()) {
            for (std::size_t i = 0; i < garage_doors.size(); ++i)
                if (const auto slats = level->render_extras().shutters.find(driving_app::AlpineEscape::kShutters[i]);
                    slats != level->render_extras().shutters.end())
                    draw_animated_track(slats->second, garage_doors[i], alpine->shutter_frame(i), vp);
        }
        if (paris_intro && paris_intro->pursuit_tracer()) {
            const auto& tracer = *paris_intro->pursuit_tracer();
            const Vec3 beam = tracer.to - tracer.from;
            const Vec3 axis = beam * (1.0f / std::max(0.1f, length(beam)));
            const Vec3 side = cross(Vec3{0, 1, 0}, axis) * 0.05f;
            const Vec3 up = cross(axis, side);
            const Vec3 center = tracer.from + beam * 0.4f;
            const Mat4 model{side[0], side[1], side[2], 0, up[0], up[1], up[2], 0,
                             beam[0] * 0.75f, beam[1] * 0.75f, beam[2] * 0.75f, 0,
                             center[0], center[1], center[2], 1};
            renderer->draw(shot_handle, vp, model, false);
        }
        for (const driving_app::Projectile& p : mission->projectiles()) {
            if (p.life <= 0) continue;
            if (torpedo_camera && p.from_player && p.kind == driving_app::SecondaryKind::RemoteTorpedoes) continue;
            const bool has_body = renderer->draw_projectile(p, vp);
            if (desc->viv == "MIS4" && p.loft_time >= 0 && length(p.vel) > 0.001f) {
                const Vec3 axis = p.vel * (1.0f / length(p.vel));
                Vec3 right = cross(Vec3{0, 1, 0}, axis);
                if (length(right) < 0.01f) right = {1, 0, 0};
                right = right * (1.0f / length(right));
                const Vec3 up = cross(axis, right);
                const Vec3 flame = p.pos - axis * 0.94f;
                const Mat4 model{right[0] * 0.065f, right[1] * 0.065f, right[2] * 0.065f, 0,
                                 up[0] * 0.065f, up[1] * 0.065f, up[2] * 0.065f, 0,
                                 axis[0] * 0.374f, axis[1] * 0.374f, axis[2] * 0.374f, 0,
                                 flame[0], flame[1], flame[2], 1};
                renderer->draw(vanquish_missile_flame, vp, model, false);
            }
            if (has_body) continue;
            const Mat4 m = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, p.pos[0], p.pos[1], p.pos[2], 1};
            renderer->draw(shot_handle, vp, m, false);
        }
        if (!paris_intro) for (const driving_app::Pickup& p : mission->pickups()) {
            if (p.respawn > 0) continue;
            if (renderer->draw_pickup(p.kind, vp, p.pos, mission->hud().time_s)) continue;
            const Mat4 m = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, p.pos[0], p.pos[1], p.pos[2], 1};
            renderer->draw(pickup_handle, vp, m);
        }
        if (descent_mine) for (const auto& mine : mission->descent_mines()) {
            if (!mine.active || length(mine.position - c.eye) > 260.0f) continue;
            const Quat yaw{0, std::sin(mine.yaw * 0.5f), 0, std::cos(mine.yaw * 0.5f)};
            renderer->draw(*descent_mine, vp, quat_trans_to_mat(yaw, mine.position));
        }
        if (postfx) postfx->ambient_occlusion({gv.x, gl_y, gv.w, gv.h}, c.fovy, c.znear, c.zfar);
        renderer->draw_underwater_searchlights(mission->underwater_searchlights(), vp, c.eye);
        if (particles && particle_renderer) {
            Vec3 fwd = c.target - c.eye;
            const float fwd_len = length(fwd);
            if (fwd_len > 1e-6f) {
                fwd = fwd * (1.0f / fwd_len);
                Vec3 right = cross(c.up, fwd);
                if (length(right) > 1e-6f) {
                    right = right * (1.0f / length(right));
                    particle_renderer->draw(*particles, vp, c.eye, right, cross(fwd, right));
                }
            }
        }
        renderer->draw_lamp_glows(vp, c.eye, c.target, c.up);
        if (desc->viv == "MIS11") for (std::size_t i = 0; i < descent_grid_inactive.size(); ++i)
            if (mission->descent_grid_online(i))
                renderer->draw_lamp_glows(vp, c.eye, c.target, c.up, level->descent_grid_meshes()[i * 2].light_sockets);
        if (alpine && !alpine->exterior()) {
            glClear(GL_DEPTH_BUFFER_BIT);
            Mat4 mount = identity();
            mount[10] = -1;
            mount[13] = -0.46f;
            mount[14] = -1.28f;
            if (dot(c.target - c.eye, mission->session().player_forward()) > 0)
                renderer->draw(gun_mount, projection, mount, false);
            Mat4 gun = identity();
            gun[10] = -1;
            gun[13] = -1.26f;
            gun[14] = -0.82f;
            if (alpine->shot_seconds() > 0) gun[14] += 0.06f;
            renderer->draw(gun_handle, projection, gun, false);
            if (alpine->shot_seconds() > 0 && particle_renderer) {
                // RMuzzleFlash: a starburst that shrinks by a quarter each tick, a new texture and
                // quarter-turn every frame. Where it sits on the port's gun model is the port's.
                const float tick = std::max(0.0f, (0.055f - alpine->shot_seconds()) * 60.0f);
                particle_renderer->draw_flash(projection, {0, -0.08f, -1.78f}, 0.078f * std::pow(0.75f, tick),
                                              flash_variant++);
            }
        }
        if (paris_intro) {
            paris_view->draw_gunman(*paris_intro, vp);
            paris_view->draw_rifle(*paris_intro, gv.aspect);
        }
        if (mission->island_finale() && mission->island_flight() && !mission->island_finale_cinematic()) {
            // The exterior aircraft mesh includes the pilot's seat and engine.
            // Keep those behind the camera and draw the visible nose in view space.
            Mat4 nose = identity();
            nose[0] = nose[10] = -1.0f;
            nose[13] = -2.32f;
            nose[14] = -0.78f;
            renderer->draw(body_handle, projection, nose, false);
        }
        gl::set_alpha_to_coverage(false);
        if (postfx) postfx->end({gv.x, gl_y, gv.w, gv.h});
        const driving_app::DrivingHud& hud = mission->hud();
        ui.begin(w, h, false);
        ui::select_prompts(0, InputContext::Driving);
        ui::TextStyle style;
        style.font = 1;
        style.drop_shadow = true;
        if (paris_intro) {
            paris_view->draw_hud(ui, text, *paris_intro);
        } else if (paris_scene || vanquish_scene || descent_scene || mission->island_finale_cinematic() ||
                   (alpine && alpine->exterior())) {
            const float width = ui.canvas_width();
            const float bar = vanquish_scene || paris_scene ? 63.0f : 45.0f;
            ui.fill({320 - width * 0.5f, 0, width, bar}, {0, 0, 0, 0x80});
            ui.fill({320 - width * 0.5f, ui::kScreenH - bar, width, bar}, {0, 0, 0, 0x80});
            if ((vanquish_scene || paris_scene) && hud.message_timer > 0 && !hud.message.empty()) {
                style.align = ui::Align::Center;
                style.font = 2;
                style.color = 0x745E3CFF;
                text.draw(320, 411, hud.message, style);
            }
        } else if (alpine) draw_gunner_hud(*alpine, style, vp);
        else if (desc->viv == "MIS4" || desc->viv == "MIS01") draw_road_hud(hud, style, vp);
        else if (torpedo_camera) draw_torpedo_camera(hud);
        else if (desc->viv == "MIS11") draw_sub_hud(hud);
        else if (desc->viv == "MIS13A") draw_island_hud(hud, vp);
        else if (mission->island_finale()) draw_island_finale_hud(hud, vp);
        else {
            std::string top = hud.speed_text() + "   " + hud.time_text();
            if (!hud.objective.empty()) top += "   " + hud.objective;
            text.draw(16, 420, top, style);
            if (!hud.message.empty() && hud.message_timer > 0) text.draw(16, 396, hud.message, style);
        }
        if (desc->viv == "MIS11" || desc->viv == "MIS13A" || mission->island_finale()) draw_descent_radio(hud);
        if (hud.won || hud.lost) {
            ui::TextStyle big = style;
            big.scale_x = big.scale_y = 2.0f;
            big.align = ui::Align::Center;
            text.draw(320, 240, hud.banner, big);
        }
        ui.end();
        glDisable(GL_BLEND);
        glEnable(GL_DEPTH_TEST);
    }

    bool play_driving_movie(std::string_view entry_name, const std::string& shot = {}) {
        try {
            if (const auto dir = find_driving_dir(ctx.gamedir)) {
                BigArchive archive(*dir / "MISC.VIV");
                if (const auto* entry = archive.find(entry_name)) {
                    MovieScreen screen(window, ui, text, menu_audio, gamepad, ctx.gamedir);
                    return screen.play_mpc(archive.read(*entry), !mute, shot, shot.empty() ? -1 : 360);
                }
            }
            std::fprintf(stderr, "nightfire: driving movie %.*s unavailable\n", int(entry_name.size()), entry_name.data());
        } catch (const std::exception& e) {
            std::fprintf(stderr, "nightfire: driving movie %.*s: %s\n", int(entry_name.size()), entry_name.data(), e.what());
        }
        return false;
    }

    void play_alpine_outro(const std::string& shot = {}) { play_driving_movie("ntsc/eng/snow_outro.mpc", shot); }

    std::span<const driving_app::DrivingCheckpointOption> checkpoint_options() const {
        if (!car_name.empty() && car_name != desc->player_car) return {};
        return driving_app::driving_checkpoints(desc->name);
    }

    bool campaign_results_available() const {
        return (desc->viv == "MIS13C" && mission->island_finale()) || mission->alpine() || ((desc->viv == "MIS4" || desc->viv == "MIS01" || desc->viv == "MIS11") &&
                                    mission->session().car() == desc->player_car);
    }

    void add_island_stats(PlrStats& stats) const {
        const auto& hud = mission->hud();
        for (int i = 0; i < mission->island_finale_shots(); ++i) stats.log_shot_fired();
        for (int i = 0; i < mission->island_finale_hits(); ++i) stats.log_shot_hit_enemy();
        for (int i = 0; i < mission->island_finale_kills(); ++i) stats.log_kill();
        for (const auto& actor : mission->ai())
            if (actor.driver && actor.roster_slot >= 0 && !actor.driver->weapons().alive()) stats.log_kill();
        for (int i = 0; i < hud.bond_tokens; ++i) stats.log_bond();
    }

    void setup_results(Frontend& menu, bool persist) {
        const auto* id = driving_app::driving_mission_for_viv(mission->island_finale() ? "MIS13A" : desc->viv);
        PlrStats stats;
        const auto& hud = mission->hud();
        if (mission->island_finale()) {
            stats = island_completed_stats;
            add_island_stats(stats);
        } else if (const auto* alpine = mission->alpine()) {
            for (unsigned i = 0; i < alpine->shots_fired(); ++i) stats.log_shot_fired();
            for (unsigned i = 0; i < alpine->weapon_hits(); ++i) stats.log_shot_hit_enemy();
            for (const auto& guard : alpine->guards())
                if (guard.health <= 0) stats.log_kill();
            if (alpine->token_collected()) stats.log_bond();
        } else {
            if (const auto* intro = mission->paris_intro()) {
                for (int i = 0; i < intro->shots_fired(); ++i) stats.log_shot_fired();
                for (int i = 0; i < intro->targets_hit(); ++i) stats.log_shot_hit_enemy();
            } else {
                for (int i = 0; i < mission->vanquish_shots(); ++i) stats.log_shot_fired();
                for (int i = 0; i < mission->vanquish_hits(); ++i) stats.log_shot_hit_enemy();
            }
            for (const auto& actor : mission->ai())
                if (actor.driver && actor.roster_slot >= 0 && !actor.driver->weapons().alive()) stats.log_kill();
            for (int i = 0; i < hud.bond_tokens; ++i) stats.log_bond();
        }
        stats.log_health(1.0f - hud.damage01);
        const float elapsed = hud.time_s + island_completed_seconds;
        stats.set_elapsed_100ths(std::uint32_t(elapsed * 100.0f));
        // Driving scores are computed by the original DRIVING runtime.
        configure_campaign_results(menu, ctx, config, id->level_id, config.difficulty + 1, stats,
                                   std::uint64_t(elapsed), nullptr, persist);
    }

    std::optional<DriveResult> run_menu(SDL_Gamepad* gamepad, bool open_checkpoints,
                                        std::optional<std::uint32_t> page = std::nullopt) {
        const auto options = checkpoint_options();
        const bool checkpoints_available = !page && !options.empty();
        const int count = int(options.size());
        bool checkpoints_open = checkpoints_available && open_checkpoints;
        int checkpoint_row = 0;
        if (checkpoint) {
            const auto current = std::ranges::find(options, *checkpoint, &driving_app::DrivingCheckpointOption::checkpoint);
            if (current != std::end(options)) checkpoint_row = int(current - std::begin(options));
        }
        // Driving VIVs don't carry an ACTION menu script. Use the shared campaign
        // pause and failure pages from the first Exchange level.
        if (!pause_menu) {
            const auto* pause_source = ctx.files.find("07000005.bin");
            if (!pause_source) return std::nullopt;
            const auto bytes = ctx.files.read(*pause_source);
            auto menu = load_menu_from_bin(bytes);
            if (!menu.page(0x4000004b)) return std::nullopt;
            add_level_sprites(ctx.assets.sprites, bytes);
            pause_menu = std::move(menu);
        }
        if (page && !pause_menu->page(*page)) return std::nullopt;
        Frontend menu(ctx.assets, *pause_menu, &ctx.mp_data, &ctx.sp_data);
        if (desc->viv == "MIS13A" || mission->island_finale()) {
            PauseInfo info;
            for (const auto& [name, complete] : mission->island_objectives())
                info.objectives.push_back({.complete = complete, .text = std::string(name)});
            menu.set_pause_info(std::move(info));
        }
        menu.open(FrontendMode::Pause, page);
        int w, h;
        if (!page) {
            draw_frame();
            window.begin_frame(w, h);
            const GameView view = game_view(config, w, h);
            ui.capture_backdrop(view.x, h - view.y - view.h, view.w, view.h);
        }
        PadHistory hist;
        bool wait_release = true;
        while (!menu.wants_close()) {
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_EVENT_QUIT) return DriveResult{DriveExit::QuitToMenu};
                if (page || e.type != SDL_EVENT_KEY_DOWN || e.key.repeat) continue;
                if (e.key.key == SDLK_ESCAPE) {
                    if (!checkpoints_open) return std::nullopt;
                    checkpoints_open = false;
                    wait_release = true;
                } else if (e.key.key == SDLK_F6 && checkpoints_available) {
                    checkpoints_open = !checkpoints_open;
                    wait_release = true;
                }
            }
            PadState s = drive_menu_pad(gamepad);
            if (wait_release) {
                if (s.buttons == 0) wait_release = false;
                hist.push({});
            } else {
                hist.push(s);
            }
            if (checkpoints_available && hist.pressed(kPadSelect)) checkpoints_open = !checkpoints_open;
            else if (checkpoints_open) {
                if (hist.pressed(kPadUp)) checkpoint_row = (checkpoint_row + count - 1) % count;
                if (hist.pressed(kPadDown)) checkpoint_row = (checkpoint_row + 1) % count;
                if (hist.pressed(kPadCircle)) checkpoints_open = false;
                else if (hist.pressed(kPadCross))
                    return DriveResult{DriveExit::Restart, false, options[checkpoint_row].checkpoint};
            } else menu.update(hist);
            window.begin_frame(w, h);
            ui.begin(w, h);
            if (!page) ui.draw_backdrop();
            ui::select_prompts(0, InputContext::Menu);
            menu.draw(ui, text);
            if (checkpoints_open) {
                constexpr float x = (ui::kScreenW - 364.0f) * 0.5f;
                ui.fill({x, 66, 364, 316}, {14, 24, 31, 255});
                text.draw(x + 24, 106, "Debug Checkpoints", ui::TextStyle{.font = 3});
                for (int i = 0; i < count; ++i) {
                    const float y = 146.0f + i * 30.0f;
                    if (i == checkpoint_row) ui.fill({x + 15, y - 20, 334, 27}, {42, 72, 86, 255});
                    text.draw(x + 24, y, options[i].label, ui::TextStyle{.font = 2});
                }
                text.draw(x + 24, 363, "~A Launch     ~X Back", ui::TextStyle{.font = 2});
            } else if (checkpoints_available) {
                const ui::TextStyle style{.font = 2, .align = ui::Align::Center};
                constexpr std::string_view label = "F6 / ~T Debug Checkpoints";
                const float width = text.measure(label, style).width + 20;
                const float centre = ui::kScreenW * 0.5f;
                ui.fill({centre - width * 0.5f, ui::kScreenH - 39, width, 26}, {14, 24, 31, 255});
                text.draw(centre, ui::kScreenH - 20, label, style);
            }
            ui.end();
            window.swap();
            SDL_Delay(33);
        }
        const FrontendResult& r = menu.result();
        if (r.action == FrontendResult::Action::Resume) return std::nullopt;
        if (r.action == FrontendResult::Action::RestartMission) return DriveResult{DriveExit::Restart};
        // "Quit" on the pause menu goes back to the mission list.
        return DriveResult{DriveExit::MissionSelect};
    }
};

DriveSessionApp::DriveSessionApp(AppContext& ctx, Window& window, ui::Renderer& ui, ui::TextRenderer& text,
                                 const std::string& level, const std::string& car, const AppConfig& cfg, bool mute,
                                 std::optional<driving::DrivingCheckpoint> checkpoint, audio::AudioSystem* menu_audio)
    : impl_(std::make_unique<Impl>(ctx, window, ui, text, level, car, cfg, mute, checkpoint, menu_audio)) {
    ready_ = impl_->build();
}

DriveSessionApp::~DriveSessionApp() = default;

bool DriveSessionApp::advance_island_section() {
    auto& current = *impl_;
    const auto next = current.mission->next_island_section();
    if (next.empty()) return false;
    auto stage = std::make_unique<Impl>(current.ctx, current.window, current.ui, current.text,
        std::string(next), "", current.config, current.mute, std::nullopt, current.menu_audio);
    stage->island_completed_stats = current.island_completed_stats;
    current.add_island_stats(stage->island_completed_stats);
    stage->island_completed_seconds = current.island_completed_seconds + current.mission->hud().time_s;
    if (!stage->build()) return false;
    impl_ = std::move(stage);
    return true;
}

DriveResult DriveSessionApp::run_interactive() {
    while (true) {
        DriveResult result = run_interactive_stage();
        if (result.exit != DriveExit::NextIslandSection) return result;
        if (!advance_island_section()) return {DriveExit::QuitToMenu};
    }
}

DriveResult DriveSessionApp::run_interactive_stage() {
    Impl& s = *impl_;
    const auto using_mouse_look = [&] {
        const auto* intro = s.mission->paris_intro();
        return s.mission->alpine() || s.mission->island_finale() || (intro && intro->active());
    };
    const auto capture_mouse = [&](bool on) {
        SDL_SetWindowRelativeMouseMode(s.window.sdl(), on && using_mouse_look());
    };
    capture_mouse(true);
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        if (count > 0) s.gamepad = SDL_OpenGamepad(ids[0]);
        SDL_free(ids);
    }
    if (s.desc->viv == "MIS4" && (!s.checkpoint || *s.checkpoint == driving_app::DrivingCheckpoint::VanquishStart))
        s.play_driving_movie("ntsc/eng/alps_intro.mpc");
    if (s.desc->viv == "MIS11" && !s.checkpoint)
        s.play_driving_movie("ntsc/eng/island_intro2.mpc");
    if (s.desc->viv == "MIS13A" && !s.checkpoint)
        s.play_driving_movie("ntsc/eng/ja_intro.mpc");
    if (s.desc->viv == "MIS13C" && s.mission->island_finale())
        s.play_driving_movie("ntsc/eng/jc_intro.mpc");
    s.start_audio();
    bool running = true;
    DriveResult done{DriveExit::QuitToMenu};
    bool finished = false;
    bool show_failure_menu = false;
    bool shown_paris_movie = false;
    int end_frames = 0;  // banner show time once the mission is decided
    double accumulator = 0;
    Uint64 last = SDL_GetTicksNS();
    constexpr double kStep = 1.0 / driving_app::kTickHz;
    float mouse_x = 0, mouse_y = 0;
    const bool submarine = s.mission->session().kind() == driving_app::PlayerKind::Sub;
    bool start_was_down = drive_pad(s.gamepad, using_mouse_look(), submarine).held(kPadStart);
    auto pause = [&](bool checkpoints = false) {
        capture_mouse(false);
        if (s.drive_audio) s.drive_audio->set_paused(true);
        if (auto r = s.run_menu(s.gamepad, checkpoints)) {
            done = *r;
            finished = true;
        }
        if (!finished) {
            if (s.drive_audio) s.drive_audio->set_paused(false);
            capture_mouse(true);
        }
        mouse_x = mouse_y = 0;
        accumulator = 0;
        last = SDL_GetTicksNS();
    };
    while (running && !finished) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT) running = false;
            else if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE && !e.key.repeat) {
                pause();
            } else if (!s.checkpoint_options().empty() && e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_F6 && !e.key.repeat) {
                pause(true);
            } else if (using_mouse_look() && e.type == SDL_EVENT_MOUSE_MOTION && SDL_GetWindowRelativeMouseMode(s.window.sdl())) {
                mouse_x += e.motion.xrel;
                mouse_y += e.motion.yrel;
            }
        }
        if (finished || !running) break;
        const Uint64 now = SDL_GetTicksNS();
        accumulator = std::min(accumulator + double(now - last) * 1e-9, 0.25);
        last = now;
        while (accumulator >= kStep) {
            const bool gunner = using_mouse_look();
            PadState pad = drive_pad(s.gamepad, gunner, submarine);
            const bool start = pad.held(kPadStart);
            if (start && !start_was_down) {
                start_was_down = true;
                pause();
                break;
            }
            start_was_down = start;
            if (gunner) {
                pad.mouse = mouse_look_from_motion(mouse_x, mouse_y, s.config.mouse_look_sensitivity / 100.0f);
                mouse_x = mouse_y = 0;
            }
            s.tick(pad);
            const auto* paris = s.mission->paris_intro();
            if (!shown_paris_movie && paris && paris->at_handoff()) {
                shown_paris_movie = true;
                capture_mouse(false);
                if (s.drive_audio) s.drive_audio->set_paused(true);
                const bool played = s.play_driving_movie("ntsc/eng/paris2.mpc");
                if (s.drive_audio) s.drive_audio->set_paused(false);
                if (played) {
                    while (paris->at_handoff()) s.tick({});
                }
                capture_mouse(true);
                accumulator = 0;
                last = SDL_GetTicksNS();
                start_was_down = drive_pad(s.gamepad, using_mouse_look(), submarine).held(kPadStart);
                break;
            }
            if (gunner && !using_mouse_look()) capture_mouse(false);
            accumulator -= kStep;
            if (!s.mission->next_island_section().empty()) {
                done.exit = DriveExit::NextIslandSection;
                finished = true;
                break;
            }
            if (s.mission->state() != driving_app::MissionState::Running) {
                const bool campaign_won = s.campaign_results_available() && s.mission->state() == driving_app::MissionState::Won;
                if (++end_frames > (campaign_won ? 18 : 180)) {
                    done = DriveResult{DriveExit::QuitToMenu, s.mission->state() == driving_app::MissionState::Won};
                    show_failure_menu = s.mission->state() == driving_app::MissionState::Lost;
                    finished = true;
                    break;
                }
            }
        }
        if (finished) break;
        s.draw_frame();
        s.window.swap();
    }
    capture_mouse(false);
    s.drive_audio.reset();
    if (done.exit == DriveExit::NextIslandSection && s.desc->viv == "MIS13A")
        s.play_driving_movie("ntsc/eng/ja_outro.mpc");
    if (show_failure_menu) {
        if (auto r = s.run_menu(s.gamepad, false, kPageEndMission)) done = *r;
    } else if (done.won && s.campaign_results_available()) {
        Frontend menu(s.ctx.assets, s.ctx.menu, &s.ctx.mp_data, &s.ctx.sp_data);
        s.setup_results(menu, true);
        if (s.mission->alpine()) s.play_alpine_outro();
        if (s.desc->viv == "MIS13C") s.play_driving_movie("ntsc/eng/jc_outro.mpc");
        if (run_campaign_results(menu, s.window, s.ui, s.text, s.ctx, s.config, s.menu_audio, s.gamepad))
            done.exit = DriveExit::MissionSelect;
    }
    if (s.gamepad) SDL_CloseGamepad(s.gamepad);
    if (done.exit == DriveExit::Restart) {
        const auto checkpoint = done.checkpoint ? done.checkpoint : s.checkpoint;
        auto restarted = std::make_unique<Impl>(s.ctx, s.window, s.ui, s.text,
            s.level_name, s.car_name, s.config, s.mute, checkpoint, s.menu_audio);
        restarted->island_completed_stats = s.island_completed_stats;
        restarted->island_completed_seconds = s.island_completed_seconds;
        ready_ = restarted->build();
        if (ready_) impl_ = std::move(restarted);
        else done.exit = DriveExit::QuitToMenu;
    }
    return done;
}

DriveResult DriveSessionApp::run_headless(const DriveHeadless& headless) {
    std::vector<PadState> script;
    if (!headless.inputs.empty()) {
        std::ifstream f(headless.inputs);
        if (!f) throw std::runtime_error("cannot open " + headless.inputs);
        std::stringstream ss;
        ss << f.rdbuf();
        script = driving_app::parse_input_script(ss.str());
    }
    for (long t = 0; t < headless.frames; ++t) {
        PadState pad;
        if (std::size_t(t) < script.size()) pad = script[std::size_t(t)];
        else pad.buttons |= kPadCross;  // straight gas
        impl_->tick(pad);
        if (!impl_->mission->next_island_section().empty() && !advance_island_section()) break;
    }
    Impl& s = *impl_;
    const driving_app::DrivingHud& hud = s.mission->hud();
    const Vec3 p = s.mission->session().player_position();
    std::printf("drive %s: %ld ticks, pos %.1f,%.1f,%.1f %s banner '%s'\n", s.level_name.c_str(), headless.frames, p[0],
                p[1], p[2], hud.speed_text().c_str(), hud.banner.c_str());
    if (const auto* alpine = s.mission->alpine())
        std::printf("JL-7 %d rounds, lock %s, opening checkpoint %s\n", alpine->ammo(),
                    alpine->locked() ? "yes" : "no", alpine->checkpoint() ? "yes" : "no");
    if (!headless.shot.empty()) {
        s.draw_frame();
        const bool ok = s.window.save_bmp(headless.shot);
        std::printf("shot -> %s\n", ok ? headless.shot.c_str() : SDL_GetError());
        if (!ok) throw std::runtime_error("cannot write shot");
        if (s.mission->state() == driving_app::MissionState::Won && s.campaign_results_available()) {
            const auto prefix = std::filesystem::path(headless.shot).replace_extension().string();
            Frontend menu(s.ctx.assets, s.ctx.menu, &s.ctx.mp_data, &s.ctx.sp_data);
            s.setup_results(menu, false);
            if (s.mission->alpine()) s.play_alpine_outro(prefix + "_outro.bmp");
            draw_campaign_results(menu, s.window, s.ui, s.text, prefix + "_results.bmp");
        }
    }
    return DriveResult{DriveExit::QuitToMenu, s.mission->state() == driving_app::MissionState::Won};
}

}  // namespace nf::app
