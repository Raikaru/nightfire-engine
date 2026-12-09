#include "assets/eagl_model.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <unordered_map>

#include "assets/ssh_texture.hpp"

namespace nf {
namespace {

constexpr float kRigToMetres = 0.1f;
constexpr std::size_t kModelScale = 0x4c, kModelBboxMin = 0x6c, kModelBboxMax = 0x7c, kModelDrawList = 0xcc,
                      kModelSkeletonChecksum = 0xd8;
constexpr std::string_view kTextureDir = "data\\actors\\textures\\";

std::uint32_t u32(Bytes d, std::size_t o) { return load<std::uint32_t>(d, o); }
std::uint16_t u16(Bytes d, std::size_t o) { return load<std::uint16_t>(d, o); }
float f32(Bytes d, std::size_t o) { return load<float>(d, o); }
float bits_to_float(std::uint32_t w) {
    float f;
    std::memcpy(&f, &w, 4);
    return f;
}

struct Influence {
    std::uint8_t bone;
    float weight;
};
using WeightRow = std::array<Influence, 3>;  // unused entries have weight 0

// VU state that stays loaded from one packet to the next.
struct VuState {
    const std::string* texture = nullptr;
    std::vector<std::uint32_t> palette;  // skeleton bone index per palette entry
    std::vector<WeightRow> weights;
};

// One VIF UNPACK of a geometry packet.
struct Unpack {
    std::uint32_t address = 0;  // VU address, low 10 bits of the immediate
    bool tops = false;          // relative to TOPS (immediate bit 15)
    std::uint32_t components = 0, bits = 0, count = 0;
    std::size_t data = 0;
};

class Loader {
public:
    explicit Loader(const ElfImage& elf) : elf_(elf), d_(elf.data) {
        for (const ElfReloc& r : elf.relocs) reloc_[r.offset] = r.symbol;
        for (const ElfSymbol& s : elf.symbols) {
            if (!s.defined) continue;
            const std::string_view name = s.name;
            const std::size_t sep = name.find(":::");
            if (sep == std::string_view::npos) continue;
            if (name.starts_with("__EAGL::TAR")) tars_[s.value] = std::string(name.substr(sep + 3));
            else if (name.starts_with("__Model:::") && !have_model_) {
                have_model_ = true;
                model_offset_ = s.value;
                out_.name = std::string(name.substr(sep + 3));
            }
        }
        if (!have_model_) throw FormatError("EAGL model: no __Model symbol");
    }

    EaglModel run() {
        const std::size_t mo = model_offset_;
        for (std::size_t c = 0; c < 3; ++c) {
            scale_[c] = f32(d_, mo + kModelScale + 4 * c);
            out_.bbox_min[c] = f32(d_, mo + kModelBboxMin + 4 * c) * kRigToMetres;
            out_.bbox_max[c] = f32(d_, mo + kModelBboxMax + 4 * c) * kRigToMetres;
        }
        out_.skeleton_checksum = u32(d_, mo + kModelSkeletonChecksum);

        // Draw list: {0xA0000000, 0, words}, then `words` words of records: {0xA000FFFF, chain*} draws a packet,
        // anything else is a three-word sub-list header ({0xA0000001, 0, n} in every actor model).
        const std::size_t list = u32(d_, mo + kModelDrawList);
        if (u32(d_, list) != 0xA0000000) throw FormatError("EAGL model: draw list header missing");
        const std::size_t end = list + 12 + 4 * std::size_t(u32(d_, list + 8));
        for (std::size_t o = list + 12; o < end;) {
            if (u32(d_, o) == 0xA000FFFF) {
                packet(u32(d_, o + 4));
                o += 8;
            } else {
                o += 12;
            }
        }
        if (out_.meshes.empty()) throw FormatError("EAGL model: no geometry");
        return std::move(out_);
    }

private:
    const std::string* symbol_at(std::size_t offset) const {
        const auto it = reloc_.find(std::uint32_t(offset));
        return it == reloc_.end() ? nullptr : &elf_.symbols[it->second].name;
    }

