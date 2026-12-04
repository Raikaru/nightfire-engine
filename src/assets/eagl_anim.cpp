#include "assets/eagl_anim.hpp"

#include <algorithm>
#include <cmath>

namespace nf {

namespace {

constexpr float kRigToMetres = 0.1f;  // ActCharacter::GetBaseScaleFactor

std::uint8_t u8(Bytes d, std::size_t o) { return load<std::uint8_t>(d, o); }
std::uint16_t u16(Bytes d, std::size_t o) { return load<std::uint16_t>(d, o); }
std::uint32_t u32(Bytes d, std::size_t o) { return load<std::uint32_t>(d, o); }
float f32(Bytes d, std::size_t o) { return load<float>(d, o); }

const ElfSymbol* find_symbol(const ElfImage& elf, std::string_view prefix) {
    for (const ElfSymbol& s : elf.symbols)
        if (s.defined && std::string_view(s.name).starts_with(prefix)) return &s;
    return nullptr;
}

// Key table of a keyed channel. The file stores the frames of keys 1 .. count - 1; key 0 is always frame 0.
std::vector<std::uint16_t> read_key_frames(Bytes d, std::size_t table, std::uint32_t count) {
    std::vector<std::uint16_t> frames(count);
    for (std::uint32_t i = 1; i < count; ++i) {
        frames[i] = u16(d, table + 2 * (i - 1));
        if (frames[i] <= frames[i - 1]) throw FormatError("EAGL key frames are not increasing");
    }
    return frames;
}

// DeltaChan blob (decoder 0x276820): N floats per row, each row a quantised step from the one before.
void decode_delta_quats(Bytes d, std::size_t blob, std::uint32_t rows, std::size_t dof_table, EaglQuatChannel& ch) {
    const std::uint32_t n = u16(d, blob);
    const std::uint32_t bits = u8(d, blob + 2);
    if (n == 0 || n % 4 != 0) throw FormatError("EAGL quaternion channel with a float count not a multiple of 4");
    if (bits != 4 && bits != 8 && bits != 16) throw FormatError("EAGL delta channel with unsupported bit width");
    if (rows == 0) throw FormatError("EAGL quaternion channel without keys");
    const std::uint32_t nquat = n / 4;
    ch.bones.resize(nquat);
    for (std::uint32_t i = 0; i < nquat; ++i) {
        const std::uint16_t dof = u16(d, dof_table + 2 * i);
        if (dof % 12 != 4) throw FormatError("EAGL quaternion channel aimed at a non-rotation slot");
        ch.bones[i] = std::uint16_t(dof / 12);
    }
    const std::size_t records = blob + 4, data = records + 12 * std::size_t(n);
    const std::size_t stride = bits == 8 ? n : bits == 16 ? 2 * std::size_t(n) : (n + 1) / 2;
    std::vector<float> value(n), min_delta(n), scale(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        min_delta[i] = f32(d, records + 12 * i);
        scale[i] = f32(d, records + 12 * i + 4);
        value[i] = f32(d, records + 12 * i + 8);
    }
    ch.key_count = rows;
    ch.values.resize(std::size_t(rows) * nquat);
    for (std::uint32_t row = 0; row < rows; ++row) {
        if (row > 0) {
            const std::size_t p = data + (row - 1) * stride;
            for (std::uint32_t i = 0; i < n; ++i) {
                std::uint32_t q;
                if (bits == 8) q = u8(d, p + i);
                else if (bits == 16) q = u16(d, p + 2 * i);
                else q = (u8(d, p + i / 2) >> ((i & 1) ? 4 : 0)) & 15;
                value[i] += float(q) * scale[i] + min_delta[i];
            }
        }
        for (std::uint32_t b = 0; b < nquat; ++b)
            ch.values[std::size_t(row) * nquat + b] = {value[4 * b], value[4 * b + 1], value[4 * b + 2], value[4 * b + 3]};
    }
}

// DeltaF3 (20, width 3) and DeltaF1 (21, width 1): float tracks in blocks of 2^b keys, the first key of a
// block absolute (u16), the others byte steps from the previous key. Then the constants: dof list, floats.
void decode_delta_floats(Bytes d, std::size_t node, std::uint32_t width, EaglClip& clip) {
    const std::size_t dof_table = u32(d, node + 4), key_table = u32(d, node + 8);
    const std::uint32_t nkeys = u16(d, node + 12), n = u16(d, node + 14);
    const std::uint32_t block_bits = u8(d, node + 16), nconst = u8(d, node + 17);
    if (block_bits > 8) throw FormatError("EAGL float channel with an implausible block size");
    const std::uint32_t block = 1u << block_bits;
    const std::size_t record_size = width == 3 ? 36 : 12;
    const std::size_t records = node + 20, data = records + record_size * n;
    const std::size_t cols = std::size_t(n) * width;  // floats per key
    const std::size_t stride = (2 * cols + (block - 1) * cols + 1) & ~std::size_t(1);

    // A target is kept when it addresses a translation component (pose slots 8..10 of the bone's 12 floats).
    auto target_of = [&](std::uint16_t dof, EaglFloatTarget& t) {
        if (dof % 12 < 8 || dof % 12 > 10) return false;
        t = {std::uint16_t(dof / 12), std::uint8_t(dof % 12 - 8)};
        return true;
    };

    if (n > 0 && nkeys > 0) {
        std::vector<float> base(cols), scale(cols), step_min(cols), step_scale(cols);
        for (std::uint32_t i = 0; i < n; ++i) {
            const std::size_t r = records + record_size * i;
            for (std::uint32_t c = 0; c < width; ++c) {
                const float mn = f32(d, r + 4 * c), range = f32(d, r + 4 * width + 4 * c);
                const float a = u16(d, r + 8 * width + 2 * c), s = u16(d, r + 10 * width + 2 * c);
                base[i * width + c] = mn;
                scale[i * width + c] = range / 65535.0f;
                step_min[i * width + c] = range * (2.0f * a / 65535.0f - 1.0f);
                step_scale[i * width + c] = 2.0f * range * s / 65535.0f / 255.0f;
            }
        }
        EaglFloatChannel ch;
        std::vector<std::size_t> source;  // column of each kept target
        for (std::uint32_t i = 0; i < n; ++i) {
            const std::uint16_t dof = u16(d, dof_table + 2 * i);
            for (std::uint32_t c = 0; c < width; ++c) {
                EaglFloatTarget t;
                if (target_of(std::uint16_t(dof + c), t)) {
                    ch.targets.push_back(t);
                    source.push_back(i * width + c);
                } else {
                    ++clip.skipped_dofs;
                }
            }
        }
        ch.key_count = nkeys;
        if (key_table) ch.key_frames = read_key_frames(d, key_table, nkeys);
        ch.values.resize(std::size_t(nkeys) * ch.targets.size());
        std::vector<float> cur(cols);
        for (std::uint32_t k = 0; k < nkeys; ++k) {
            const std::size_t b = data + (k >> block_bits) * stride;
            const std::uint32_t w = k & (block - 1);
            if (w == 0) {
                for (std::size_t i = 0; i < cols; ++i) cur[i] = float(u16(d, b + 2 * i)) * scale[i] + base[i];
            } else {
                const std::size_t row = b + 2 * cols + (w - 1) * cols;
                for (std::size_t i = 0; i < cols; ++i) cur[i] += float(u8(d, row + i)) * step_scale[i] + step_min[i];
            }
            for (std::size_t t = 0; t < source.size(); ++t)
                ch.values[std::size_t(k) * source.size() + t] = cur[source[t]] * kRigToMetres;
        }
        if (!ch.targets.empty()) clip.float_channels.push_back(std::move(ch));
    }

    if (nconst == 0) return;
    // The constants follow the last (possibly partial) block, each part padded: block data to 2, dofs to 4.
    const std::uint32_t full = nkeys >> block_bits, rem = nkeys & (block - 1);
    std::size_t end = data + full * stride;
    if (rem > 0) end = (end + 2 * cols + (rem - 1) * cols + 1) & ~std::size_t(1);
    const std::size_t values = (end + 2 * std::size_t(nconst) + 3) & ~std::size_t(3);
    for (std::uint32_t i = 0; i < nconst; ++i) {
        const std::uint16_t dof = u16(d, end + 2 * i);
        for (std::uint32_t c = 0; c < width; ++c) {
            EaglFloatTarget t;
            if (target_of(std::uint16_t(dof + c), t))
                clip.constants.push_back({t, f32(d, values + 4 * (std::size_t(i) * width + c)) * kRigToMetres});
            else
                ++clip.skipped_dofs;
        }
    }
}

// RawEventChannel (1): 16-byte records {event symbol (relocation), frame, 0, value}. A record whose symbol is
// "<previous event>_<x>Value" on the same frame is that event's parameter, folded into EaglEvent::value.
void decode_events(const ElfImage& elf, std::size_t node, std::vector<EaglEvent>& out) {
    const Bytes d(elf.data);
    const std::uint32_t n = u32(d, node + 4);
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::size_t p = node + 8 + 16 * std::size_t(i);
        std::string name = "?";
        for (const ElfReloc& r : elf.relocs)
            if (r.offset == p) {
                name = elf.symbols[r.symbol].name;
                break;
            }
        const float frame = f32(d, p + 4), value = f32(d, p + 12);
        if (!out.empty() && out.back().frame == frame && name.size() > out.back().name.size() &&
            name.starts_with(out.back().name) && name[out.back().name.size()] == '_' && name.ends_with("Value")) {
            out.back().value = value;
            continue;
        }
        out.push_back({std::move(name), frame, value});
    }
}

struct Compound {
    std::uint16_t checksum = 0, frames = 0;
    std::uint8_t fps = 0;
    std::vector<std::uint32_t> subs;
};

Compound read_compound(Bytes d, std::size_t node) {
    if (u16(d, node) != 15) throw FormatError("EAGL animation root is not a CompoundChannel");
    Compound c;
    c.checksum = u16(d, node + 2);
    c.frames = u16(d, node + 10);
    if (const std::size_t attrs = u32(d, node + 4)) {
        const std::uint32_t n = u32(d, attrs);
        for (std::uint32_t i = 0; i < n; ++i)
            if (u16(d, attrs + 4 + 8 * i) == 1) c.fps = u8(d, attrs + 8 + 8 * i);
    }
    const std::uint32_t count = u16(d, node + 8);
    for (std::uint32_t i = 0; i < count; ++i) c.subs.push_back(u32(d, node + 12 + 4 * i));
    return c;
}

EaglClip decode_clip(const ElfImage& elf, std::string_view name, std::size_t node) {
    const Bytes d(elf.data);
    const Compound c = read_compound(d, node);
    EaglClip clip;
    clip.name = std::string(name);
    clip.frames = c.frames;
    clip.target_checksum = c.checksum;
    clip.fps_attribute = c.fps;
    for (const std::uint32_t sub : c.subs) {
        switch (u16(d, sub)) {
        case 13: {  // KeyQuatChan: +4 blob, +8 key table, +12 key count, +14 dofs
            EaglQuatChannel ch;
            const std::uint32_t nkeys = u16(d, sub + 12);
            decode_delta_quats(d, u32(d, sub + 4), nkeys, sub + 14, ch);
            ch.key_frames = read_key_frames(d, u32(d, sub + 8), nkeys);
            clip.quat_channels.push_back(std::move(ch));
            break;
        }
        case 11: {  // DeltaQuatChan: +4 blob, +8 frame count, +10 dofs
            EaglQuatChannel ch;
            decode_delta_quats(d, u32(d, sub + 4), u16(d, sub + 8), sub + 10, ch);
            clip.quat_channels.push_back(std::move(ch));
            break;
        }
        case 20: decode_delta_floats(d, sub, 3, clip); break;
        case 21: decode_delta_floats(d, sub, 1, clip); break;
        default: throw FormatError("EAGL animation '" + clip.name + "' has an unsupported channel type " +
                                   std::to_string(u16(d, sub)));
        }
    }
    return clip;
}

// Keys around `frame`: indices k0 <= k1 and the weight of k1.
struct KeySpan {
    std::uint32_t k0, k1;
    float t;
};

KeySpan find_keys(const std::vector<std::uint16_t>& key_frames, std::uint32_t key_count, float frame) {
    const std::uint32_t last = key_count - 1;
    if (key_frames.empty()) {
        const float fl = std::floor(frame);
        const std::uint32_t k0 = std::min(std::uint32_t(fl), last);
        return k0 == last ? KeySpan{last, last, 0.0f} : KeySpan{k0, k0 + 1, frame - fl};
    }
    // First key after `frame`; key 0 is frame 0 and frame >= 0, so there is always a key at or before it.
    const auto it = std::upper_bound(key_frames.begin(), key_frames.end(), frame,
                                     [](float f, std::uint16_t k) { return f < float(k); });
    const std::uint32_t k1 = std::uint32_t(it - key_frames.begin());
    if (k1 > last) return {last, last, 0.0f};
    const float f0 = key_frames[k1 - 1], f1 = key_frames[k1];
    return {k1 - 1, k1, (frame - f0) / (f1 - f0)};
}

}  // namespace

