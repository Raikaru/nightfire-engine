#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "assets/anim.hpp"       // Quat, slerp, quat_trans_to_mat
#include "assets/carp_file.hpp"  // ElfImage
#include "assets/reader.hpp"
#include "core/math.hpp"

namespace nf {

// Character animation of the driving game (EA "EAGLAnim", DRIVING.ELF): skeletons
// `data\actors\skeleton\<n>skel.o` and animation banks `data\actors\anims\<bank>.dat` + `.rel` inside
// DRIVING/MIS*.VIV. Nothing here is shared with the on-foot format of anim.hpp except the math types.
//
// Conventions
//   - Units: the rig is authored in decimetres (ActCharacter::GetBaseScaleFactor = 0.1). Every translation
//     this module hands out (bind, animated, inverse bind) is already multiplied by 0.1, i.e. metres at
//     character scale 100 %. Rotations and the 3x3 part of matrices are unchanged.
//   - Axes: the file's own (Y up); nothing is mirrored or re-based.
//   - Quaternions: nf::Quat, stored x, y, z, w as in the file. They are used with quat_trans_to_mat and
//     column vectors (v' = M v), the same reading as the on-foot code.
//   - Matrices: nf::Mat4, column-major, column vectors, translation in elements 12..14. The file's row-major
//     row-vector matrices have the same memory layout and are copied element for element.
//   - Frames: clips are sampled in frames; the game plays every clip at 20 frames per second.

// Joins the two halves of a split ELF relocatable (`.dat` = ELF header + .data, `.rel` = the rest) and parses
// it into the ElfImage the CARP reader produces. `rel` may be empty for a whole object file (`.o`).
ElfImage eagl_load_elf(Bytes dat, Bytes rel = {});

struct EaglBone {
    std::string name;            // from the `__Bone:::Root.<name>` symbol; empty if the symbol is missing
    int parent = -1;             // -1 = root; a parent always precedes its children
    int mirror = -1;             // left/right partner bone (itself for centre bones)
    Quat bind_rotation;          // local
    Vec3 bind_translation{};     // local, metres
    Vec3 scale{1, 1, 1};         // applied by eagl_model_matrices, never animated in MIS3
    Mat4 inverse_bind = identity();  // model space -> bone space, translation in metres
};

struct EaglSkeleton {
    std::uint32_t checksum = 0;  // low 16 bits = EaglClip::target_checksum of the clips made for this rig
    std::vector<EaglBone> bones;

    int find_bone(std::string_view name) const;  // -1 if absent
    // `file` is a whole `<n>skel.o`.
    static EaglSkeleton load(Bytes file);
};

// Marker on a clip's time line, from the `E_<name>` track paired with the `S_<name>` clip.
struct EaglEvent {
    std::string name;   // the ELF symbol, e.g. "event.Character_WeaponEvents_Fire"
    float frame = 0;
    float value = 0;    // the event's `..._<x>Value` parameter record (1.0 everywhere in MIS3), 0 if it has none
};

// Rotation keys of several bones sharing one key list (KeyQuatChan 13, DeltaQuatChan 11).
struct EaglQuatChannel {
    std::vector<std::uint16_t> bones;
    std::vector<std::uint16_t> key_frames;  // frame of each key, first is 0; empty = one key per frame
    std::uint32_t key_count = 0;
    std::vector<Quat> values;               // key_count rows of bones.size() quaternions
};

struct EaglFloatTarget {
    std::uint16_t bone = 0;
    std::uint8_t axis = 0;   // 0..2 = translation x, y, z
};

// Translation component keys (DeltaF3 20 expands to three targets per entry, DeltaF1 21 to one).
struct EaglFloatChannel {
    std::vector<EaglFloatTarget> targets;
    std::vector<std::uint16_t> key_frames;  // as EaglQuatChannel
    std::uint32_t key_count = 0;
    std::vector<float> values;              // key_count rows of targets.size() floats, metres
};

struct EaglConstant {
    EaglFloatTarget target;
    float value = 0;   // metres
};

struct EaglClip {
    std::string name;                    // "S_..."
    std::uint16_t frames = 0;            // the clip runs from frame 0 to frames - 1
    std::uint16_t target_checksum = 0;   // low 16 bits of the skeleton checksum it was made for
    std::uint8_t fps_attribute = 0;      // attribute 1 (16 / 19 / 20); the game's poser ignores it and plays at 20
    std::vector<EaglEvent> events;       // sorted by frame
    std::vector<EaglQuatChannel> quat_channels;
    std::vector<EaglFloatChannel> float_channels;
    std::vector<EaglConstant> constants; // translation components held for the whole clip
    std::uint32_t skipped_dofs = 0;      // float tracks aimed at something other than a translation (none in MIS3)
};

struct EaglBank {
    std::string name;             // from `__AnimationBank:::<name>`
    std::vector<EaglClip> clips;  // index = the game's animation number (position among the `S_` names)

