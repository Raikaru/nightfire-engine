// PSS playback: libavformat demuxes the MPEG-2 program stream (video packet 0xE0), the
// mpeg2video decoder + swscale produce RGBA frames, and the audio scanner below pulls the Sony
// private-stream (0xBD) PCM. The first packet's SShd/SSbd headers describe its layout and size.
#include "media/movie_player.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "assets/driving_audio.hpp"

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
}

namespace nf::media {

namespace {

std::uint32_t read_le32(const std::uint8_t* bytes) {
    return std::uint32_t(bytes[0]) | std::uint32_t(bytes[1]) << 8 |
           std::uint32_t(bytes[2]) << 16 | std::uint32_t(bytes[3]) << 24;
}

struct AudioTrack {
    std::vector<std::int16_t> pcm;  // interleaved s16
    int sample_rate = 0, channels = 0;
    std::size_t position = 0;  // samples consumed, always frame-aligned
};

// Channel blocks cross PES packet boundaries. Concatenate the payloads before interleaving samples.
bool extract_audio(const std::string& path, std::vector<std::int16_t>& out, int& rate, int& channels,
                   std::string& error) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        error = "cannot open " + path;
        return false;
    }
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::vector<std::uint8_t> data(std::size_t(std::max<long>(size, 0)));
    if (std::fread(data.data(), 1, data.size(), f) != data.size()) {
        std::fclose(f);
        error = "short read of " + path;
        return false;
    }
    std::fclose(f);
    bool first = true;
    std::size_t block_bytes = 0, audio_bytes = 0;
    std::vector<std::uint8_t> samples;
    std::size_t i = 0;
    const std::size_t n = data.size();
    while (i + 16 < n) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1 && data[i + 3] == 0xBD) {
            const std::size_t len = (std::size_t(data[i + 4]) << 8) | data[i + 5];
            const std::size_t hl = data[i + 8];
            const std::size_t pay = i + 9 + hl, plen = len >= 3 + hl ? len - 3 - hl : 0;
            if (pay + plen > n) break;
            if (plen < 4 || std::memcmp(&data[pay], "\xFF\xA0\0\0", 4) != 0) {
                i += 4;
                continue;
            }
            std::size_t start = pay + 4;
            if (first) {
                first = false;
                if (plen < 4 + 8 + 24 + 8 || std::memcmp(&data[start], "SShd", 4) != 0) {
                    error = "missing SShd header";
                    return false;
                }
                const std::uint8_t* h = &data[start];
                const std::size_t header_bytes = read_le32(h + 4);
                rate = int(read_le32(h + 12));
                channels = int(read_le32(h + 16));
                block_bytes = read_le32(h + 20);
                if ((rate != 32000 && rate != 44100 && rate != 48000) || (channels != 1 && channels != 2) ||
                    read_le32(h + 8) != 1 || block_bytes == 0 || block_bytes % 2 != 0 ||
                    header_bytes < 16 || header_bytes > plen - 4 - 16) {
                    error = "unsupported SShd PCM layout";
                    return false;
                }
                start += 8 + header_bytes;
                if (std::memcmp(&data[start], "SSbd", 4) != 0) {
                    error = "missing SSbd header";
                    return false;
                }
                audio_bytes = read_le32(&data[start + 4]);
                start += 8;
                if (audio_bytes == 0 || audio_bytes > n || audio_bytes % (block_bytes * channels) != 0) {
                    error = "invalid SSbd PCM size";
                    return false;
                }
                samples.reserve(audio_bytes);
            }
            const std::size_t take = std::min(pay + plen - start, audio_bytes - samples.size());
            samples.insert(samples.end(), data.data() + start, data.data() + start + take);
            if (samples.size() == audio_bytes) break;
            i += 6 + len;
            continue;
        }
        ++i;
    }
    if (first) {
        error = "no audio packets";
        return false;
    }
    if (samples.size() != audio_bytes) {
        error = "truncated PSS audio";
        return false;
    }
    out.reserve(audio_bytes / 2);
    for (std::size_t block = 0; block < audio_bytes; block += block_bytes * channels) {
        for (std::size_t sample = 0; sample < block_bytes; sample += 2) {
            for (int channel = 0; channel < channels; ++channel) {
                const std::size_t at = block + channel * block_bytes + sample;
                out.push_back(std::int16_t(samples[at] | (samples[at + 1] << 8)));
            }
        }
    }
    return true;
}

}  // namespace

struct MoviePlayer::Impl {
    AVFormatContext* format = nullptr;
    AVIOContext* io = nullptr;
    std::vector<std::uint8_t> mpc_video;
    std::size_t mpc_position = 0, mpc_frames = 0;
    AVCodecContext* video_codec = nullptr;
    SwsContext* scaler = nullptr;
    AVFrame* decoded = nullptr;
    AVPacket* packet = nullptr;
    int video_stream = -1;
    double time_base = 0;
    MovieVideoInfo video_info;
    MovieAudioInfo audio_info;
    AudioTrack audio;
    std::string error;
    bool video_eof = false;
    bool flushed = false;  // the null-packet flush may only be sent once (re-flushing re-emits delayed frames)