ElfImage eagl_load_elf(Bytes dat, Bytes rel) {
    std::vector<std::uint8_t> joined;
    Bytes file = dat;
    if (!rel.empty()) {
        joined.reserve(dat.size() + rel.size());
        joined.insert(joined.end(), dat.begin(), dat.end());
        joined.insert(joined.end(), rel.begin(), rel.end());
        file = joined;
    }
    if (u32(file, 0) != 0x464C457F) throw FormatError("EAGL object: ELF magic missing");
    const std::size_t shoff = u32(file, 32);
    const std::uint32_t shentsize = u16(file, 46), shnum = u16(file, 48);
    if (shentsize != 40) throw FormatError("EAGL object: unexpected ELF section header size");
    struct Section {
        std::uint32_t type, offset, size, link;
    };
    std::vector<Section> sections(shnum);
    for (std::uint32_t i = 0; i < shnum; ++i) {
        const std::size_t p = shoff + std::size_t(i) * 40;
        sections[i] = {u32(file, p + 4), u32(file, p + 16), u32(file, p + 20), u32(file, p + 24)};
    }
    std::size_t data = shnum, symtab = shnum, reltab = shnum;
    for (std::uint32_t i = 0; i < shnum; ++i) {
        if (sections[i].type == 1 && data == shnum) data = i;  // SHT_PROGBITS: .data
        else if (sections[i].type == 2) symtab = i;            // SHT_SYMTAB
        else if (sections[i].type == 9) reltab = i;            // SHT_REL (.rel.data)
    }
    if (data == shnum) throw FormatError("EAGL object: no .data section");

    ElfImage img;
    const Bytes dbytes = slice(file, sections[data].offset, sections[data].size);
    img.data.assign(dbytes.begin(), dbytes.end());
    img.internal_pointer.assign(img.data.size() / 4 + 1, 0);
    if (symtab == shnum) return img;

    if (sections[symtab].link >= shnum) throw FormatError("EAGL object: .symtab has no string table");
    const Section& strs = sections[sections[symtab].link];
    const Bytes str = slice(file, strs.offset, strs.size);
    const std::size_t nsym = sections[symtab].size / 16;
    img.symbols.reserve(nsym);
    for (std::size_t i = 0; i < nsym; ++i) {
        const std::size_t p = sections[symtab].offset + i * 16;
        ElfSymbol s;
        s.name = std::string(load_cstr(str, u32(file, p)));
        s.value = u32(file, p + 4);
        s.size = u32(file, p + 8);
        s.defined = u16(file, p + 14) == data;
        img.symbols.push_back(std::move(s));
    }
    if (reltab == shnum) return img;
    const std::size_t nrel = sections[reltab].size / 8;
    img.relocs.reserve(nrel);
    for (std::size_t i = 0; i < nrel; ++i) {
        const std::size_t p = sections[reltab].offset + i * 8;
        const std::uint32_t off = u32(file, p), info = u32(file, p + 4);
        if ((info >> 8) >= img.symbols.size() || std::size_t(off) + 4 > img.data.size())
            throw FormatError("EAGL object: relocation out of range");
        img.relocs.push_back({off, info >> 8, info & 0xFF});
        if ((info & 0xFF) == 2 && (info >> 8) == 1) img.internal_pointer[off / 4] = 1;
    }
    return img;
}

