#include "assets/ui_assets.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "assets/bin_archive.hpp"

namespace nf {
namespace {

using Rgb = std::array<float, 3>;

Rgb unpack_rgb(std::uint32_t pixel) {
    return {float(pixel & 0xFF), float((pixel >> 8) & 0xFF), float((pixel >> 16) & 0xFF)};
}

std::uint32_t pack_rgb(const Rgb& rgb) {
    return 0xFF000000u | std::uint32_t(std::lround(rgb[0])) |
           (std::uint32_t(std::lround(rgb[1])) << 8) | (std::uint32_t(std::lround(rgb[2])) << 16);
}

Rgb sample_cubic(float coord, int size, auto pixel) {
    const int i = int(std::floor(coord));
    const float t = coord - float(i);
    const auto at = [&](int p) { return pixel(std::clamp(p, 0, size - 1)); };
    const Rgb a = at(i - 1), b = at(i), c = at(i + 1), d = at(i + 2);
    Rgb out{};
    for (std::size_t channel = 0; channel < out.size(); ++channel) {
        const float p = a[channel], q = b[channel], r = c[channel], s = d[channel];
        const float value = q + 0.5f * t * ((r - p) + t * ((2 * p - 5 * q + 4 * r - s) +
                                                          t * (3 * q - 3 * r + s - p)));
        out[channel] = std::clamp(value, std::min(q, r), std::max(q, r));
    }
    return out;
}

void add_wide_start_artwork(SpriteLibrary& sprites) {
    const Texture* stock = sprites.find(kStockStartArtwork);
    if (!stock || stock->width != 512 || stock->height != 512 || stock->frames != 1) return;

    // The disc bitmap was sampled into a 4:3 display rectangle. Restore that
    // pixel aspect in the center and use only the outer texture edge for the wings.
    constexpr int wing = (kStartArtworkWidth - kStartArtworkSafeWidth) / 2;
    const int src_w = int(stock->width), src_h = int(stock->height);
    std::vector<Rgb> rows(std::size_t(kStartArtworkWidth) * src_h);
    for (unsigned x = 0; x < kStartArtworkWidth; ++x) {
        const float center = float(x) + 0.5f - wing;
        const float excess = std::max({0.0f, -center, center - kStartArtworkSafeWidth});
        const float taper = excess / wing;
        const float shade = 1.0f - 0.9f * taper * taper * (3.0f - 2.0f * taper);
        // Sample only the edge colors in the wings so the extra background
        // has the same palette without reflecting silhouettes or typography.
        float sample = center;
        if (center < 0) sample = excess * 0.16f;
        if (center > kStartArtworkSafeWidth) sample = kStartArtworkSafeWidth - excess * 0.16f;
        const float source_x = sample * src_w / kStartArtworkSafeWidth - 0.5f;
        for (int y = 0; y < src_h; ++y) {
            Rgb rgb = sample_cubic(source_x, src_w, [&](int sx) {
                return unpack_rgb(stock->rgba[std::size_t(y) * src_w + sx]);
            });
            for (float& channel : rgb) channel *= shade;
            rows[std::size_t(y) * kStartArtworkWidth + x] = rgb;
        }
    }
    Texture wide{0, kStartArtworkWidth, kStartArtworkHeight, 1, 1, {}};
    wide.rgba.resize(std::size_t(wide.width) * wide.height);
    for (unsigned y = 0; y < wide.height; ++y) {
        const float source_y = (float(y) + 0.5f) * src_h / wide.height - 0.5f;
        for (unsigned x = 0; x < wide.width; ++x) {
            const auto sample = [&](int sy) {
                return rows[std::size_t(sy) * wide.width + x];
            };
            Rgb rgb = sample_cubic(source_y, src_h, sample);
            const float distance = std::max({0.0f, wing - float(x), float(x + wing) - wide.width});
            if (distance > 0) {
                const float blur = distance * 0.06f;
                const Rgb above = sample_cubic(source_y - blur, src_h, sample);
                const Rgb below = sample_cubic(source_y + blur, src_h, sample);
                for (std::size_t channel = 0; channel < rgb.size(); ++channel)
                    rgb[channel] = (above[channel] + 2.0f * rgb[channel] + below[channel]) * 0.25f;
            }
            wide.rgba[std::size_t(y) * wide.width + x] = pack_rgb(rgb);
        }
    }
    sprites.add(kWideStartArtwork, std::move(wide));
}

void load_local_font_bakes(UiAssets& ui, const std::filesystem::path& gamedir) {
    const char* override_dir = std::getenv("NF_FONT_ATLAS_DIR");
    if (override_dir && !*override_dir) return;
    const std::filesystem::path dir = override_dir ? std::filesystem::path(override_dir) : gamedir / "font-atlases";
    for (auto [number, filename] : {std::pair{2, "conduit-2.alpha"}, std::pair{3, "conduit-3.alpha"}}) {
        Font& font = ui.fonts.fonts[std::size_t(number - 1)];
        const Texture* stock = ui.sprites.find(font.texture_hash);
        const auto path = dir / filename;
        if (!stock || !std::filesystem::is_regular_file(path)) continue;
        Texture atlas{stock->flags, stock->width * kFontBakeScale, stock->height * kFontBakeScale, 1, 1, {}};
        auto coverage = read_file(path);
        if (coverage.size() != std::size_t(atlas.width) * atlas.height) {
            std::fprintf(stderr, "Ignoring font bake with incorrect dimensions: %s\n", path.string().c_str());
            continue;
        }
        atlas.rgba.reserve(coverage.size());
        for (std::uint32_t alpha : coverage) atlas.rgba.push_back(0x00FFFFFFu | (alpha << 24));
        // Level chunks can register the original texture again. Keep the bake's hash distinct.
        font.texture_hash = 0x7E000000u + std::uint32_t(number);
        font.raster_scale = kFontBakeScale;
        ui.sprites.add(font.texture_hash, std::move(atlas));
    }
}

// psiDecompressWoman composites a sliding window of the source texture through
// the mask in the level's Woman entry, then uploads it as the pause sprite.
void add_pause_animation(SpriteLibrary& sprites, Bytes mask) {
    constexpr std::uint32_t kSource = 0x030000DA, kSprite = 0x030000DB;
    constexpr std::size_t kWidth = 128, kFrameSize = kWidth * kWidth;
    constexpr std::uint32_t kFrames = 348;
    const Texture* source = sprites.find(kSource);
    const Texture* sprite = sprites.find(kSprite);
    if (!source || !sprite || source->width != kWidth || source->height != kWidth * 2) return;

    Texture animation{sprite->flags, kWidth, kWidth, kFrames, 2, {}};
    animation.rgba.resize(kFrameSize * kFrames, 0xFF000000u);
    std::size_t cursor = 0;
    const auto read_count = [&] {
        const Bytes count = slice(mask, cursor, 2);
        cursor += 2;
        return std::size_t(count[0]) * 256 + count[1];
    };
    for (std::size_t frame = 0; frame < kFrames; ++frame) {
        const std::size_t offset = (frame % 64) * 256 + kWidth - frame % 128;
        auto dst = animation.rgba.begin() + frame * kFrameSize;
        auto pixels = source->rgba.begin() + offset;
        std::size_t pos = 0;
        while (pos < kFrameSize) {
            pos += read_count();  // long black run
            if (pos == kFrameSize) break;
            if (pos > kFrameSize) throw FormatError("pause animation run exceeds frame");
            const std::size_t count = read_count();
            const Bytes runs = slice(mask, cursor, count);
            cursor += count;
            for (std::size_t i = 0; i < runs.size(); ++i) {
                const std::size_t length = runs[i];
                if (length > kFrameSize - pos) throw FormatError("pause animation run exceeds frame");
                if (i % 2 == 0) std::copy_n(pixels + pos, length, dst + pos);
                pos += length;
            }
        }
    }
    sprites.add(kSprite, std::move(animation));
}

}  // namespace

void add_level_sprites(SpriteLibrary& sprites, Bytes bin) {
    Bytes pause_mask;
    for (const auto& entry : parse_bin_archive(bin)) {
        if (is_map_chunk_file(entry.type)) sprites.add(parse_map_chunk(entry.data));
        if (entry.type == EntryType::Woman) pause_mask = entry.data;
    }
    if (!pause_mask.empty()) add_pause_animation(sprites, pause_mask);
}

UiAssets load_ui_assets(const std::filesystem::path& gamedir, GameFiles& files, std::string_view language_file) {
    UiAssets ui;
    ui.fonts = load_fonts(Elf32(read_file(gamedir / "ACTION.ELF")));

    const GameFile* text = files.find(language_file);
    if (!text) throw FormatError("FILES.BIN has no " + std::string(language_file));
    auto text_data = files.read(*text);
    // The `...TxtU.dat` tables are the UTF-16 variants.
    bool wide = language_file.size() >= 5 && (language_file[language_file.size() - 5] | 0x20) == 'u';
    ui.strings = StringTable::parse(Bytes(text_data), wide);

    const GameFile* front = files.find(kFrontEndBin);
    if (!front) throw FormatError("FILES.BIN has no front end bin " + std::string(kFrontEndBin));
    auto bin = files.read(*front);
    add_level_sprites(ui.sprites, Bytes(bin));
    if (const auto* loading = files.find("07000500.bin")) {
        const auto loading_bin = files.read(*loading);
        for (const auto& entry : parse_bin_archive(loading_bin)) {
            if (!is_map_chunk_file(entry.type)) continue;
            auto chunk = parse_map_chunk(entry.data);
            for (const auto [index, hash] : texture_hashes(chunk))
                if (hash >= 0x030000d0u && hash <= 0x030000d7u)
                    ui.sprites.add(hash, std::move(chunk.textures[index]));
        }
    }
    add_wide_start_artwork(ui.sprites);
    load_local_font_bakes(ui, gamedir);
    return ui;
}

}  // namespace nf
