#pragma once

#include <string_view>

namespace nf::driving {

// Paris script score events (CARP elements 686, 632 and 688).
inline constexpr std::string_view kParisSniperMusic = "snipeintro.asf";
inline constexpr std::string_view kParisSniperLoop = "snipeloop.asf";
inline constexpr std::string_view kParisChaseMusic = "all.asf";

// Speech lives in MIS01EN.SPE. Short mixes start with their scripted shot.
inline constexpr std::string_view kParisChainPassMix = "chainshotpass.asf";
inline constexpr std::string_view kParisPursuerExplosion = "ParisPursuerExplosion";
inline constexpr std::string_view kParisChainFailMix = "chainshotfail.asf";
inline constexpr std::string_view kParisConstructionMix = "construction.asf";
inline constexpr std::string_view kParisCornerMix = "cornerstraight.asf";
inline constexpr std::string_view kParisNukeMix = "nukedeath.asf";
inline constexpr std::string_view kParisSplashMix = "splashtruck.asf";
inline constexpr std::string_view kParisBondMoveSting = "bondmove.asf";
inline constexpr std::string_view kParisBondLogoSting = "007logo.asf";

struct ParisRadioCue {
    int element;
    std::string_view stream;
};

// Trgr-linked speech in the chase phase. The mission owns activation and
// outcome predicates for elements that also change other script state.
inline constexpr ParisRadioCue kParisDriveRadioCues[] = {
    {683, "par_r_comp_19.asf"},
    {753, "par_r_m_9.asf"},
    {692, "par_r_dom_2c_alt2.asf"},
    {709, "par_r_dom_19.asf"},
    {627, "par_r_dom_6ab.asf"},
    {706, "par_r_comp_98.asf"},
    {682, "par_r_m_14.asf"},
    {707, "par_r_q_27.asf"},
    {722, "par_r_comp_16.asf"},
    {744, "par_r_q_28.asf"},
    {733, "par_r_comp_14.asf"},
    {708, "par_r_dom_12.asf"},
    {664, kParisSplashMix},
};

}  // namespace nf::driving
