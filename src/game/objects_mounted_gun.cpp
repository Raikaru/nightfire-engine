#include "game/objects.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include "game/actions.hpp"
#include "game/player_basis.hpp"
#include "game/weapons.hpp"
#include "game/world.hpp"

namespace nf {
namespace {

constexpr int kMountedLaser = 103;
constexpr int kFireAction = 9;
constexpr std::uint32_t kLaserBarrel = 0x02000b50;
constexpr float kGunHeatLimit = 200.0f;
constexpr Vec3 kLaserMuzzle{0, 0, 1.71f}; // TurretGuns[11].

Mat4 gun_pose(const Mat4& base, float yaw, float pitch) {
    const float sn = std::sin(yaw), cs = std::cos(yaw);
    const float sp = std::sin(pitch), cp = std::cos(pitch);
    return mul(base, {cs, 0, -sn, 0, -sn * sp, cp, -cs * sp, 0, sn * cp, sp, cs * cp, 0, 0, 0, 0, 1});
}

}  // namespace

void SpObjects::add_mounted_gun(std::size_t placement, std::uint16_t weapon) {
    if (weapon != kMountedLaser) return;
    const auto& p = level_.placements()[placement];
    const auto& models = level_.chunks()[p.chunk].chunk.models;
    const auto barrel = std::find_if(models.begin(), models.end(), [](const Model& model) {
        return std::uint32_t(model.hash) == kLaserBarrel;
    });
    if (barrel == models.end()) return;
    mounted_guns_.push_back({placement, std::size_t(barrel - models.begin()), p.transform, p.transform});
}

bool SpObjects::request_mounted_gun(const Vec3& center, const Vec3& actor_pos, float radius) {
    float closest = 2.0f * 2.0f;
    for (std::size_t i = 0; i < mounted_guns_.size(); ++i) {
        const auto& gun = mounted_guns_[i];
        const Vec3 origin{gun.base[12], gun.base[13], gun.base[14]};
        const float distance = dot(actor_pos - origin, actor_pos - origin);
        if (distance >= closest) continue;
        Vec3 lo, hi, nearest;
        object_bounds(gun.placement, lo, hi);
        for (int axis = 0; axis < 3; ++axis) nearest[axis] = std::clamp(center[axis], lo[axis], hi[axis]);
        if (dot(center - nearest, center - nearest) > radius * radius) continue;
        requested_mounted_gun_ = i;
        closest = distance;
    }
    return requested_mounted_gun_.has_value();
}

std::optional<SpObjects::MountedGunView> SpObjects::mounted_gun_view() const {
    if (!mounted_gun_) return std::nullopt;
    const auto& gun = mounted_guns_[*mounted_gun_];
    const float yaw = std::atan2(gun.base[8], gun.base[10]) + gun.yaw;
    // Retail GunImp keeps Bond level a little behind the swivel, even while
    // the barrel pitches down. His standard eye height is added to that seat.
    const Vec3 eye{gun.base[12] - std::sin(yaw) * 1.078f, gun.base[13] + .70f,
                   gun.base[14] - std::cos(yaw) * 1.078f};
    return MountedGunView{eye, yaw, gun.pitch, gun.heat / kGunHeatLimit};
}

void SpObjects::update_mounted_gun(World& world, WeaponSystem& weapons, FrameTiming timing, bool allowed) {
    if (mounted_guns_.empty()) return;
    Player* bond = world.player(0);
    const auto& input = world.input(0);
    const auto request = std::exchange(requested_mounted_gun_, std::nullopt);
    for (auto& gun : mounted_guns_) {
        gun.heat = std::max(0.0f, gun.heat - timing.mul());
        gun.cooldown = std::max(0.0f, gun.cooldown - timing.mul());
        if (gun.heat == 0.0f) gun.overheated = false;
    }
    const bool seated = bond && bond->vehicle().kind == VehicleKind::Gun;
    if (mounted_gun_ && (!seated || !bond->alive() || !allowed || input.pressed(kActUse))) {
        if (seated) {
            const auto view = *mounted_gun_view();
            bond->yaw = view.yaw;
            bond->pitch = view.pitch / (std::numbers::pi_v<float> * .5f);
            bond->leave_vehicle();
        }
        mounted_gun_.reset();
    } else if (request && allowed && bond && bond->alive() && bond->substate == SubState::Walk) {
        mounted_gun_ = request;
        bond->board_vehicle(VehicleKind::Gun, std::uint32_t(mounted_guns_[*request].placement));
    } else if (mounted_gun_) {
        auto& gun = mounted_guns_[*mounted_gun_];
        const auto mouse = input.mouse_look();
        const float step = .015f * timing.mul();
        gun.yaw = std::remainder(gun.yaw + mouse.yaw - step * input.actionf(kActLookX), 2 * std::numbers::pi_v<float>);
        gun.pitch = std::clamp(gun.pitch + mouse.pitch + step * input.actionf(kActLookY),
                               -.78539816f, 1.57079633f);
        gun.pose = gun_pose(gun.base, gun.yaw, gun.pitch);
        const auto view = *mounted_gun_view();
        bond->pos = bond->settled_pos = view.eye - Vec3{0, .70f, 0};
        if (input.held(kFireAction) && !gun.overheated && gun.cooldown == 0.0f) {
            gun.cooldown = 1.0f; // TurretGuns[11].
            gun.heat = std::min(kGunHeatLimit, gun.heat + 2.0f);
            gun.overheated = gun.heat == kGunHeatLimit;
            const Vec3 target = view.eye + Vec3{gun.pose[8], gun.pose[9], gun.pose[10]} *
                                            weapons.table().weapon(kMountedLaser).range;
            weapons.fire_mounted_laser(world, 0, transform_point(gun.pose, kLaserMuzzle), target);
        }
    }
    for (const auto& gun : mounted_guns_) draws_.push_back({gun.placement, gun.pose, false, gun.barrel});
}

}  // namespace nf
