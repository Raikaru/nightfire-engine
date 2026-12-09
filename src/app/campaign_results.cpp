#include "app/campaign_results.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <stdexcept>

#include "app/app.hpp"
#include "app/menu_music.hpp"
#include "app/movie.hpp"
#include "assets/credit_data.hpp"
#include "game/plr_stats.hpp"
#include "game/local_pad.hpp"
#include "ui/frontend.hpp"
#include "ui/prompts.hpp"

namespace nf::app {
namespace {

constexpr std::uint32_t kPageResults = 0x40000036;
constexpr std::uint32_t kPageMain = 0x40000002;

void draw_results(Frontend& menu, Window& window, ui::Renderer& ui, ui::TextRenderer& text) {
    int w, h;
    window.begin_frame(w, h);
    ui.begin(w, h);
    ui::select_prompts(0, InputContext::Menu);
    menu.draw(ui, text);
    ui.end();
}

}  // namespace

void configure_campaign_results(Frontend& menu, const AppContext& ctx, const AppConfig& config,
                                std::uint32_t base, int difficulty, const PlrStats& stats, std::uint64_t seconds,
                                const PlrScoreTables* score_tables, bool persist) {
    const std::string codename = config.profile.empty() ? "Bond" : config.profile;
    Profile profile = load_profile(codename).value_or(fresh_profile(codename));
    profile.difficulty = std::uint32_t(difficulty);
    menu.set_profile(std::move(profile));

    MissionResults results;
    PlrStats::Score score{};
    if (score_tables) score = stats.compute(*score_tables, base, difficulty, true);
    int medal = 0;
    if (score.valid) {
        results.score_text = separate_number(score.total);
        const auto* row = score_tables->find(base);
        while (medal < 4 && score.total >= row->totals[std::size_t(medal)]) ++medal;
        results.medal_sprite = kCampaignMedalSprites[medal];
        if (medal != 0) results.name_line = std::string(ctx.assets.strings.label(0x2cb - medal));
        results.next_target_text = separate_number(row->totals[std::size_t(std::min(medal, 3))]);
    } else if (!score_tables) {
        results.show_score = false;
        results.name_line = "Mission Complete";
    }
    char time[32];
    std::snprintf(time, sizeof(time), "%llu:%02llu", static_cast<unsigned long long>(seconds / 60),
                  static_cast<unsigned long long>(seconds % 60));
    results.stats = {{"Time", time},
                     {"Shots", std::to_string(stats.shots())},
                     {"Hits", std::to_string(stats.hits())},
                     {"Kills", std::to_string(stats.kills())},
                     {"Bond Moves", std::to_string(stats.bond_move_count())},
                     {"007 Tokens", std::to_string(stats.bond_count())}};
    if (score.valid && score.total > std::uint32_t(std::max(0, menu.profile().best_score(base))))
        results.stats.emplace_back("Best", "New!");
    results.leads_to_wingame = !ctx.sp_data.levels.empty() && base == ctx.sp_data.levels.back().value;
    if (results.leads_to_wingame)
        menu.set_credits(load_credits(ctx.action_elf, ctx.assets.strings));
    menu.complete_mission(base, int(score.total), medal);
    if (persist && !nf::save_profile(menu.profile()))
        std::fprintf(stderr, "nightfire: could not save mission progress for %s\n", codename.c_str());

    menu.set_dossier(DossierInfo{.mission_level = base});
    menu.set_mission_results(std::move(results));
}

void draw_campaign_results(Frontend& menu, Window& window, ui::Renderer& ui, ui::TextRenderer& text,
                           const std::string& shot) {
    menu.open(FrontendMode::MainMenu, kPageResults);
    PadHistory history;
    for (int i = 0; i < 30; ++i) {
        history.push({});
        menu.update(history);
    }
    draw_results(menu, window, ui, text);
    if (!window.save_bmp(shot)) throw std::runtime_error("cannot write results shot");
    std::printf("results -> %s\n", shot.c_str());
}

bool run_campaign_results(Frontend& menu, Window& window, ui::Renderer& ui, ui::TextRenderer& text,
                          const AppContext& ctx, const AppConfig& config, audio::AudioSystem* menu_audio,
                          SDL_Gamepad* gamepad) {
    play_menu_music(menu_audio, kMenuBondTheme, config.music_volume);
    menu.open(FrontendMode::MainMenu, kPageResults);
    PadHistory history;
    bool wait_release = true;
    while (!menu.wants_close()) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT) return false;
        }
        const PadState pad = input_bindings().sample(InputContext::Menu, gamepad);
        history.push(wait_release ? PadState{} : pad);
        if (wait_release && pad.buttons == 0) wait_release = false;
        menu.update(history);
        if (menu.page_id() == kPageMain) break;
        if (menu_audio) {
            pump_menu_sounds(menu.take_sounds(), [menu_audio](std::uint32_t id) { menu_audio->play_sfx(id); });
            menu_audio->update();
        }
        if (const auto movie = menu.take_movie_request()) {
            stop_menu_music(menu_audio);
            MovieScreen screen(window, ui, text, menu_audio, gamepad, ctx.gamedir);
            screen.play(movie);
            menu.movie_finished();
        }
        draw_results(menu, window, ui, text);
        window.swap();
        SDL_Delay(33);
    }
    return menu.result().action == FrontendResult::Action::MissionDone;
}

}  // namespace nf::app