int EaglSkeleton::find_bone(std::string_view name) const {
    for (std::size_t i = 0; i < bones.size(); ++i)
        if (bones[i].name == name) return int(i);
    return -1;
}

EaglSkeleton EaglSkeleton::load(Bytes file) {
    const ElfImage elf = eagl_load_elf(file);
    const Bytes d(elf.data);
    const ElfSymbol* root = find_symbol(elf, "__Skeleton:::");
    if (!root) throw FormatError("EAGL skeleton: no __Skeleton symbol");
    const std::size_t base = root->value;
    EaglSkeleton sk;
    sk.checksum = u32(d, base);
    const std::uint32_t count = u32(d, base + 8);
    if (count == 0 || count > 0xFFFF) throw FormatError("EAGL skeleton: implausible bone count");
    sk.bones.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::size_t p = base + 16 + std::size_t(i) * 0x70;
        EaglBone& b = sk.bones[i];
        b.scale = {f32(d, p), f32(d, p + 4), f32(d, p + 8)};
        b.parent = std::int32_t(u32(d, p + 12));
        if (b.parent < -1 || b.parent >= int(i)) throw FormatError("EAGL skeleton: parent does not precede its child");
        b.bind_rotation = {f32(d, p + 16), f32(d, p + 20), f32(d, p + 24), f32(d, p + 28)};
        b.bind_translation = Vec3{f32(d, p + 32), f32(d, p + 36), f32(d, p + 40)} * kRigToMetres;
        b.mirror = std::int32_t(u32(d, p + 44));
        for (std::size_t k = 0; k < 16; ++k) b.inverse_bind[k] = f32(d, p + 48 + 4 * k);
        for (std::size_t k = 12; k < 15; ++k) b.inverse_bind[k] *= kRigToMetres;
    }
    // `__Bone:::<skeleton>.<bone>`, value = bone index x 16.
    for (const ElfSymbol& s : elf.symbols) {
        const std::string_view name = s.name;
        if (!s.defined || !name.starts_with("__Bone:::")) continue;
        const std::size_t dot = name.rfind('.');
        if (dot == std::string_view::npos || s.value / 16 >= count) continue;
        sk.bones[s.value / 16].name = std::string(name.substr(dot + 1));
    }
    return sk;
}

