// PSS movie playback (MOVIES/30_FPS/*.PSS): MPEG-2 program streams with mpeg2video and
// Sony private-stream PCM audio. Video decodes through libavformat/libavcodec/libswscale;
// audio (0xBD packets carrying block-interleaved PCM, described by SShd/SSbd headers)
// is extracted by the scanner and played through SDL3 directly
// (AudioSystem untouched). See docs/formats.md "Movies".
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace nf::media {

struct MovieVideoInfo {
    int width = 0, height = 0;
    double fps = 30.0, duration = 0;  // duration from the container (0 unknown)
};

struct MovieAudioInfo {
    bool present = false;
    int sample_rate = 48000, channels = 2;
    double duration = 0;  // bytes / (rate * channels * 2)
};

struct MovieFrame {
    std::vector<std::uint32_t> rgba;  // R in low byte, width * height
    int width = 0, height = 0;
    double pts = 0;  // presentation time, seconds
};

class MoviePlayer {
public:
    MoviePlayer();
    ~MoviePlayer();
    MoviePlayer(const MoviePlayer&) = delete;
    MoviePlayer& operator=(const MoviePlayer&) = delete;

    // Opens path (a .PSS file). Returns false with describe() set on failure.
    bool open(const std::string& path);
    // Opens an archived Criterion MPC stream with MPEG-2 video and EA audio blocks.
    bool open_mpc(std::span<const std::uint8_t> container);
    const std::string& error() const;
    const MovieVideoInfo& video() const;
    const MovieAudioInfo& audio() const;

    // Next video frame in presentation order (false at EOF/error). Skips nothing.
    bool next_video(MovieFrame& frame);
    // The complete track as interleaved s16 samples, or an empty span for a silent movie.
    std::span<const std::int16_t> audio_pcm() const;
    // Up to `seconds` of s16 audio from the current position (false at EOF).
    bool next_audio(std::vector<std::int16_t>& pcm, double seconds);
    double audio_position() const;  // seconds consumed so far

private:
    bool open_video(const std::string& source);
    void set_audio(std::vector<std::int16_t> pcm, int rate, int channels);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace nf::media