    ~Impl() {
        if (scaler) sws_freeContext(scaler);
        if (decoded) av_frame_free(&decoded);
        if (packet) av_packet_free(&packet);
        if (video_codec) avcodec_free_context(&video_codec);
        if (format) avformat_close_input(&format);
        if (io) {
            av_freep(&io->buffer);
            avio_context_free(&io);
        }
    }

    static int read_mpc(void* opaque, std::uint8_t* buffer, int size) {
        auto& s = *static_cast<Impl*>(opaque);
        const auto count = std::min(std::size_t(size), s.mpc_video.size() - s.mpc_position);
        if (!count) return AVERROR_EOF;
        std::memcpy(buffer, s.mpc_video.data() + s.mpc_position, count);
        s.mpc_position += count;
        return int(count);
    }
};

MoviePlayer::MoviePlayer() : impl_(std::make_unique<Impl>()) {}
MoviePlayer::~MoviePlayer() = default;

const std::string& MoviePlayer::error() const { return impl_->error; }
const MovieVideoInfo& MoviePlayer::video() const { return impl_->video_info; }
const MovieAudioInfo& MoviePlayer::audio() const { return impl_->audio_info; }
std::span<const std::int16_t> MoviePlayer::audio_pcm() const { return impl_->audio.pcm; }
double MoviePlayer::audio_position() const {
    const Impl& s = *impl_;
    if (s.audio.sample_rate <= 0 || s.audio.channels <= 0) return 0;
    return double(s.audio.position) / double(s.audio.channels * s.audio.sample_rate);
}

bool MoviePlayer::open_video(const std::string& source) {
    Impl& s = *impl_;
    if (avformat_find_stream_info(s.format, nullptr) < 0) {
        s.error = "avformat cannot probe " + source;
        return false;
    }
    s.video_stream = av_find_best_stream(s.format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (s.video_stream < 0) {
        s.error = "no video stream in " + source;
        return false;
    }
    AVStream* stream = s.format->streams[s.video_stream];
    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) {
        s.error = "no decoder for the video codec";
        return false;
    }
    s.video_codec = avcodec_alloc_context3(codec);
    if (!s.video_codec || avcodec_parameters_to_context(s.video_codec, stream->codecpar) < 0 ||
        avcodec_open2(s.video_codec, codec, nullptr) < 0) {
        s.error = "cannot open the video decoder";
        return false;
    }
    s.time_base = av_q2d(stream->time_base);
    s.video_info.width = s.video_codec->width;
    s.video_info.height = s.video_codec->height;
    if (!s.io && stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0)
        s.video_info.fps = av_q2d(stream->avg_frame_rate);
    else if (stream->r_frame_rate.num > 0 && stream->r_frame_rate.den > 0)
        s.video_info.fps = av_q2d(stream->r_frame_rate);
    if (s.format->duration != AV_NOPTS_VALUE) s.video_info.duration = double(s.format->duration) / AV_TIME_BASE;
    s.decoded = av_frame_alloc();
    s.packet = av_packet_alloc();
    if (!s.decoded || !s.packet) {
        s.error = "cannot allocate decode buffers";
        return false;
    }
    return true;
}

void MoviePlayer::set_audio(std::vector<std::int16_t> pcm, int rate, int channels) {
    Impl& s = *impl_;
    s.audio.pcm = std::move(pcm);
    s.audio.sample_rate = rate;
    s.audio.channels = channels;
    s.audio_info = {true, rate, channels, double(s.audio.pcm.size()) / double(channels * rate)};
}

bool MoviePlayer::open(const std::string& path) {
    Impl& s = *impl_;
    if (avformat_open_input(&s.format, path.c_str(), nullptr, nullptr) != 0) {
        s.error = "avformat cannot open " + path;
        return false;
    }
    if (!open_video(path)) return false;
    // Sony private-stream packets carry PCM and are skipped by libavformat.
    std::vector<std::int16_t> pcm;
    int rate = 48000, channels = 2;
    std::string audio_error;
    if (extract_audio(path, pcm, rate, channels, audio_error))
        set_audio(std::move(pcm), rate, channels);
    return true;
}

