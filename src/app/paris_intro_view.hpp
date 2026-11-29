#pragma once

#include "app/app.hpp"
#include "driving/driving_level.hpp"
#include "driving/paris_intro.hpp"
#include "driving/scene_renderer.hpp"
#include "game/nfgame_weapon_view.hpp"
#include "ui/text.hpp"

namespace nf::app {

class ParisIntroView {
public:
    ParisIntroView(AppContext& ctx, driving::DrivingLevel& level, driving::SceneRenderer& renderer);
    void draw_helicopter(driving::SceneRenderer& renderer, const driving::ParisIntro& intro, const Mat4& vp);
    void draw_gunman(const driving::ParisIntro& intro, const Mat4& vp);
    void draw_rifle(const driving::ParisIntro& intro, float aspect);
    void draw_hud(ui::Renderer& ui, ui::TextRenderer& text, const driving::ParisIntro& intro) const;

private:
    SshFile helicopter_shapes_;
    driving::SceneRenderer::Handle helicopter_{};
    Vec3 rifle_ambient_{};
    Vec3 rifle_ground_{};
    std::array<CharacterLighting::Directional, 2> rifle_lights_{};
    WeaponDef rifle_;
    std::unique_ptr<CharacterBank> rifle_bank_;
    std::unique_ptr<CharacterRenderer> rifle_renderer_;
    std::unique_ptr<CharacterInstance> rifle_animation_;
    std::unique_ptr<WeaponView> rifle_view_;
    std::unique_ptr<CharacterBank> gunman_bank_;
    std::unique_ptr<CharacterRenderer> gunman_renderer_;
    std::unique_ptr<CharacterInstance> gunman_;
};

} // namespace nf::app