    // chain -> {GeoPrim*, 0}; GeoPrim = {command list*, ...}; the command list ends where the GeoPrim starts.
    void packet(std::size_t chain) {
        const std::size_t geoprim = u32(d_, chain), commands = u32(d_, geoprim);
        const std::string* texture = nullptr;
        std::vector<std::uint32_t> palette;
        std::optional<std::size_t> geometry;
        for (std::size_t o = commands; o + 8 <= geoprim; o += 4) {
            const std::uint32_t op = u32(d_, o) >> 24;
            const std::string* target = symbol_at(o + 4);
            if (!target) continue;
            if (op == 0x03) {
                // Texture: the relocated word is the TAR offset with a 0x40000000 flag.
                const auto it = tars_.find(u32(d_, o + 4) & 0x0FFFFFFF);
                if (it != tars_.end()) texture = &it->second;
            } else if (op == 0x0B && target->ends_with("EAGLAnimationBuffer")) {
                // Bone palette: count, pointer to u32 skeleton bone indices.
                const std::uint32_t count = u32(d_, o + 8);
                const std::size_t list = u32(d_, o + 12);
                if (count > 256) throw FormatError("EAGL model: implausible bone palette");
                palette.resize(count);
                for (std::uint32_t i = 0; i < count; ++i) palette[i] = u32(d_, list + 4 * std::size_t(i));
            } else if (op == 0x04 && elf_.is_pointer(o + 4)) {
                // Geometry: pointer to a DMA `call` tag whose address is the `ret` tag heading the VIF stream.
                std::size_t tag = u32(d_, o + 4);
                for (int hop = 0; hop < 4; ++hop) {
                    const std::uint32_t id = u32(d_, tag) & 0xFFFF0000;
                    if (id == 0x60000000) {
                        geometry = tag;
                        break;
                    }
                    if (id != 0x50000000) break;
                    tag = u32(d_, tag + 4);
                }
            }
        }
        if (texture) state_.texture = texture;
        if (!palette.empty()) state_.palette = std::move(palette);
        if (geometry) decode(*geometry);
    }