const EaglClip* EaglBank::find(std::string_view clip_name) const {
    for (const EaglClip& c : clips)
        if (c.name == clip_name) return &c;
    return nullptr;
}

EaglBank EaglBank::load(Bytes dat, Bytes rel) {
    const ElfImage elf = eagl_load_elf(dat, rel);
    const Bytes d(elf.data);
    const ElfSymbol* sym = find_symbol(elf, "__AnimationBank:::");
    if (!sym) throw FormatError("EAGL bank: no __AnimationBank symbol");
    EaglBank bank;
    bank.name = sym->name.substr(sym->name.find(":::") + 3);
    const std::size_t base = sym->value;
    const std::uint32_t count = u32(d, base + 4);
    const std::size_t anims = u32(d, base + 12), names = u32(d, base + 16);

    // `S_<x>` entries are the clips, in file order; an `E_<x>` entry is the event track of `S_<x>`.
    struct EventTrack {
        std::string_view name;
        std::size_t node;
    };
    std::vector<EventTrack> event_tracks;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::string_view name = load_cstr(d, u32(d, names + 4 * i));
        const std::size_t node = u32(d, anims + 4 * i);
        if (name.starts_with("E_")) event_tracks.push_back({name.substr(2), node});
        else bank.clips.push_back(decode_clip(elf, name, node));
    }
    for (const EventTrack& e : event_tracks) {
        const Compound c = read_compound(d, e.node);
        for (EaglClip& clip : bank.clips) {
            if (std::string_view(clip.name).substr(0, 2) != "S_" || std::string_view(clip.name).substr(2) != e.name) continue;
            for (const std::uint32_t sub : c.subs)
                if (u16(d, sub) == 1) decode_events(elf, sub, clip.events);
            std::stable_sort(clip.events.begin(), clip.events.end(),
                             [](const EaglEvent& a, const EaglEvent& b) { return a.frame < b.frame; });
            break;
        }
    }
    return bank;
}