    const EaglClip* find(std::string_view clip_name) const;
    // The two archive members of a bank. Every clip is decoded here.
    static EaglBank load(Bytes dat, Bytes rel);
};

// Local transform of every bone of one skeleton.
struct EaglPose {
    const EaglSkeleton* skeleton = nullptr;
    std::vector<Quat> rotation;
    std::vector<Vec3> translation;   // metres

    EaglPose() = default;
    explicit EaglPose(const EaglSkeleton& s) { bind(s); }
    void bind(const EaglSkeleton& s);  // attach to a skeleton and set its bind pose (allocates)
    void set_bind_pose();              // back to the bind pose of the attached skeleton (no allocation)
};

// Pose of `clip` at `frame` (clamped to [0, frames - 1]). `out` must be attached to a skeleton: it is first
// reset to that skeleton's bind pose, then every channel of the clip overwrites what it drives; rotations slerp
// and translations interpolate linearly between the two keys around `frame`. Channels aimed at bones the
// skeleton does not have are ignored. Does not allocate.
void sample(const EaglClip& clip, float frame, EaglPose& out);

// out = a toward b by t (slerp / lerp). `out` may be `a` or `b`. All three must have the same bone count.
void eagl_blend(const EaglPose& a, const EaglPose& b, float t, EaglPose& out);

// Model-space matrix of each bone: model[i] = model[parent] x T(translation) x R(rotation) x S(bone scale),
// so a bone's scale is inherited by its children. `out` needs skeleton.bones.size() elements. This is the
// reading under which bind model matrix x inverse bind is the identity (checked by `nfeagl check`; scale is
// 1 except on the toes of the human rigs and the Weapon bone of skeleton 7).
void eagl_model_matrices(const EaglSkeleton& skeleton, const EaglPose& pose, std::span<Mat4> out);
// Skinning matrices: model[i] x inverse_bind[i] (identity in the bind pose). `out` may not alias `model`.
void eagl_skin_matrices(const EaglSkeleton& skeleton, std::span<const Mat4> model, std::span<Mat4> out);

// Plays clips the way ActPoser does: 20 frames per second whatever the clip's attribute says, interpolated,
// stopping on the last frame (or wrapping when asked to loop), with an optional cross-fade from the pose shown
// when the new clip started. Clips must outlive the player's use of them. No allocation after construction.
class EaglPlayer {
public:
    static constexpr float kFramesPerSecond = 20.0f;
    static constexpr float kCrossFadeSeconds = 0.25f;  // SetNewCrossFadeAnimation's argument: 5 frames
    using EventFn = std::function<void(const EaglEvent&)>;

    explicit EaglPlayer(const EaglSkeleton& skeleton);

    // Hard cut to frame 0 of `clip` (SetNewAnimation).
    void play(const EaglClip& clip, bool loop = false);
    // Start `clip` at frame 0 and blend from the current pose (frozen) over `seconds`.
    void cross_fade(const EaglClip& clip, bool loop = false, float seconds = kCrossFadeSeconds);
    // Advance by dt seconds and update pose(). Events whose frame has been reached are reported once each,
    // in order (an event on frame 0 on the first call after the clip started; again on every loop).
    void advance(float dt, const EventFn& on_event = {});

    void set_time_scale(float s) { time_scale_ = s; }
    const EaglPose& pose() const { return pose_; }
    const EaglClip* clip() const { return clip_; }
    float frame() const { return frame_; }
    float time() const { return frame_ / kFramesPerSecond; }  // seconds into the clip
    bool looping() const { return loop_; }
    bool finished() const { return finished_; }  // a non-looping clip has reached its last frame
    bool fading() const { return fade_left_ > 0; }

private:
    void start(const EaglClip& clip, bool loop, float fade);
    void evaluate();
    void fire(float up_to, const EventFn& on_event);

    const EaglClip* clip_ = nullptr;
    EaglPose pose_, from_, target_;
    float frame_ = 0, time_scale_ = 1;
    float fade_left_ = 0, fade_total_ = 0;
    std::size_t next_event_ = 0;
    bool loop_ = false, finished_ = false;
};

}  // namespace nf
