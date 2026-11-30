#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "assets/reader.hpp"

namespace nf {

// Block ids from parsemap_handle_block_id. Block header: u32 (id << 24 | size_including_header).
enum class BlockId : std::uint8_t {
    DictXyz = 0x00,
    DictUv = 0x01,
    DictRgba = 0x02,
    DictComlist = 0x03,
    EntityParams = 0x04,
    AiPath = 0x05,
    MapHeader = 0x0E,
    PaletteHeader = 0x0F,
    TextureHeader = 0x10,
    PaletteDataPc = 0x11,
    PaletteDataPsx = 0x12,
    TextureDataPc = 0x16,   // 0x15 also routes to texture_data_pc
    TextureDataGameCube = 0x17,
    TextureDataXbox = 0x18,
    PathData = 0x19,
    MapDataStatic = 0x1A,
    MemoryDiscard = 0x1C,
    End = 0x1D,
    DictNorm = 0x20,
    PortalData = 0x21,
    CollData = 0x22,
    Unknown24 = 0x24,
    Datums = 0x25,
    AmbientRadiators = 0x26,
    Lod = 0x27,
    MapSounds = 0x28,
    TextureDataPcDx = 0x29,
    MorphData = 0x2B,
    HashList = 0x2C,
    Ps2Gfx = 0x2D,
    CollDataNew = 0x2E,
    Particles = 0x30,
};

struct Block {
    std::uint8_t id;
    std::size_t offset;  // of the block header within the chunk file
    Bytes data;          // whole block including its 4-byte header
};

// Walk a parsemap chunk file. Version 1 files carry an offset table (u32 per block, relative to
// file+4) right after the version word; version 0 files are a plain block stream. Stops at End.
std::vector<Block> walk_blocks(Bytes file);

// Texture: texture_header entry (12 bytes: u8 flags (bit0 = 256-colour CLUT), u8 ?, u16 w-1, u16 h-1,
// u8 frame count, u8 frames per second, u32 -1) as consumed by psiCreateMapTextures / CacheTexture
// + palette_data_psx (16 or 256 RGBA entries, alpha 0x80 = opaque, 256-entry CLUTs in PS2 CSM1 order)
// + texture_data_pc (4bpp low-nibble-first or 8bpp indices, linear, `frames` images back to back).
struct Texture {
    std::uint16_t flags;             // header bytes 0..1
    std::uint32_t width, height;
    std::uint32_t frames;            // animation frames (1 = static)
    std::uint32_t frame_ticks;       // 60 Hz ticks each frame is shown: 60 / fps (CacheTexture)
    std::vector<std::uint32_t> rgba; // decoded, R in low byte; frames * width * height texels, frame 0 first