void EaglPose::bind(const EaglSkeleton& s) {
    skeleton = &s;
    rotation.resize(s.bones.size());
    translation.resize(s.bones.size());
    set_bind_pose();
}

void EaglPose::set_bind_pose() {
    if (!skeleton) return;
    for (std::size_t i = 0; i < rotation.size(); ++i) {
        rotation[i] = skeleton->bones[i].bind_rotation;
        translation[i] = skeleton->bones[i].bind_translation;
    }
}

void sample(const EaglClip& clip, float frame, EaglPose& out) {
    out.set_bind_pose();
    const std::size_t bones = out.rotation.size();
    frame = std::clamp(frame, 0.0f, clip.frames > 0 ? float(clip.frames - 1) : 0.0f);

    for (const EaglConstant& c : clip.constants)
        if (c.target.bone < bones) out.translation[c.target.bone][c.target.axis] = c.value;

    for (const EaglQuatChannel& ch : clip.quat_channels) {
        const KeySpan k = find_keys(ch.key_frames, ch.key_count, frame);
        const std::size_t n = ch.bones.size();
        const Quat* a = &ch.values[std::size_t(k.k0) * n];
        const Quat* b = &ch.values[std::size_t(k.k1) * n];
        for (std::size_t i = 0; i < n; ++i) {
            if (ch.bones[i] >= bones) continue;
            // On a key the stored value is used as is (the game does not renormalise).
            out.rotation[ch.bones[i]] = k.t > 0 ? slerp(a[i], b[i], k.t) : a[i];
        }
    }
    for (const EaglFloatChannel& ch : clip.float_channels) {
        const KeySpan k = find_keys(ch.key_frames, ch.key_count, frame);
        const std::size_t n = ch.targets.size();
        const float* a = &ch.values[std::size_t(k.k0) * n];
        const float* b = &ch.values[std::size_t(k.k1) * n];
        for (std::size_t i = 0; i < n; ++i) {
            if (ch.targets[i].bone >= bones) continue;
            out.translation[ch.targets[i].bone][ch.targets[i].axis] = a[i] + (b[i] - a[i]) * k.t;
        }
    }
}