    void decode(std::size_t tag) {
        // The VIF stream starts in the upper half of the tag and runs for qwc quadwords after it.
        const std::size_t end = tag + 16 + std::size_t(u32(d_, tag) & 0xFFFF) * 16;
        if (end > d_.size()) throw FormatError("EAGL model: geometry packet past end of data");
        std::vector<Unpack> unpacks;
        for (std::size_t pos = tag + 8; pos + 4 <= end;) {
            const std::uint32_t w = u32(d_, pos);
            const std::uint32_t cmd = (w >> 24) & 0x7F, num = (w >> 16) & 0xFF, imm = w & 0xFFFF;
            pos += 4;
            if (cmd >= 0x60) {
                static constexpr std::uint32_t kBits[4] = {32, 16, 8, 5};
                Unpack u;
                u.components = ((cmd >> 2) & 3) + 1;
                u.bits = kBits[cmd & 3];
                u.count = num ? num : 256;
                u.address = imm & 0x3FF;
                u.tops = (imm >> 15) != 0;
                u.data = pos;
                pos += ((std::size_t(u.count) * u.components * u.bits + 7) / 8 + 3) & ~std::size_t(3);
                if (pos > end) throw FormatError("EAGL model: UNPACK runs past its packet");
                unpacks.push_back(u);
            } else if (cmd == 0x20) {  // STMASK
                pos += 4;
            } else if (cmd == 0x30 || cmd == 0x31) {  // STROW / STCOL
                pos += 16;
            }
        }
        const auto find = [&](std::uint32_t address, bool tops, std::uint32_t components,
                              std::uint32_t bits) -> const Unpack* {
            for (const Unpack& u : unpacks)
                if (u.address == address && u.tops == tops && u.components == components && u.bits == bits) return &u;
            return nullptr;
        };

        // Header {strip-ordered output vertices, unique vertices, palette size, weight rows}.
        const Unpack* header = find(0x00, true, 4, 32);
        if (!header) throw FormatError("EAGL model: geometry packet without header");
        const std::uint32_t nout = u32(d_, header->data), nv = u32(d_, header->data + 4),
                            nw = u32(d_, header->data + 12);

        // Weight table at absolute VU address 4: rows of three float words whose low byte is palette index x 4.
        // A packet without one (or with one of another size) keeps the table already loaded.
        if (const Unpack* table = find(0x04, false, 4, 32); table && table->count == nw) {
            state_.weights.assign(nw, WeightRow{});
            for (std::uint32_t r = 0; r < nw; ++r) {
                std::size_t n = 0;
                for (std::size_t k = 0; k < 3; ++k) {
                    const std::uint32_t w = u32(d_, table->data + 16 * std::size_t(r) + 4 * k);
                    if (!w) continue;
                    const std::size_t entry = (w & 0xFF) / 4;
                    if (entry >= state_.palette.size()) throw FormatError("EAGL model: weight outside the bone palette");
                    const std::uint32_t bone = state_.palette[entry];
                    if (bone > 0xFF) throw FormatError("EAGL model: bone index out of range");
                    state_.weights[r][n++] = {std::uint8_t(bone), bits_to_float(w & 0xFFFFFF00)};
                    out_.bone_count = std::max(out_.bone_count, bone + 1);
                }
            }
        }

        const Unpack* positions = find(0x30, true, 4, 16);
        const Unpack* texcoords = find(0x60, true, 4, 16);
        const Unpack* normals = find(0x90, true, 4, 32);
        if (!positions || !texcoords || !normals || positions->count != nv || texcoords->count != nv ||
            normals->count != nv)
            throw FormatError("EAGL model: vertex streams do not match the packet header");

        const std::string empty;
        const std::string& texture = state_.texture ? *state_.texture : empty;
        if (out_.meshes.empty() || out_.meshes.back().texture != texture ||
            out_.meshes.back().vertices.size() + nv > 0xFFFF) {
            EaglMesh mesh;
            mesh.texture = texture;
            // "tar_<slot>_<n>"
            if (texture.starts_with("tar_") && texture.size() >= 8) mesh.slot = texture.substr(4, 4);
            out_.meshes.push_back(std::move(mesh));
        }
        EaglMesh& mesh = out_.meshes.back();
        const std::size_t base = mesh.vertices.size();

        // Unique vertices, and the strip-ordered output list each is copied into (two slots, equal if used once).
        std::vector<std::int32_t> output(nout, -1);
        for (std::uint32_t i = 0; i < nv; ++i) {
            EaglVertex v;
            const std::size_t p = positions->data + 8 * std::size_t(i), t = texcoords->data + 8 * std::size_t(i),
                              n = normals->data + 16 * std::size_t(i);
            for (std::size_t c = 0; c < 3; ++c) {
                v.position[c] = (float(u16(d_, p + 2 * c)) - 32768.0f) / 65536.0f * scale_[c] * kRigToMetres;
                v.normal[c] = f32(d_, n + 4 * c) * scale_[c] * 128.0f;
            }
            v.uv = {float(load<std::int16_t>(d_, t)) / 4096.0f, float(load<std::int16_t>(d_, t + 2)) / 4096.0f};
            const std::uint32_t row = u32(d_, n + 12) / 7;
            if (row >= state_.weights.size()) throw FormatError("EAGL model: vertex names a missing weight row");
            for (std::size_t k = 0; k < 3; ++k) {
                v.bone[k] = state_.weights[row][k].bone;
                v.weight[k] = state_.weights[row][k].weight;
            }
            mesh.vertices.push_back(v);
            for (std::size_t k = 0; k < 2; ++k) {
                const std::uint32_t slot = u16(d_, t + 4 + 2 * k) / 3u;
                if (slot >= nout || (output[slot] >= 0 && output[slot] != std::int32_t(i)))
                    throw FormatError("EAGL model: bad output slot");
                output[slot] = std::int32_t(i);
            }
        }
        if (std::find(output.begin(), output.end(), -1) != output.end())
            throw FormatError("EAGL model: output slot left unfilled");

        // Cumulative strip ends (byte / 3, zero = unused) at 0x2d..0x2f, then one strip up to nout.
        std::vector<std::uint32_t> ends;
        for (std::uint32_t address = 0x2d; address <= 0x2f; ++address) {
            const Unpack* u = find(address, true, 4, 8);
            if (!u) throw FormatError("EAGL model: strip ends missing");
            for (std::size_t k = 0; k < 4; ++k)
                if (const std::uint8_t b = load<std::uint8_t>(d_, u->data + k)) ends.push_back(b / 3u);
        }
        ends.push_back(nout);
        std::uint32_t begin = 0;
        for (const std::uint32_t strip_end : ends) {
            if (strip_end <= begin) continue;
            if (strip_end > nout) throw FormatError("EAGL model: strip end past the output list");
            strip(mesh, base, output, begin, strip_end);
            begin = strip_end;
        }
        ++out_.packets;
    }

