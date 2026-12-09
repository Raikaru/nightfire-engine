#include "game/mission.hpp"

#include "assets/character.hpp"
#include "game/drone.hpp"
#include "game/ronin_visuals.hpp"
#include "game/weapons.hpp"

#include <algorithm>
#include <cmath>

namespace nf {
namespace {

constexpr int kRoninGadget = 82;
constexpr int kRoninBullet = 96;
constexpr int kRoninShot = 0x10a;
constexpr float kAnimationFrames = 100.0f;
constexpr float kRealignFrames = 72.0f;
constexpr float kSightRangeSquared = 2500.0f;

Vec3 position(const Mat4& pose) { return {pose[12], pose[13], pose[14]}; }
Vec3 facing(const Mat4& pose) { return normalised(Vec3{pose[8], 0, pose[10]}); }
Mat4 case_pose(const Vec3& base, float sine, float cosine) {
    return {cosine, 0, -sine, 0, 0, 1, 0, 0, sine, 0, cosine, 0, base[0], base[1], base[2], 1};
}

bool clear_sentry_ray(const World& world, const Vec3& from, const Vec3& to, std::size_t self = SIZE_MAX) {
    for (const auto* collision : {&world.collision(), world.objects().scenery(), world.objects().moving_meshes()}) {
        if (!collision) continue;
        const auto hit = collision->ray(from, to, pick::kIgnoreGhost);
        if (hit && hit->placement != self) return false;
    }
    return true;
}

}  // namespace

std::optional<std::size_t> MissionSystem::find_ronin_to_fold(const Vec3& center, float radius,
                                                            const Vec3& actor_pos) const {
    if (state_ != State::Playing) return std::nullopt;
    std::optional<std::size_t> nearest;
    float best = radius * radius;
    for (std::size_t i = 0; i < ronins_.size(); ++i) {
        const auto& gun = ronins_[i];
        if (gun.state != RoninGun::State::Active) continue;
        const Vec3 base = position(gun.pose);
        const Vec3 approach = actor_pos - base;
        if (std::hypot(approach[0], approach[2]) > 1.6f || std::abs(approach[1]) > 1.4f) continue;
        const Vec3 delta = center - (base + Vec3{0, .26f, 0});
        const float distance = dot(delta, delta);
        if (distance >= best) continue;
        best = distance;
        nearest = i;
    }
    return nearest;
}

bool MissionSystem::can_fold_ronin(const Vec3& center, float radius, const Vec3& actor_pos) const {
    return find_ronin_to_fold(center, radius, actor_pos).has_value();
}

bool MissionSystem::activate_at(const Vec3& center, float radius, const Vec3& actor_pos) {
    if (const auto device = find_ronin_to_fold(center, radius, actor_pos)) {
        auto& gun = ronins_[*device];
        gun.state = RoninGun::State::Realigning;
        gun.frames = kRealignFrames;
        gun.flash = 0;
        return true;
    }
    return objects_->activate_at(center, radius, actor_pos);
}

void MissionSystem::update_ronins(World& world, const WeaponEvents& events, float frames) {
    if (level_id_ != 0x07000012 || !character_bank_ || !level_.map()) return;
    if (!ronin_visuals_) {
        ronin_visuals_ = std::make_unique<RoninVisuals>(level_, *character_bank_);
        const auto& statics = level_.map()->chunk.statics;
        const auto& placements = level_.placements();
        for (std::size_t i = 0; i < placements.size(); ++i) {
            const auto& placed = placements[i];
            const auto& entry = statics.at(placed.instance);
            if (entry.object_class() != 0x27 || entry.param(0) != 0) continue;  // GT floor case
            const Vec3 axis = facing(placed.transform);
            ronins_.push_back(RoninGun{.pose = case_pose(position(placed.transform), axis[0], axis[2]),
                                       .authored_placement = i, .collision_handle = i});
        }
    }
    if (!ronin_visuals_->ready()) return;

    Player* bond = world.player(0);
    const bool playing = state_ == State::Playing && bond && bond->alive() && bond->enabled();
    using State = RoninGun::State;
    const auto hull = character_bank_->find_model(0x02000359);  // SuitCase-Frame
    const auto cue = [&](int id, const Vec3& point, bool positional) {
        sounds_.push_back({{std::uint32_t(id), point, positional}});
    };
    if (playing && bond->jump_state == 0 &&
        std::find(events.ronin_deploys.begin(), events.ronin_deploys.end(), 0) != events.ronin_deploys.end()) {
        const float s = std::sin(bond->yaw), c = std::cos(bond->yaw);
        const Vec3 feet = bond->pos - Vec3{0, bond->stand_height, 0};
        const Vec3 place = feet + Vec3{s, 0, c};
        const auto floor = world.collision().ray(place + Vec3{0, .48f, 0}, place - Vec3{0, .48f, 0},
                                                 pick::kIgnoreGhost | pick::kIgnoreMaterial10);
        if (floor && floor->normal[1] > .7f) {
            const Vec3 base = floor->point + Vec3{0, .39f, 0};
            const bool occupied = std::any_of(ronins_.begin(), ronins_.end(), [&](const RoninGun& gun) {
                return gun.state != State::Collected && length(position(gun.pose) - base) < .9f;
            });
            const bool reachable = clear_sentry_ray(world, feet + Vec3{0, .39f, 0}, base);
            if (!occupied && reachable && weapons_.spend_ronin(0)) {
                // Virtual collision IDs live at the opposite end from map and script placement IDs.
                ronins_.push_back(RoninGun{.pose = case_pose(base, s, c), .collision_handle = SIZE_MAX - 1 - ronins_.size(),
                                           .owner = 0, .state = State::Deploying});
                cue(0x44f, base, true);
            }
        }
    }

    for (auto& gun : ronins_) {
        if (gun.authored_placement) objects_->hide_placement(*gun.authored_placement);
        if (gun.state == State::Collected) continue;
        const Vec3 base = position(gun.pose);
        if (!gun.collision_ready && hull && hull->chunk < level_.chunks().size() &&
            level_.chunks()[hull->chunk].entry.hash == character_bank_->chunks()[hull->chunk].entry.hash) {
            moving_geometry_->add_model(level_, gun.collision_handle, hull->chunk, hull->model, gun.pose);
            gun.collision_ready = true;
        }
        const Vec3 forward = facing(gun.pose);
        const Vec3 right{forward[2], 0, -forward[0]};
        float openness = 1.0f;
        if (playing && gun.collision_ready && gun.state != State::Folded && gun.state != State::Dead) {
            // GT_Update 0x18052c: damage taken by the gun's parts comes off its 100 health. Below
            // zero, or out of its 200 rounds, it goes to state 6 for good: in single player the
            // wreck just stays. [Not ported: the smoke it gives off for ten seconds, and the two
            // weapons (ids 74 and 76) that scramble it for three seconds instead.]
            for (const ImpactEvent& impact : events.impacts) {
                if (impact.on_body || impact.placement != gun.collision_handle || impact.weapon < 0 ||
                    impact.weapon >= WeaponTable::kWeaponCount) continue;
                gun.health -= weapons_.table().weapon(impact.weapon).damage;
            }
            if (gun.health < 0 || gun.shots_left == 0) {
                gun.state = State::Dead;
                gun.flash = 0;
            }
        }
        if (playing) {
            switch (gun.state) {
            case State::Deploying:
                gun.frames += frames;
                openness = std::min(1.0f, gun.frames / kAnimationFrames);
                if (openness >= 1) gun.state = State::Active;
                break;
            case State::Active: {
                // GT_Update state 4 (0x1809dc) and GT_Track (0x17f9c8).
                gun.flash = std::max(0.0f, gun.flash - frames);
                const Vec3 muzzle = ronin_visuals_->muzzle(gun.pose, gun.yaw, gun.pitch);
                // The nearest candidate within 50 that is in front of the case and has a clear line
                // from the muzzle. [Not ported: a placed gun also considers NPCs and helicopters,
                // filtered by flags that were not identified; here it only looks for Bond. The
                // original looks at the target's +48 point and tests sight to its +128 point; one
                // point just under the eye stands in for both.]
                std::optional<Vec3> target;
                float best_distance = kSightRangeSquared;
                const auto consider = [&](const Vec3& point) {
                    const Vec3 delta = point - base;
                    const float distance = dot(delta, delta);
                    if (distance >= best_distance || dot(normalised(delta), forward) < .01f ||
                        !clear_sentry_ray(world, muzzle, point, gun.collision_handle)) return;
                    target = point;
                    best_distance = distance;
                };
                if (gun.owner < 0) {
                    consider(bond->eye() - Vec3{0, .26f, 0});
                } else if (sp_) {
                    for (const auto* guard : sp_->sp_drones()) {
                        if (guard && guard->side == drone::kSideEnemy && guard->alive() && !guard->hidden && !guard->ghost)
                            consider(guard->pos);
                    }
                }
                // With no target the gun stays as it points and the fire timer keeps its value.
                if (!target) break;
                music(2, 1);
                // The aim closes four times the frame time of the remaining angle each update
                // (Quat_Slerp_Acc with dt * 4): quick at first, never quite there on a moving target.
                // [The original slerps the whole orientation; yaw and pitch are eased separately here.]
                const Vec3 delta = *target - muzzle;
                const float yaw = std::atan2(dot(delta, right), dot(delta, forward));
                const float pitch = std::atan2(delta[1], std::hypot(delta[0], delta[2]));
                const float ease = 1.0f - std::pow(1.0f - 4.0f / FrameTiming::kReferenceHz, frames);
                gun.yaw += (yaw - gun.yaw) * ease;
                gun.pitch += (pitch - gun.pitch) * ease;
                // It fires every tenth of a second for as long as it has a target, along the barrel
                // as it points now: there is no wait to line up and no second sight test.
                gun.fire_timer += frames / FrameTiming::kReferenceHz;
                if (gun.fire_timer > .1f) {
                    gun.fire_timer = 0;
                    if (gun.shots_left > 0) --gun.shots_left;
                    WeaponSystem::Shooter shot;
                    shot.id = gun.owner;
                    shot.origin = ronin_visuals_->muzzle(gun.pose, gun.yaw, gun.pitch);
                    const float cp = std::cos(gun.pitch);
                    shot.direction = normalised(forward * (std::cos(gun.yaw) * cp) + right * (std::sin(gun.yaw) * cp) +
                                                Vec3{0, std::sin(gun.pitch), 0});
                    shot.owner_aiming = true;
                    weapons_.fire(shot, kRoninBullet, kRoninShot);
                    gun.flash = 2;
                }
                break;
            }
            case State::Realigning: {
                const float fraction = std::max(0.0f, 1.0f - frames / gun.frames);
                gun.yaw *= fraction;
                gun.pitch *= fraction;
                gun.frames -= frames;
                if (gun.frames <= 0) {
                    gun.state = State::Folding;
                    gun.frames = kAnimationFrames;
                    cue(0x44d, base, true);
                }
                break;
            }
            case State::Folding:
                gun.frames = std::max(0.0f, gun.frames - frames);
                openness = gun.frames / kAnimationFrames;
                if (gun.frames <= 0) {
                    gun.state = State::Folded;
                    moving_geometry_->set_model_enabled(gun.collision_handle, false);
                }
                break;
            case State::Folded: {
                openness = 0;
                const Vec3 delta = bond->pos - base;
                if (std::hypot(delta[0], delta[2]) < .85f && std::abs(delta[1]) < 1.3f &&
                    clear_sentry_ray(world, bond->eye(), base, gun.collision_handle) &&
                    weapons_.give_weapon(0, kRoninGadget, 1)) {
                    gun.state = State::Collected;
                    cue(245, base, false);
                    texts_.push_back({0x0200000d, 180, SpObjects::kPickupTextType,
                                      weapons_.table().weapon(kRoninGadget).name_label});
                }
                break;
            }
            case State::Collected:
            case State::Dead:
                break;
            }
        } else if (gun.state == State::Folded) {
            openness = 0;
        } else if (gun.state == State::Folding || gun.state == State::Deploying) {
            openness = gun.frames / kAnimationFrames;
        }
        if (gun.state != State::Collected)
            ronin_visuals_->append(script_models_, gun.pose, openness, gun.yaw, gun.pitch,
                                   gun.state == State::Active && gun.flash > 0, gun.state == State::Folding);
    }
}

}  // namespace nf