void eagl_blend(const EaglPose& a, const EaglPose& b, float t, EaglPose& out) {
    for (std::size_t i = 0; i < out.rotation.size(); ++i) {
        out.rotation[i] = slerp(a.rotation[i], b.rotation[i], t);
        out.translation[i] = a.translation[i] + (b.translation[i] - a.translation[i]) * t;
    }
}

void eagl_model_matrices(const EaglSkeleton& skeleton, const EaglPose& pose, std::span<Mat4> out) {
    for (std::size_t i = 0; i < skeleton.bones.size(); ++i) {
        Mat4 local = quat_trans_to_mat(pose.rotation[i], pose.translation[i]);
        const Vec3& scale = skeleton.bones[i].scale;
        for (std::size_t c = 0; c < 3; ++c)
            for (std::size_t r = 0; r < 3; ++r) local[c * 4 + r] *= scale[c];
        const int parent = skeleton.bones[i].parent;
        out[i] = parent < 0 ? local : mul(out[std::size_t(parent)], local);
    }
}

void eagl_skin_matrices(const EaglSkeleton& skeleton, std::span<const Mat4> model, std::span<Mat4> out) {
    for (std::size_t i = 0; i < skeleton.bones.size(); ++i) out[i] = mul(model[i], skeleton.bones[i].inverse_bind);
}

EaglPlayer::EaglPlayer(const EaglSkeleton& skeleton) : pose_(skeleton), from_(skeleton), target_(skeleton) {}

void EaglPlayer::start(const EaglClip& clip, bool loop, float fade) {
    from_.rotation = pose_.rotation;  // same sizes: no reallocation
    from_.translation = pose_.translation;
    clip_ = &clip;
    loop_ = loop;
    frame_ = 0;
    next_event_ = 0;
    finished_ = clip.frames <= 1 && !loop;
    fade_total_ = fade_left_ = std::max(fade, 0.0f);
    evaluate();
}

void EaglPlayer::play(const EaglClip& clip, bool loop) { start(clip, loop, 0); }

void EaglPlayer::cross_fade(const EaglClip& clip, bool loop, float seconds) { start(clip, loop, seconds); }

void EaglPlayer::evaluate() {
    if (!clip_) return;
    if (fade_left_ > 0) {
        sample(*clip_, frame_, target_);
        eagl_blend(from_, target_, 1.0f - fade_left_ / fade_total_, pose_);
    } else {
        sample(*clip_, frame_, pose_);
    }
}

void EaglPlayer::fire(float up_to, const EventFn& on_event) {
    while (next_event_ < clip_->events.size() && clip_->events[next_event_].frame <= up_to) {
        if (on_event) on_event(clip_->events[next_event_]);
        ++next_event_;
    }
}

void EaglPlayer::advance(float dt, const EventFn& on_event) {
    if (!clip_) return;
    fade_left_ = std::max(fade_left_ - dt, 0.0f);
    const float last = clip_->frames > 0 ? float(clip_->frames - 1) : 0.0f;
    float next = frame_ + dt * kFramesPerSecond * time_scale_;
    if (next >= last) {
        if (loop_ && last > 0) {
            // The last frame of a loop is the first again, so the period is frames - 1.
            fire(last, on_event);
            next = std::fmod(next, last);
            next_event_ = 0;
        } else {
            next = last;
            finished_ = true;
        }
    }
    frame_ = std::max(next, 0.0f);
    fire(frame_, on_event);
    evaluate();
}

}  // namespace nf