    // Triangles of one strip. Inside a strip the triangles alternate properly, but nothing in the packet says
    // which way the first one faces, so the strip is oriented by a vote against the stored vertex normals.
    void strip(EaglMesh& mesh, std::size_t base, const std::vector<std::int32_t>& output, std::uint32_t begin,
               std::uint32_t end) {
        struct Tri {
            std::uint16_t a, b, c;
            bool outward;
        };
        std::vector<Tri> tris;
        int vote = 0;
        for (std::uint32_t k = begin; k + 2 < end; ++k) {
            std::size_t a = base + std::size_t(output[k]), b = base + std::size_t(output[k + 1]);
            const std::size_t c = base + std::size_t(output[k + 2]);
            if ((k - begin) & 1) std::swap(a, b);
            if (a == b || b == c || a == c) continue;
            const EaglVertex &va = mesh.vertices[a], &vb = mesh.vertices[b], &vc = mesh.vertices[c];
            const Vec3 face = cross(vb.position - va.position, vc.position - va.position);
            const bool outward = dot(face, va.normal + vb.normal + vc.normal) > 0;
            vote += outward ? 1 : -1;
            tris.push_back({std::uint16_t(a), std::uint16_t(b), std::uint16_t(c), outward});
        }
        const bool flip = vote < 0;
        for (const Tri& t : tris) {
            mesh.indices.push_back(flip ? t.b : t.a);
            mesh.indices.push_back(flip ? t.a : t.b);
            mesh.indices.push_back(t.c);
            if (t.outward == flip) ++out_.misoriented_triangles;
        }
    }

    const ElfImage& elf_;
    Bytes d_;
    std::unordered_map<std::uint32_t, std::uint32_t> reloc_;  // data offset -> symbol index
    std::unordered_map<std::uint32_t, std::string> tars_;     // TAR object offset -> name after ":::"
    bool have_model_ = false;
    std::size_t model_offset_ = 0;
    std::array<float, 3> scale_{};  // quantisation range per axis, rig units
    VuState state_;
    EaglModel out_;
};

std::string lower(std::string_view s) {
    std::string r(s);
    for (char& c : r) c = char(std::tolower(static_cast<unsigned char>(c)));
    return r;
}

std::vector<std::uint8_t> read_member(BigArchive& archive, const std::string& path) {
    const BigEntry* entry = archive.find(path);
    return entry ? archive.read(*entry) : std::vector<std::uint8_t>{};
}

}  // namespace

std::size_t EaglModel::vertex_count() const {
    std::size_t n = 0;
    for (const EaglMesh& m : meshes) n += m.vertices.size();
    return n;
}

std::size_t EaglModel::triangle_count() const {
    std::size_t n = 0;
    for (const EaglMesh& m : meshes) n += m.indices.size() / 3;
    return n;
}

EaglModel EaglModel::load(Bytes dat, Bytes rel) {
    const ElfImage elf = eagl_load_elf(dat, rel);
    try {
        return Loader(elf).run();
    } catch (const std::out_of_range&) {  // ElfImage::is_pointer on a wild offset
        throw FormatError("EAGL model: pointer outside the data section");
    }
}

void eagl_skin_mesh(const EaglMesh& mesh, std::span<const Mat4> skin, std::span<Vec3> positions,
                    std::span<Vec3> normals) {
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const EaglVertex& v = mesh.vertices[i];
        Vec3 p{}, n{};
        for (std::size_t k = 0; k < 3; ++k) {
            const float w = v.weight[k];
            if (w == 0) continue;
            const Mat4& m = skin[v.bone[k]];
            p += transform_point(m, v.position) * w;
            n += Vec3{m[0] * v.normal[0] + m[4] * v.normal[1] + m[8] * v.normal[2],
                      m[1] * v.normal[0] + m[5] * v.normal[1] + m[9] * v.normal[2],
                      m[2] * v.normal[0] + m[6] * v.normal[1] + m[10] * v.normal[2]} * w;
        }
        positions[i] = p;
        if (!normals.empty()) normals[i] = n;
    }
}

const std::string& EaglActorDesc::texture_for(std::string_view slot) const {
    static const std::string none;
    if (slot == "hhhh") return head;
    if (slot == "tttt") return torso;
    if (slot == "bbbb") return body;
    return none;
}