    // Frame shown at `tick` (60 Hz counter, dword_2A37A0): tick / frame_ticks % frames.
    std::uint32_t frame_at(std::uint64_t tick) const { return std::uint32_t(tick / frame_ticks % frames); }
    const std::uint32_t* frame_pixels(std::uint32_t frame) const {
        return rgba.data() + std::size_t(frame) * width * height;
    }
};

// celglist+0x44 flag bits as tested by View_AddCels / View_AddObjects / View_DrawSky.
enum ModelFlag : std::uint32_t {
    kModelAlphaList = 0x1,     // drawn in the sorted alpha-object pass (psiSetUpColourBlend(1)), back to front
    kModelSkyFollowsEye = 0x2, // sky: origin is the camera position instead of the placement position
    kModelCameraRotation = 0x8,// sky: uses the camera rotation instead of the placement euler angles
    kModelHidden = 0x10,       // not added to the world lists (sky objects, particle/emitter carriers)
    kModelWeaponLayer = 0x2000,// drawn last, after the Z buffer is cleared
};

// Model = entity_params block paired with the PS2_GFX block that precedes it (celglist_tag), and the
// optional coll_data_new block that precedes the PS2_GFX (hung off celglist+8).
struct Model {
    std::string name;
    std::int32_t hash;               // -1 = not registered in the global hashtable
    std::array<float, 9> params;     // bounding sphere (x,y,z,r) + bbox min/max (partial); see docs
    std::uint32_t flags;             // celglist+0x44: draw flags, see ModelFlag
    Bytes gfx;                       // PS2_GFX block (may be a 0x20-byte stub with no geometry)
    Bytes collision;                 // coll_data_new block, empty if the model has none
    std::int32_t linked_lod = -1;     // block 0x27: model index, also used as a destroyed variant
};

// StaticInstance::flags low 16 bits: 0x8000 = world cel (built by parsemap_block_map_data_static);
// otherwise the object class dispatched by parsemap_create_dynamic_objects.
constexpr std::uint32_t kClassSky = 0x2A;  // View_AddSkyObj; params 0 slot, 1 flash, 2/3 timers, 4 layer
constexpr std::uint32_t kClassWire = 0x3E; // Wire_Create
constexpr std::uint32_t kClassDestroyable = 0xE1;  // Destroy_Create
// Object classes (parsemap_create_dynamic_objects) whose Create handlers build gameplay, trigger,
// volume, light or weather state and never attach the placement's marker mesh to a draw list, so the
// static world pass must not draw them. Visible classes (doors 0xDB, trees 0xF3, pickups 0xF0, coronas
// 0xFC, lamps/RB 0xD8, glass, vehicles, ...) are NOT in this set. Spawns (0x24/0x2D) carry a green
// editor box mesh that otherwise renders as a neon slab at every spawn.
inline bool is_non_drawable_class(std::uint32_t cls) {
    switch (cls) {
        case 0x0F:  // oDrone (Drone_Create): NPCs draw via the character renderer
        case 0x21:  // RIPPLE_GEN (Ripples_Create): water-ripple effect state
        case 0x24:  // Player1 (Player_AddNewStartPos, SP spawn marker)
        case 0x25:  // MP spawn (MP_RegisterSpawnPoint)
        case 0x26:  // MP object (MP_RegisterMPObject)
        case 0x2B:  // Leaf_emmit (LeafGen_Create): falling-leaf emitter
        case 0x2D:  // PlayerStart (Player_AddNewStartPos, SP spawn marker)
        case 0x32:  // RainBox (RainBox_Create): rain/snow volume, not geometry
        case 0x33:  // Message (Hint_Create): hint trigger
        case 0x41:  // InverterTrigger_Create: logic, no drawable
        case 0x4E:  // oLightPoint (Light_Create): light position marker
        case 0xD9:  // Script Player Wedge (SP_CreateScriptPlayer): invisible
        case 0xDC:  // Trigger_Create: trigger volume
        case 0xDF:  // Rain/SNOW_gen (Env_Create): weather generator
        case 0xE5:  // Cover corner node (Drone_CoverCornerNode)
        case 0xE6:  // Cover low node (Drone_CoverLowNode)
        case 0xE7:  // ThirdCam_Create: camera marker
        case 0xE9:  // Drone_AIPoint: AI marker
        case 0xEA:  // Trigger_TouchOnce: trigger volume
        case 0xEB:  // Trigger_Touch: trigger volume
        case 0xEC:  // Trigger_MultiplexIn: logic
        case 0xED:  // Trigger_MultiplexSIn: logic
        case 0xEE:  // MultiplexOut: logic
        case 0xEF:  // Trigger_MultiplexOrIn: logic
        case 0xF1:  // DroneSpawner_Create: AI spawner
        case 0xF2:  // Emitter_CreatePlist: particle emitter (drawn by the weather/emitter pass)
        case 0xF4:  // Trigger_MoviePlayer: movie volume
        case 0xF8:  // Drone_AIVolume_Create: AI volume
        case 0xF9:  // SoundTrigger_Create: sound volume
        case 0xFA:  // ThirdIcon_Create: icon marker
        case 0xFB:  // MusicTrigger_Create: music volume
        case 0xFD:  // CamSubject_Create: camera marker
            return true;
        default: return false;
    }
}

// map_data_static record (0x4C bytes + n * 8 params).
struct StaticInstance {
    std::uint16_t model_index;       // into this file's models when hash == -1
    std::int32_t hash;               // otherwise: model registered by another chunk file
    std::uint32_t flags;
    std::array<float, 3> position;
    std::array<float, 3> euler;      // radians
    std::array<float, 4> quat;       // x, y, z, w
    std::array<float, 3> scale;
    std::vector<std::pair<std::int32_t, std::uint32_t>> params;

    std::uint32_t object_class() const { return flags & 0xFFFF; }
    // Value of parameter `key` (params are stored in key order 0..n-1), `fallback` if absent.
    std::uint32_t param(std::int32_t key, std::uint32_t fallback = 0) const {
        for (const auto& [k, v] : params)
            if (k == key) return v;
        return fallback;
    }
};

struct MapChunk {
    std::uint32_t version = 0;
    std::vector<Block> blocks;
    std::vector<Texture> textures;
    std::vector<Model> models;
    std::vector<StaticInstance> statics;
};

MapChunk parse_map_chunk(Bytes file);

}  // namespace nf
