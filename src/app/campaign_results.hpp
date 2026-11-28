#pragma once

#include <cstdint>
#include <string>

struct SDL_Gamepad;

namespace nf {
class Frontend;
class Window;
class PlrStats;
struct PlrScoreTables;
namespace audio { class AudioSystem; }
namespace ui { class Renderer; class TextRenderer; }

namespace app {
struct AppConfig;
struct AppContext;

void configure_campaign_results(Frontend& menu, const AppContext& ctx, const AppConfig& config,
                                std::uint32_t base, int difficulty, const PlrStats& stats, std::uint64_t seconds,
                                const PlrScoreTables* score_tables, bool persist);

// Both runtime sessions use the same campaign menu and profile progression.
bool run_campaign_results(Frontend& menu, Window& window, ui::Renderer& ui, ui::TextRenderer& text,
                          const AppContext& ctx, const AppConfig& config, audio::AudioSystem* menu_audio,
                          SDL_Gamepad* gamepad);
void draw_campaign_results(Frontend& menu, Window& window, ui::Renderer& ui, ui::TextRenderer& text,
                           const std::string& shot);

}  // namespace app
}  // namespace nf