bool MoviePlayer::open_mpc(std::span<const std::uint8_t> container) {
    Impl& s = *impl_;
    std::vector<std::uint8_t> ea_audio;
    std::size_t pictures = 0;
    // The Criterion stream alternates MPCh MPEG-2 picture payloads with
    // standard EA audio blocks. Both lengths include the eight-byte header.
    while (container.size() >= 8) {
        const auto size = read_le32(container.data() + 4);
        if (size < 8 || size > container.size()) break;
        const auto block = container.first(size);
        const std::string_view tag(reinterpret_cast<const char*>(block.data()), 4);
        if (tag == "MPCh") {
            s.mpc_video.insert(s.mpc_video.end(), block.begin() + 8, block.end());
            ++pictures;
        } else if (tag == "SCHl" || tag == "SCCl" || tag == "SCDl" || tag == "SCEl") {
            ea_audio.insert(ea_audio.end(), block.begin(), block.end());
        } else {
            break;
        }
        container = container.subspan(size);
    }
    if (!container.empty() || s.mpc_video.empty()) {
        s.error = "invalid MPC chunk stream";
        return false;
    }

    constexpr int kBufferSize = 32768;
    auto* buffer = static_cast<std::uint8_t*>(av_malloc(kBufferSize));
    if (buffer)
        s.io = avio_alloc_context(buffer, kBufferSize, 0, &s, &Impl::read_mpc, nullptr, nullptr);
    if (!s.io) av_free(buffer);
    s.format = avformat_alloc_context();
    if (!s.io || !s.format) {
        s.error = "cannot allocate MPC video input";
        return false;
    }
    s.format->pb = s.io;
    s.format->flags |= AVFMT_FLAG_CUSTOM_IO;
    const auto* mpeg = av_find_input_format("mpegvideo");
    if (!mpeg || avformat_open_input(&s.format, nullptr, mpeg, nullptr) < 0) {
        s.error = "avformat cannot open MPC video";
        return false;
    }
    if (!open_video("MPC")) return false;
    s.video_info.duration = double(pictures) / s.video_info.fps;
    if (!ea_audio.empty()) {
        try {
            const EaStream track(std::move(ea_audio));
            set_audio(track.decode_all(), int(track.info().sample_rate), int(track.info().channels));
        } catch (const std::exception& e) {
            std::fprintf(stderr, "movie: MPC audio: %s\n", e.what());
        }
    }
    return true;
}

bool MoviePlayer::next_video(MovieFrame& frame) {
    Impl& s = *impl_;
    if (!s.format || s.video_eof) return false;
    bool framed = false;
    while (!framed) {
        if (av_read_frame(s.format, s.packet) < 0) {
            // End of the stream: flush the decoder once, then report EOF.
            if (s.flushed || avcodec_send_packet(s.video_codec, nullptr) < 0 ||
                avcodec_receive_frame(s.video_codec, s.decoded) != 0) {
                s.video_eof = true;
                return false;
            }
            s.flushed = true;
            framed = true;
            break;
        }
        if (s.packet->stream_index != s.video_stream) {
            av_packet_unref(s.packet);
            continue;
        }
        if (avcodec_send_packet(s.video_codec, s.packet) < 0) {
            av_packet_unref(s.packet);
            continue;
        }
        av_packet_unref(s.packet);
        framed = avcodec_receive_frame(s.video_codec, s.decoded) == 0;
    }
    if (!s.scaler) {
        s.scaler = sws_getContext(s.decoded->width, s.decoded->height, AVPixelFormat(s.decoded->format),
                                  s.decoded->width, s.decoded->height, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr,
                                  nullptr, nullptr);
        if (!s.scaler) {
            s.error = "cannot create the scaler";
            return false;
        }
    }
    frame.width = s.decoded->width;
    frame.height = s.decoded->height;
    frame.rgba.resize(std::size_t(frame.width) * std::size_t(frame.height));
    std::uint8_t* dst[1] = {reinterpret_cast<std::uint8_t*>(frame.rgba.data())};
    const int stride[1] = {frame.width * 4};
    sws_scale(s.scaler, s.decoded->data, s.decoded->linesize, 0, s.decoded->height, dst, stride);
    // libswscale writes RGBA (R first); our pixels keep R in the low byte on little-endian.
    if (s.io) {
        frame.pts = double(s.mpc_frames++) / s.video_info.fps;
    } else {
        frame.pts = s.decoded->best_effort_timestamp == AV_NOPTS_VALUE
                    ? 0
                    : double(s.decoded->best_effort_timestamp) * s.time_base;
    }
    return true;
}

bool MoviePlayer::next_audio(std::vector<std::int16_t>& pcm, double seconds) {
    Impl& s = *impl_;
    if (!s.audio_info.present) return false;
    const std::size_t channels = std::size_t(s.audio.channels);
    const std::size_t want = std::size_t(double(s.audio.sample_rate) * seconds) * channels;
    const std::size_t have = s.audio.pcm.size() - std::min(s.audio.position, s.audio.pcm.size());
    std::size_t n = std::min(want, have);
    n -= n % channels;  // keep frame alignment so `position` always advances
    if (n == 0) return false;
    const std::size_t at = s.audio.position;
    pcm.assign(s.audio.pcm.begin() + long(at), s.audio.pcm.begin() + long(at + n));
    s.audio.position += n;
    return true;
}

}  // namespace nf::media
