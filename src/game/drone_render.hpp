#pragma once

// DroneRenderer: draws every drone with CharacterRenderer (header-only so nf_game keeps no GL dependency).
// The model matrix uses the drone's root position, with +z forward.
// The held third-person weapon follows the animated hand, as AnimDatumSetEntity does.

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "game/drone_system.hpp"
#include "game/drone_weap.hpp"
#include "render/character_renderer.hpp"

namespace nf::drone {

// Object -> world: rotation about Y by `yaw` (local +z -> world (sin yaw, 0, cos yaw)) and feet position.
inline Mat4 drone_model_matrix(const Vec3& origin, float yaw) {
    const float s = std::sin(yaw), c = std::cos(yaw);
    return {c, 0, -s, 0,   0, 1, 0, 0,   s, 0, c, 0,   origin[0], origin[1], origin[2], 1};
}

class DroneRenderer {
    struct Pose {
        const Drone* drone;
        Vec3 origin;
        float yaw;
    };

public:
    // The world pose used by draw, also suitable for diagnostics that need the rendered position.
    struct RenderPose {
        Vec3 origin{};
        float yaw = 0.0f;
    };

    explicit DroneRenderer(CharacterBank& bank) : chars_(bank) {}

    RenderPose interpolated_pose(const Drone& d, float alpha) const {
        alpha = std::clamp(alpha, 0.0f, 1.0f);
        RenderPose pose{d.pos, d.yaw};
        for (const Pose& p : previous_) {
            if (p.drone != &d) continue;
            pose.origin = p.origin + (pose.origin - p.origin) * alpha;
            pose.yaw = p.yaw + std::remainder(d.yaw - p.yaw, 6.28318530718f) * alpha;
            break;
        }
        return pose;
    }

    // Called immediately before each logic update; drawing blends this pose toward the latest state.
    void capture_previous(const DroneSystem& sys) {
        previous_.clear();
        if (previous_.capacity() < sys.drones().size()) previous_.reserve(sys.drones().size());
        for (const auto& dp : sys.drones()) previous_.push_back({dp.get(), dp->pos, dp->yaw});
    }

    void draw(const Camera& cam, const Mat4& view_projection, const DroneSystem& sys, float alpha = 1.0f,
              const std::function<CharacterLighting(const Vec3&)>& lighting = {}) {
        alpha = std::clamp(alpha, 0.0f, 1.0f);
        const Vec3 right = cam.right(), up = cross(right, cam.forward());
        for (const auto& dp : sys.drones()) {
            const Drone& d = *dp;
            if (!d.character || d.hidden) continue;
            const RenderPose pose = interpolated_pose(d, alpha);
            const Mat4 model = drone_model_matrix(pose.origin, pose.yaw);
            CharacterLighting light = lighting ? lighting(pose.origin) : CharacterLighting{};
            const float k = std::max(0.15f, d.fade);   // fading corpses darken (no alpha pass in CharacterRenderer)
            for (float& component : light.tint) component *= k;
            const auto weapon = weap::held_weapon(d);
            std::optional<CharacterAttachment> sword;
            // DroneAnim_EventFunc moves the sword between the left hand (40)
            // and the sheath (100), alongside the right-hand firearm.
            if (d.dtype == kDtypeNinja) {
                const int datum = d.ninja_sword_drawn ? 40 : 100;
                if (d.character->skin().find_datum(datum))
                    sword = CharacterAttachment{0x02000312, d.character->datum_world(datum)};
            }
            chars_.draw_projected(view_projection, right, up, d.character->skin(), d.character->palette(),
                                  model, 0, d.character->facial(), light, 0, weapon ? weapon->model_hash : 0u,
                                  weapon ? weapon->transform : Mat4{}, false,
                                  sword ? std::span<const CharacterAttachment>(&*sword, 1) : std::span<const CharacterAttachment>{});
        }
    }

private:
    CharacterRenderer chars_;
    std::vector<Pose> previous_;
};


}  // namespace nf::drone