std::optional<EaglActorDesc> parse_actor_string(std::string_view text) {
    std::vector<std::string_view> fields;
    for (std::size_t begin = 0;;) {
        const std::size_t dot_at = text.find('.', begin);
        fields.push_back(text.substr(begin, dot_at == std::string_view::npos ? dot_at : dot_at - begin));
        if (dot_at == std::string_view::npos) break;
        begin = dot_at + 1;
    }
    if (fields.size() != 4 && fields.size() != 5) return std::nullopt;
    const auto number = [](std::string_view s, int& out) {
        const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
        return r.ec == std::errc() && r.ptr == s.data() + s.size();
    };
    EaglActorDesc desc;
    int percent = 0;
    if (!number(fields.front(), desc.skeleton) || !number(fields.back(), percent)) return std::nullopt;
    desc.model = std::string(fields[1]);
    if (fields.size() == 5) {
        desc.head = std::string(fields[2]);
        desc.torso = std::string(fields[3]);
    } else {
        desc.body = std::string(fields[2]);
    }
    desc.scale = float(percent) / 100.0f;
    return desc;
}

EaglActorDesc guess_actor(std::string_view model_name, const BigArchive& archive) {
    std::string model = lower(model_name);
    while (!model.empty() && std::isdigit(static_cast<unsigned char>(model.back()))) model.pop_back();  // LOD digit
    std::vector<std::string> files;  // texture file names without directory and extension
    for (const BigEntry& e : archive.entries()) {
        const std::string path = lower(e.path);
        if (path.starts_with(kTextureDir) && path.ends_with(".ssh"))
            files.push_back(path.substr(kTextureDir.size(), path.size() - kTextureDir.size() - 4));
    }
    // The file called `prefix` + stem, else the shortest one that starts with it, else the same with the stem cut
    // one character at a time.
    const auto closest = [&](std::string_view prefix, std::string stem) -> std::string {
        for (; !stem.empty(); stem.pop_back()) {
            const std::string want = std::string(prefix) + stem;
            const std::string* best = nullptr;
            for (const std::string& f : files)
                if (f.starts_with(want) && (!best || f.size() < best->size())) best = &f;
            if (best) return *best;
        }
        return {};
    };
    EaglActorDesc desc;
    desc.model = model;
    const std::string stem = model.size() > 2 && model[1] == '_' ? model.substr(2) : model;
    if (model.starts_with("h_") || model.starts_with("c_")) {
        desc.head = closest("h_", stem);
        desc.torso = closest("t_", stem);
    }
    desc.body = closest("b_", stem);
    if (model.starts_with("p_f")) desc.skeleton = 1;
    return desc;
}

int pick_skeleton(std::span<const EaglSkeleton> skeletons, const EaglModel& model, int preferred) {
    const auto fits = [&](const EaglSkeleton& s) {
        return (s.checksum & 0xFFFF) == (model.skeleton_checksum & 0xFFFF) && s.bones.size() >= model.bone_count;
    };
    if (preferred >= 0 && std::size_t(preferred) < skeletons.size() && fits(skeletons[std::size_t(preferred)]))
        return preferred;
    for (std::size_t i = 0; i < skeletons.size(); ++i)
        if (fits(skeletons[i])) return int(i);
    return -1;
}

std::optional<EaglSkeleton> load_skeleton_for(BigArchive& archive, const EaglModel& model, int preferred,
                                              int* number) {
    std::vector<EaglSkeleton> skeletons;
    for (int n = 0;; ++n) {
        const auto file = read_member(archive, "data\\actors\\skeleton\\" + std::to_string(n) + "skel.o");
        if (file.empty()) break;
        skeletons.push_back(EaglSkeleton::load(file));
    }
    const int pick = pick_skeleton(skeletons, model, preferred);
    if (pick < 0) return std::nullopt;
    if (number) *number = pick;
    return std::move(skeletons[std::size_t(pick)]);
}

std::vector<EaglTexture> load_actor_textures(BigArchive& archive, const EaglModel& model, const EaglActorDesc& desc) {
    std::vector<EaglTexture> out(model.meshes.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        EaglTexture& t = out[i];
        t.file = desc.texture_for(model.meshes[i].slot);
        if (t.file.empty()) continue;
        // The same sheet again (a model whose packets return to an earlier texture): copy instead of re-reading.
        const auto earlier = std::find_if(out.begin(), out.begin() + std::ptrdiff_t(i),
                                          [&](const EaglTexture& e) { return e.file == t.file; });
        if (earlier != out.begin() + std::ptrdiff_t(i)) {
            t = *earlier;
            continue;
        }
        const auto file = read_member(archive, std::string(kTextureDir) + t.file + ".ssh");
        if (file.empty()) continue;
        SshFile sheet = parse_ssh(file);
        if (sheet.images.empty()) continue;
        SshImage& image = sheet.images.front();
        t.width = image.width;
        t.height = image.height;
        t.rgba = std::move(image.rgba);
    }
    return out;
}

}  // namespace nf
