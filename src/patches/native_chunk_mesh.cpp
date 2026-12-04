#include "native_chunk_mesh.h"
#include "native_chunk_prune.h"
#include <algorithm>
#include <array>
#ifdef OPENSHIM_NATIVE_CHUNK_PHASES
#include <chrono>
#endif
#include <cmath>
#include <cstring>
#include <map>
#include <new>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>

namespace BZROpenShim::NativeChunks
{
namespace
{
using Bytes = std::vector<uint8_t>;
// Keep the canonical stock geometry shared with the renderer without bringing
// its live Ogre ABI into this engine-independent serializer.
struct OgreVector3
{
    float x, y, z;
};
#include "chunk_proxy_generic_meshes.inl"
static_assert(kChunk1MeshBytes && kChunk2MeshBytes && kChunk1MeshFnv1a && kChunk2MeshFnv1a);
struct Reader
{
    const Bytes &b;
    size_t p, end;
    void need(size_t n) const
    {
        if (p > end || n > end - p)
            throw std::runtime_error("truncated Ogre chunk");
    }
    template <class T> T get()
    {
        need(sizeof(T));
        T v;
        std::memcpy(&v, b.data() + p, sizeof(T));
        p += sizeof(T);
        return v;
    }
    std::string line()
    {
        std::string s;
        while (true)
        {
            char c = get<char>();
            if (c == '\n')
                return s;
            if (s.size() >= 1024)
                throw std::runtime_error("oversized Ogre string");
            s += c;
        }
    }
    Reader chunk(uint16_t &id)
    {
        const size_t start = p;
        id = get<uint16_t>();
        uint32_t n = get<uint32_t>();
        if (n < 6)
            throw std::runtime_error("invalid Ogre chunk length");
        need(n - 6);
        p = start + n;
        return {b, start + 6, p};
    }
};
template <class T> void put(Bytes &b, T v)
{
    const auto *p = reinterpret_cast<const uint8_t *>(&v);
    b.insert(b.end(), p, p + sizeof(T));
}
void line(Bytes &b, const std::string &s)
{
    b.insert(b.end(), s.begin(), s.end());
    b.push_back('\n');
}
void chunk(Bytes &b, uint16_t id, const Bytes &data)
{
    put(b, id);
    put(b, static_cast<uint32_t>(data.size() + 6));
    b.insert(b.end(), data.begin(), data.end());
}
Reader header(const Bytes &b, bool mesh)
{
    Reader r{b, 0, b.size()};
    if (r.get<uint16_t>() != 0x1000)
        throw std::runtime_error("unsupported Ogre endianness");
    auto v = r.line();
    if (mesh && v != "[MeshSerializer_v1.8]" && v != "[MeshSerializer_v1.100]" && v != "[MeshSerializer_v1.41]")
        throw std::runtime_error("unsupported Ogre mesh version");
    if (!mesh && v != "[Serializer_v1.80]" && v != "[Serializer_v1.10]")
        throw std::runtime_error("unsupported Ogre skeleton version");
    return r;
}
struct Element
{
    uint16_t source, type, semantic, offset, index;
};
struct Buffer
{
    uint16_t stride;
    Bytes data;
};
struct Geometry
{
    uint32_t count = 0;
    std::vector<Element> elements;
    std::map<uint16_t, Buffer> buffers;
};
struct Assignment
{
    uint32_t vertex;
    uint16_t bone;
    float weight;
};
struct Sub
{
    std::string material;
    bool shared = false;
    uint16_t operation = 4;
    Geometry geometry;
    std::vector<uint32_t> indices;
    std::vector<Assignment> assignments;
};
struct Model
{
    Geometry geometry;
    std::vector<Assignment> assignments;
    std::vector<Sub> subs;
    std::string skeleton;
};
// Ogre's MeshSerializer reads chunks sequentially by content and uses the
// declared lengths only to skip chunks it does not know. Some exporters'
// v1.100/v1.8 lengths are a few bytes off, which Ogre tolerates, so parse
// the same way: known chunks by their contents, children while their IDs fit.
struct Head
{
    uint16_t id;
    uint32_t size;
    size_t start;
};
bool nextHead(Reader &r, Head &h)
{
    if (r.p > r.end || r.end - r.p < 6)
        return false;
    h.start = r.p;
    h.id = r.get<uint16_t>();
    h.size = r.get<uint32_t>();
    return true;
}
void rewind(Reader &r, const Head &h)
{
    r.p = h.start;
}
Geometry geometry(Reader &r, bool copy)
{
    Geometry g;
    g.count = r.get<uint32_t>();
    if (g.count > 1000000)
        throw std::runtime_error("oversized vertex count");
    Head h;
    while (nextHead(r, h))
    {
        if (h.id == 0x5100)
        {
            Head e;
            while (nextHead(r, e))
            {
                if (e.id != 0x5110)
                {
                    rewind(r, e);
                    break;
                }
                g.elements.push_back({r.get<uint16_t>(), r.get<uint16_t>(), r.get<uint16_t>(), r.get<uint16_t>(),
                                      r.get<uint16_t>()});
                if (g.elements.size() > 64)
                    throw std::runtime_error("oversized vertex declaration");
            }
        }
        else if (h.id == 0x5200)
        {
            auto source = r.get<uint16_t>();
            auto stride = r.get<uint16_t>();
            Head d;
            if (!nextHead(r, d) || d.id != 0x5210 || stride == 0 || stride > 4096)
                throw std::runtime_error("invalid vertex buffer");
            const size_t n = static_cast<size_t>(g.count) * stride;
            r.need(n);
            Buffer buffer{stride, {}};
            if (copy)
                buffer.data.assign(r.b.begin() + r.p, r.b.begin() + r.p + n);
            if (!g.buffers.emplace(source, std::move(buffer)).second)
                throw std::runtime_error("duplicate vertex buffer source");
            r.p += n;
        }
        else
        {
            rewind(r, h);
            break;
        }
    }
    return g;
}
Assignment assignment(Reader &r)
{
    return {r.get<uint32_t>(), r.get<uint16_t>(), r.get<float>()};
}
Sub submesh(Reader &r, bool copy)
{
    Sub s;
    s.material = r.line();
    s.shared = r.get<uint8_t>() != 0;
    auto count = r.get<uint32_t>();
    bool wide = r.get<uint8_t>() != 0;
    if (count > 3000000)
        throw std::runtime_error("oversized index count");
    r.need(static_cast<size_t>(count) * (wide ? 4 : 2));
    s.indices.reserve(count);
    for (uint32_t i = 0; i < count; ++i)
        s.indices.push_back(wide ? r.get<uint32_t>() : r.get<uint16_t>());
    Head h;
    if (!s.shared)
    {
        if (!nextHead(r, h) || h.id != 0x5000)
            throw std::runtime_error("missing submesh geometry");
        s.geometry = geometry(r, copy);
    }
    while (nextHead(r, h))
    {
        if (h.id == 0x4010)
            s.operation = r.get<uint16_t>();
        else if (h.id == 0x4100)
            s.assignments.push_back(assignment(r));
        else if (h.id == 0x4200)
        {
            r.line();
            r.line();
        }
        else
        {
            rewind(r, h);
            break;
        }
    }
    return s;
}
// `copy` false walks the same structure without copying vertex data, for a
// cache hit that only needs the skeleton link.
Model model(const Bytes &b, bool copy = true)
{
    auto r = header(b, true);
    Head h;
    if (!nextHead(r, h) || h.id != 0x3000)
        throw std::runtime_error("missing Ogre mesh");
    // Lengths are not trusted: shipped Resurgence/stock exports over- and
    // under-declare the root by up to 17 bytes, and Ogre ignores them.
    r.get<uint8_t>();
    Model m;
    // Ogre writes shared geometry, submeshes, the skeleton link and mesh
    // bone assignments, then always at least the bounds chunk. Stopping at
    // a known trailing chunk proves everything consumed here is complete,
    // without trusting a possibly mis-sized length to skip it.
    bool complete = false;
    while (nextHead(r, h))
    {
        if (h.id == 0x5000)
            m.geometry = geometry(r, copy);
        else if (h.id == 0x4000)
        {
            m.subs.push_back(submesh(r, copy));
            if (m.subs.size() > 1024)
                throw std::runtime_error("oversized submesh count");
        }
        else if (h.id == 0x6000)
            m.skeleton = r.line();
        else if (h.id == 0x7000)
            m.assignments.push_back(assignment(r));
        else if (h.id >= 0x8000 && h.id <= 0xE000 && (h.id & 0x0FFF) == 0)
        {
            // LOD, bounds, submesh names, edge lists, poses, animations or
            // extremes. Bounds is fixed-size, so check its body as well.
            if (h.id == 0x9000)
                r.need(28);
            complete = true;
            break;
        }
        else
            throw std::runtime_error("unexpected Ogre mesh chunk");
    }
    if (m.subs.empty())
        throw std::runtime_error("mesh has no submeshes");
    if (!complete)
        throw std::runtime_error("truncated Ogre mesh (no trailing chunks)");
    return m;
}
using V = std::array<float, 3>;
using Q = std::array<float, 4>;
V add(V a, V b)
{
    for (int i = 0; i < 3; ++i)
        a[i] += b[i];
    return a;
}
V mul(V a, V b)
{
    for (int i = 0; i < 3; ++i)
        a[i] *= b[i];
    return a;
}
Q product(Q a, Q b)
{
    return {
        a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3], a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2],
        a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1], a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0]};
}
V rotate(Q q, V v)
{
    auto x = product(product(q, {0, v[0], v[1], v[2]}), {q[0], -q[1], -q[2], -q[3]});
    return {x[1], x[2], x[3]};
}
struct Bone
{
    std::string name;
    int parent = -1;
    V pos{}, scale{1, 1, 1};
    Q ori{1, 0, 0, 0};
    int state = 0;
};
std::map<uint16_t, Bone> bones(const Bytes &b)
{
    auto r = header(b, false);
    std::map<uint16_t, Bone> out;
    while (r.p < r.end)
    {
        const size_t start = r.p;
        uint16_t id = r.get<uint16_t>();
        auto size = r.get<uint32_t>();
        if (size < 6)
            throw std::runtime_error("invalid skeleton chunk");
        if (id == 0x2000)
        {
            Bone x;
            const size_t nameStart = r.p;
            x.name = r.line();
            const size_t nameBytes = r.p - nameStart;
            auto handle = r.get<uint16_t>();
            x.pos = {r.get<float>(), r.get<float>(), r.get<float>()};
            // Ogre Serializer::writeObject(Quaternion) writes x,y,z,w,
            // while our quaternion arithmetic uses w,x,y,z. Treating the
            // serialized identity as w-first rotates child pivots by 180
            // degrees and makes detached geometry orbit the wrong origin.
            const float qx = r.get<float>(), qy = r.get<float>(), qz = r.get<float>(), qw = r.get<float>();
            x.ori = {qw, qx, qy, qz};
            // Ogre skeleton bone lengths historically omit the variable name.
            const size_t end = start + size + nameBytes;
            if (end > b.size() || r.p > end)
                throw std::runtime_error("invalid skeleton bone");
            if (end - r.p == 12)
                x.scale = {r.get<float>(), r.get<float>(), r.get<float>()};
            else if (end != r.p)
                throw std::runtime_error("unsupported bone layout");
            if (!out.emplace(handle, std::move(x)).second)
                throw std::runtime_error("duplicate bone handle");
        }
        else
        {
            r.need(size - 6);
            auto end = r.p + size - 6;
            if (id == 0x3000)
            {
                auto h = r.get<uint16_t>();
                auto parent = r.get<uint16_t>();
                out[h].parent = parent;
            }
            r.p = end;
        }
        if (out.size() > 4096)
            throw std::runtime_error("oversized skeleton");
    }
    return out;
}
void derive(uint16_t id, std::map<uint16_t, Bone> &bs, int depth = 0)
{
    auto &b = bs.at(id);
    if (b.state == 2)
        return;
    if (b.state == 1 || depth > 128)
        throw std::runtime_error("cyclic skeleton");
    b.state = 1;
    if (b.parent >= 0)
    {
        auto p = bs.find(static_cast<uint16_t>(b.parent));
        if (p == bs.end())
            throw std::runtime_error("missing parent bone");
        derive(p->first, bs, depth + 1);
        b.pos = add(p->second.pos, rotate(p->second.ori, mul(p->second.scale, b.pos)));
        b.ori = product(p->second.ori, b.ori);
        b.scale = mul(p->second.scale, b.scale);
    }
    b.state = 2;
}
// unweightedToRoot: chunk extraction gives an unweighted face to the unique
// skeleton root; the gib split skips it, as scripts/export_gib_payloads.py does.
std::vector<int> triangleOwners(const Sub &sub, const Model &model, const std::map<uint16_t, Bone> &bones,
                                bool unweightedToRoot = true)
{
    if (sub.operation != 4)
        throw std::runtime_error("unsupported primitive operation");
    if (sub.indices.size() % 3)
        throw std::runtime_error("incomplete triangle list");
    const auto &g = sub.shared ? model.geometry : sub.geometry;
    const auto &assignments = sub.shared ? model.assignments : sub.assignments;
    // Per-vertex (bone, summed weight) lists, bones ascending, in CSR form.
    // Equal-bone weights are summed in assignment order, exactly as the old
    // per-vertex std::map did, so the float totals are bit-identical.
    struct Influence
    {
        uint16_t bone;
        float weight;
    };
    std::vector<uint8_t> knownBone(bones.empty() ? 0 : static_cast<size_t>(bones.rbegin()->first) + 1, 0);
    for (const auto &entry : bones)
        knownBone[entry.first] = 1;
    std::vector<uint32_t> start(static_cast<size_t>(g.count) + 1, 0);
    for (const auto &a : assignments)
    {
        if (a.vertex >= g.count || !std::isfinite(a.weight) || a.weight < 0 || a.bone >= knownBone.size() ||
            !knownBone[a.bone])
            throw std::runtime_error("invalid bone assignment vertex=" + std::to_string(a.vertex) + "/" +
                                     std::to_string(g.count) + " bone=" + std::to_string(a.bone) +
                                     " weight=" + std::to_string(a.weight));
        if (a.weight > 0)
            ++start[a.vertex + 1];
    }
    for (size_t v = 0; v < g.count; ++v)
        start[v + 1] += start[v];
    std::vector<Influence> raw(start[g.count]);
    {
        std::vector<uint32_t> fill(start.begin(), start.end() - 1);
        for (const auto &a : assignments)
            if (a.weight > 0)
                raw[fill[a.vertex]++] = {a.bone, a.weight};
    }
    std::vector<Influence> merged;
    merged.reserve(raw.size());
    std::vector<uint32_t> first(static_cast<size_t>(g.count) + 1, 0);
    for (uint32_t v = 0; v < g.count; ++v)
    {
        const size_t begin = start[v], end = start[v + 1];
        // Stable insertion sort by bone: ties keep assignment order.
        for (size_t i = begin + 1; i < end; ++i)
        {
            const Influence x = raw[i];
            size_t j = i;
            for (; j > begin && raw[j - 1].bone > x.bone; --j)
                raw[j] = raw[j - 1];
            raw[j] = x;
        }
        for (size_t i = begin; i < end; ++i)
        {
            if (i > begin && raw[i].bone == raw[i - 1].bone)
                merged.back().weight += raw[i].weight;
            else
                merged.push_back({raw[i].bone, 0.0f + raw[i].weight});
        }
        first[v + 1] = static_cast<uint32_t>(merged.size());
    }
    int root = -1;
    for (const auto &[id, b] : bones)
        if (b.parent < 0)
        {
            if (root >= 0)
            {
                root = -1;
                break;
            }
            root = id;
        }
    std::vector<int> owners;
    owners.reserve(sub.indices.size() / 3);
    std::vector<uint16_t> candidates;
    for (size_t i = 0; i < sub.indices.size(); i += 3)
    {
        const uint32_t vertex[3] = {sub.indices[i], sub.indices[i + 1], sub.indices[i + 2]};
        candidates.clear();
        for (size_t j = 0; j < 3; ++j)
        {
            if (vertex[j] >= g.count)
                throw std::runtime_error("invalid triangle index");
            for (uint32_t k = first[vertex[j]]; k < first[vertex[j] + 1]; ++k)
                candidates.push_back(merged[k].bone);
        }
        std::sort(candidates.begin(), candidates.end());
        candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
        int owner = unweightedToRoot ? root : -1;
        float best = 0;
        // A triangle is emitted exactly once. Aggregate weights preserve seam
        // faces between rigid groups and avoid duplicating soft-skinned faces.
        // Ascending handles give deterministic ties. Unweighted faces use the
        // unique skeleton root when present, never fabricated debris.
        for (const uint16_t id : candidates)
        {
            float score = 0;
            for (size_t j = 0; j < 3; ++j)
                for (uint32_t k = first[vertex[j]]; k < first[vertex[j] + 1]; ++k)
                    if (merged[k].bone == id)
                    {
                        score += merged[k].weight;
                        break;
                    }
            if (score > best)
            {
                owner = id;
                best = score;
            }
        }
        owners.push_back(owner);
    }
    return owners;
}
// Maps source model space into a piece's own frame: remove the bone's bind
// translation and rotation, then the piece-bounds centre.
struct Frame
{
    V pivot{};
    Q inverse{1, 0, 0, 0};
    V center{};
    bool rotate = false;
};
Frame boneFrame(const Bone &b)
{
    Frame f;
    f.pivot = b.pos;
    const float n = std::sqrt(b.ori[0] * b.ori[0] + b.ori[1] * b.ori[1] + b.ori[2] * b.ori[2] + b.ori[3] * b.ori[3]);
    if (!std::isfinite(n) || n < 1e-6f)
        throw std::runtime_error("degenerate bone orientation");
    f.inverse = {b.ori[0] / n, -b.ori[1] / n, -b.ori[2] / n, -b.ori[3] / n};
    // Identity binds keep exact source bytes for directions; anything else is
    // a real rotation the fragment's world matrix will apply again.
    f.rotate = std::abs(std::abs(f.inverse[0]) - 1.0f) > 1e-7f;
    return f;
}
V toFrame(const Frame &f, V p)
{
    for (int i = 0; i < 3; ++i)
        p[i] -= f.pivot[i];
    return f.rotate ? rotate(f.inverse, p) : p;
}
bool isDirection(uint16_t semantic)
{
    // VES_NORMAL, VES_BINORMAL, VES_TANGENT.
    return semantic == 4 || semantic == 8 || semantic == 9;
}
V position(const Geometry &g, uint32_t index)
{
    for (const auto &e : g.elements)
        if (e.semantic == 1)
        {
            const auto buffer = g.buffers.find(e.source);
            if (buffer == g.buffers.end() || e.type != 2 || static_cast<size_t>(e.offset) + 12 > buffer->second.stride)
                throw std::runtime_error("unsupported position format");
            if (index >= g.count)
                throw std::runtime_error("index outside vertex data");
            V p;
            std::memcpy(p.data(), buffer->second.data.data() + static_cast<size_t>(index) * buffer->second.stride + e.offset,
                        12);
            return p;
        }
    throw std::runtime_error("missing position stream");
}
// position() with the element lookup done once: for loops over many vertices of
// one geometry. Construction throws exactly what position() would for a
// non-empty geometry; operator() checks the index like position().
struct PositionReader
{
    const uint8_t *data;
    size_t stride;
    size_t offset;
    uint32_t count;
    explicit PositionReader(const Geometry &g) : data(nullptr), stride(0), offset(0), count(g.count)
    {
        for (const auto &e : g.elements)
            if (e.semantic == 1)
            {
                const auto buffer = g.buffers.find(e.source);
                if (buffer == g.buffers.end() || e.type != 2 ||
                    static_cast<size_t>(e.offset) + 12 > buffer->second.stride)
                    throw std::runtime_error("unsupported position format");
                data = buffer->second.data.data();
                stride = buffer->second.stride;
                offset = e.offset;
                return;
            }
        throw std::runtime_error("missing position stream");
    }
    V operator()(uint32_t index) const
    {
        if (index >= count)
            throw std::runtime_error("index outside vertex data");
        V p;
        std::memcpy(p.data(), data + static_cast<size_t>(index) * stride + offset, 12);
        return p;
    }
};
// Chunks written in place: open, append the body, close to patch the size
// (same bytes as chunk(), without copying the body into every enclosing level).
size_t openChunk(Bytes &b, uint16_t id)
{
    const size_t start = b.size();
    put(b, id);
    put(b, uint32_t{0});
    return start;
}
void closeChunk(Bytes &b, size_t start)
{
    const auto size = static_cast<uint32_t>(b.size() - start);
    std::memcpy(b.data() + start + 2, &size, sizeof(size));
}
// Appends the geometry chunk body (vertex count, declaration, buffers).
void appendGeometry(Bytes &out, const Geometry &g, const std::vector<uint32_t> &vertices, const Frame &frame, V &lo,
                    V &hi, float &radius)
{
    put(out, static_cast<uint32_t>(vertices.size()));
    Bytes decl;
    bool hasPosition = false;
    for (auto e : g.elements)
    {
        if (e.semantic == 2 || e.semantic == 3)
            continue;
        Bytes d;
        put(d, e.source);
        // Ogre's legacy VET_COLOUR type is byte-order ambiguous. Fracture
        // payloads are serialized by this writer and consumed by Ogre/D3D11,
        // so emit explicit ARGB (type 10), matching the generic packed layout.
        put(d, e.semantic == 5 && e.type == 4 ? uint16_t{10} : e.type);
        put(d, e.semantic);
        put(d, e.offset);
        put(d, e.index);
        chunk(decl, 0x5110, d);
    }
    chunk(out, 0x5100, decl);
    for (const auto &[source, buf] : g.buffers)
    {
        const Element *pos = nullptr;
        std::vector<uint16_t> directions;
        bool used = false;
        for (const auto &e : g.elements)
            if (e.source == source && e.semantic != 2 && e.semantic != 3)
            {
                used = true;
                if (e.semantic == 1)
                {
                    if (e.type != 2 || static_cast<size_t>(e.offset) + 12 > buf.stride)
                        throw std::runtime_error("unsupported position format");
                    pos = &e;
                    hasPosition = true;
                }
                else if (frame.rotate && isDirection(e.semantic))
                {
                    // FLOAT3, or FLOAT4 tangents whose w (handedness) is kept.
                    if ((e.type != 2 && e.type != 3) || static_cast<size_t>(e.offset) + 12 > buf.stride)
                        throw std::runtime_error("unsupported direction format on rotated bone");
                    directions.push_back(e.offset);
                }
            }
        if (!used)
            continue;
        const size_t bufferChunk = openChunk(out, 0x5200);
        put(out, source);
        put(out, buf.stride);
        const size_t dataChunk = openChunk(out, 0x5210);
        const size_t valuesAt = out.size();
        out.resize(valuesAt + vertices.size() * buf.stride);
        uint8_t *values = out.data() + valuesAt;
        size_t next = 0;
        // Bounds in locals for the loop (a throw discards the piece anyway).
        V loLocal = lo, hiLocal = hi;
        float radiusLocal = radius;
        for (auto index : vertices)
        {
            if (index >= g.count)
                throw std::runtime_error("index outside vertex data");
            const size_t begin = static_cast<size_t>(index) * buf.stride;
            std::memcpy(values + next, buf.data.data() + begin, buf.stride);
            for (auto offset : directions)
            {
                V d;
                std::memcpy(d.data(), values + next + offset, 12);
                d = rotate(frame.inverse, d);
                std::memcpy(values + next + offset, d.data(), 12);
            }
            if (pos)
            {
                V p;
                std::memcpy(p.data(), values + next + pos->offset, 12);
                p = toFrame(frame, p);
                float r2 = 0;
                for (int i = 0; i < 3; ++i)
                {
                    p[i] -= frame.center[i];
                    if (!std::isfinite(p[i]) || std::abs(p[i]) > 100000)
                        throw std::runtime_error("invalid vertex position");
                    loLocal[i] = std::min(loLocal[i], p[i]);
                    hiLocal[i] = std::max(hiLocal[i], p[i]);
                    r2 += p[i] * p[i];
                }
                radiusLocal = std::max(radiusLocal, std::sqrt(r2));
                std::memcpy(values + next + pos->offset, p.data(), 12);
            }
            next += buf.stride;
        }
        lo = loLocal;
        hi = hiLocal;
        radius = radiusLocal;
        closeChunk(out, dataChunk);
        closeChunk(out, bufferChunk);
    }
    if (!hasPosition)
        throw std::runtime_error("missing position stream");
}
Bytes emitGeometry(const Geometry &g, const std::vector<uint32_t> &vertices, const Frame &frame, V &lo, V &hi,
                   float &radius)
{
    Bytes out;
    appendGeometry(out, g, vertices, frame, lo, hi, radius);
    return out;
}
} // namespace
#ifdef OPENSHIM_NATIVE_CHUNK_PHASES
// Bench-only phase accumulators (milliseconds); compiled out of the DLL.
double g_gibPhaseMs[11] = {};
namespace
{
struct PhaseClock
{
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
    void mark(int phase)
    {
        const auto now = std::chrono::steady_clock::now();
        g_gibPhaseMs[phase] += std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
    }
};
} // namespace
#define GIB_PHASE_BEGIN PhaseClock phaseClock
#define GIB_PHASE(n) phaseClock.mark(n)
// Cap outcomes: rings at full / 0.6 / 0.3 strength, fan (not eligible), fan (folded).
double g_gibCapStats[10] = {};
#define CAP_STAT(i) (g_gibCapStats[i] += 1.0)
#else
#define CAP_STAT(i) ((void)0)
#define GIB_PHASE_BEGIN ((void)0)
#define GIB_PHASE(n) ((void)0)
#endif
unsigned StockFallbackKind(std::string_view seed)
{
    uint32_t hash = 2166136261u;
    std::string folded;
    for (unsigned char c : seed)
    {
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
        folded.push_back(static_cast<char>(c));
        hash = (hash ^ c) * 16777619u;
    }
    if (folded == "chunk1")
        return 1;
    if (folded == "chunk2")
        return 2;
    return 1 + hash % 2;
}
unsigned StockFallbackBatchKind(std::string_view resource)
{
    if (resource == OPENSHIM_CHUNK_CACHE_FALLBACK_DIR "stock_chunk1.mesh")
        return 1;
    if (resource == OPENSHIM_CHUNK_CACHE_FALLBACK_DIR "stock_chunk2.mesh")
        return 2;
    return 0;
}
Piece StockFallbackMesh(unsigned kind)
{
    if (kind != 1 && kind != 2)
        return {};
    const auto *vertices = kind == 1 ? kChunk1Vertices : kChunk2Vertices;
    const auto count = kind == 1 ? std::size(kChunk1Vertices) : std::size(kChunk2Vertices);
    Geometry g;
    g.count = static_cast<uint32_t>(count);
    g.elements = {{0, 2, 1, 0, 0}, {0, 2, 4, 12, 0}, {0, 2, 9, 24, 0}, {0, 1, 7, 36, 0}};
    Buffer buffer{44, {}};
    std::vector<uint32_t> indices;
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto &v = vertices[i];
        for (float value : {v.position.x, v.position.y, v.position.z, v.normal.x, v.normal.y, v.normal.z, v.tangent.x,
                            v.tangent.y, v.tangent.z, v.u, v.v})
            put(buffer.data, value);
        indices.push_back(i);
    }
    g.buffers.emplace(uint16_t{0}, std::move(buffer));
    V lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    float radius = 0;
    Bytes sub;
    line(sub, "scarpmat2");
    put(sub, uint8_t{0});
    put(sub, g.count);
    put(sub, uint8_t{0});
    for (uint16_t i = 0; i < count; ++i)
        put(sub, i);
    chunk(sub, 0x5000, emitGeometry(g, indices, Frame{}, lo, hi, radius));
    Bytes body{0};
    chunk(body, 0x4000, sub);
    Bytes bounds;
    for (float v : lo)
        put(bounds, v);
    for (float v : hi)
        put(bounds, v);
    put(bounds, radius);
    chunk(body, 0x9000, bounds);
    Bytes out;
    put(out, uint16_t{0x1000});
    line(out, "[MeshSerializer_v1.100]");
    chunk(out, 0x3000, body);
    return {"stock_chunk" + std::to_string(kind), std::move(out), g.count / 3};
}
Piece CasingMesh(unsigned sides)
{
    if (sides < 6 || sides > 32)
        return {};
    // Unit-length shell along local +Z, centred on the origin: a rim and base
    // at z = -0.5, a straight body, a short shoulder and a neck to the mouth
    // at z = +0.5. Two submeshes so the brass and the darker rim, base and
    // hollow mouth take separate materials. The UV atlas carries brushed
    // brass, machined rims, soot and a recessed primer without extra passes.
    constexpr float kRim = 0.225f, kBody = 0.2f, kNeck = 0.165f;
    constexpr float kBase = -0.5f, kRimTop = -0.44f, kShoulder = 0.36f, kNeckStart = 0.42f, kMouth = 0.5f;
    constexpr float kPi = 3.14159265358979f;
    struct Vertex
    {
        V p, n;
        float u, v;
    };
    auto ring = [&](unsigned i, float radius) {
        const float a = 2.0f * kPi * static_cast<float>(i % sides) / static_cast<float>(sides);
        return V{std::cos(a) * radius, std::sin(a) * radius, 0.0f};
    };
    auto at = [](V p, float z) { return V{p[0], p[1], z}; };
    auto norm = [](V a) {
        const float l = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        return l > 1e-9f ? V{a[0] / l, a[1] / l, a[2] / l} : V{0, 0, 1};
    };
    std::vector<Vertex> brass, rim;
    auto tri = [](std::vector<Vertex> &out, Vertex a, Vertex b, Vertex c) {
        out.push_back(a);
        out.push_back(b);
        out.push_back(c);
    };
    // A band between two rings, outward facing. Normals tilt with the slope
    // so the shoulder shades as a cone.
    auto band = [&](std::vector<Vertex> &out, float z0, float r0, float z1, float r1,
                    bool inward = false, float detailV = 0.62f) {
        for (unsigned i = 0; i < sides; ++i)
        {
            const float u0 = static_cast<float>(i) / static_cast<float>(sides);
            const float u1 = static_cast<float>(i + 1) / static_cast<float>(sides);
            const V d0 = ring(i, 1.0f), d1 = ring(i + 1, 1.0f);
            const float sign = inward ? -1.0f : 1.0f;
            const V n0 = norm({sign * d0[0] * (z1 - z0), sign * d0[1] * (z1 - z0), sign * (r0 - r1)});
            const V n1 = norm({sign * d1[0] * (z1 - z0), sign * d1[1] * (z1 - z0), sign * (r0 - r1)});
            const float v0 = &out == &brass ? 0.02f + 0.46f * (z0 + 0.5f) : detailV;
            const float v1 = &out == &brass ? 0.02f + 0.46f * (z1 + 0.5f) : detailV;
            const Vertex a0{at(ring(i, r0), z0), n0, u0, v0}, a1{at(ring(i + 1, r0), z0), n1, u1, v0};
            const Vertex b0{at(ring(i, r1), z1), n0, u0, v1}, b1{at(ring(i + 1, r1), z1), n1, u1, v1};
            if (inward) { tri(out, a0, b1, a1); tri(out, a0, b0, b1); }
            else { tri(out, a0, a1, b1); tri(out, a0, b1, b0); }
        }
    };
    // A flat ring between two radii at one z, facing +Z or -Z.
    auto annulus = [&](std::vector<Vertex> &out, float z, float inner, float outer, bool up,
                       float detailV = 0.62f) {
        const V n{0, 0, up ? 1.0f : -1.0f};
        for (unsigned i = 0; i < sides; ++i)
        {
            const V in0 = at(ring(i, inner), z), in1 = at(ring(i + 1, inner), z);
            const V out0 = at(ring(i, outer), z), out1 = at(ring(i + 1, outer), z);
            const auto uv = [&](V p) { return Vertex{p, n, 0.5f + p[0] * 0.47f / outer,
                detailV + p[1] * 0.02f / outer}; };
            const Vertex vi0 = uv(in0), vi1 = uv(in1), vo0 = uv(out0), vo1 = uv(out1);
            // A disc (inner radius 0) is a fan: its second triangle would
            // be degenerate.
            if (up)
            {
                tri(out, vi0, vo0, vo1);
                if (inner > 0.0f)
                    tri(out, vi0, vo1, vi1);
            }
            else
            {
                tri(out, vi0, vo1, vo0);
                if (inner > 0.0f)
                    tri(out, vi0, vi1, vo1);
            }
        }
    };
    band(brass, kRimTop, kBody, kShoulder, kBody);
    band(brass, kShoulder, kBody, kNeckStart, kNeck);
    band(brass, kNeckStart, kNeck, kMouth, kNeck);
    band(rim, kBase, kRim, kRimTop, kRim);
    annulus(rim, kRimTop, kBody, kRim, true);
    constexpr float kPrimer = 0.065f, kPrimerInset = kBase + 0.012f;
    annulus(rim, kBase, kPrimer, kRim, false);
    band(rim, kBase, kPrimer, kPrimerInset, kPrimer, true, 0.76f);
    annulus(rim, kPrimerInset, 0.0f, kPrimer, false, 0.90f);
    constexpr float kInside = kNeck * 0.82f, kCupFloor = 0.38f;
    annulus(rim, kMouth, kInside, kNeck, true);
    band(rim, kCupFloor, kInside, kMouth, kInside, true, 0.76f);
    annulus(rim, kCupFloor, 0.0f, kInside, true, 0.76f);

    V lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    float radius = 0;
    Bytes body{0};
    uint32_t triangles = 0;
    for (const auto &[material, vertices] :
         {std::pair<const char *, const std::vector<Vertex> *>{"openshim_casing_brass", &brass},
          std::pair<const char *, const std::vector<Vertex> *>{"openshim_casing_rim", &rim}})
    {
        Geometry g;
        g.count = static_cast<uint32_t>(vertices->size());
        // Position, normal, uv0: the gib cap declaration.
        g.elements = {{0, 2, 1, 0, 0}, {0, 2, 4, 12, 0}, {0, 1, 7, 24, 0}};
        Buffer buffer{32, {}};
        std::vector<uint32_t> indices;
        for (const auto &v : *vertices)
        {
            for (float value : {v.p[0], v.p[1], v.p[2], v.n[0], v.n[1], v.n[2], v.u, v.v})
                put(buffer.data, value);
            indices.push_back(static_cast<uint32_t>(indices.size()));
        }
        g.buffers.emplace(uint16_t{0}, std::move(buffer));
        Bytes sub;
        line(sub, material);
        put(sub, uint8_t{0});
        put(sub, g.count);
        put(sub, uint8_t{0});
        for (auto index : indices)
            put(sub, static_cast<uint16_t>(index));
        chunk(sub, 0x5000, emitGeometry(g, indices, Frame{}, lo, hi, radius));
        chunk(body, 0x4000, sub);
        triangles += g.count / 3;
    }
    Bytes bounds;
    for (float v : lo)
        put(bounds, v);
    for (float v : hi)
        put(bounds, v);
    put(bounds, radius);
    chunk(body, 0x9000, bounds);
    Bytes out;
    put(out, uint16_t{0x1000});
    line(out, "[MeshSerializer_v1.100]");
    chunk(out, 0x3000, body);
    return {"openshim_casing", std::move(out), triangles};
}
Piece RallyBeaconMesh(bool amberLamp)
{
    // Producer rally "drop-off beacon" (after BZ2's ipdrop), Ogre axes, Y up,
    // origin at the base centre, min y = 0, about 5.9 m tall. Convex solids
    // with flat-shaded facets; each solid is wound outward by testing against
    // an interior point, so the winding matches CasingMesh (CCW front faces).
    // Frame submesh: hex plinth with a chamfered top, mast and three braces
    // (mast and braces start inside the plinth, the mast ends inside the
    // lamp). Lamp submesh: octahedron diamond and four inward chevron plates.
    constexpr float kPi = 3.14159265358979f;
    struct Vertex
    {
        V p, n;
        float u, v;
    };
    using Poly = std::vector<V>;
    std::vector<Vertex> frame, lamp;
    auto sub = [](V a, V b) { return V{a[0] - b[0], a[1] - b[1], a[2] - b[2]}; };
    auto cross = [](V a, V b) {
        return V{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    };
    auto dot = [](V a, V b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    // Fan-triangulate a convex polygon; flip it if its normal opposes `want`.
    auto facet = [&](std::vector<Vertex> &out, Poly poly, V want) {
        V n = cross(sub(poly[1], poly[0]), sub(poly[2], poly[0]));
        if (dot(n, want) < 0.0f)
        {
            std::reverse(poly.begin(), poly.end());
            n = {-n[0], -n[1], -n[2]};
        }
        const float l = std::sqrt(dot(n, n));
        if (l < 1e-9f)
            return;
        n = {n[0] / l, n[1] / l, n[2] / l};
        const auto vertex = [&](V p) { return Vertex{p, n, 0.5f, std::clamp(p[1] / 6.0f, 0.0f, 1.0f)}; };
        for (size_t i = 1; i + 1 < poly.size(); ++i)
        {
            out.push_back(vertex(poly[0]));
            out.push_back(vertex(poly[i]));
            out.push_back(vertex(poly[i + 1]));
        }
    };
    // A closed convex solid: every facet faces away from the interior point.
    auto solid = [&](std::vector<Vertex> &out, const std::vector<Poly> &polys, V inside) {
        for (const auto &poly : polys)
        {
            V centre{0, 0, 0};
            for (const V &p : poly)
                centre = {centre[0] + p[0], centre[1] + p[1], centre[2] + p[2]};
            const float k = 1.0f / static_cast<float>(poly.size());
            centre = {centre[0] * k, centre[1] * k, centre[2] * k};
            facet(out, poly, sub(centre, inside));
        }
    };
    auto hex = [&](unsigned i, float r, float y) {
        const float a = 2.0f * kPi * static_cast<float>(i % 6) / 6.0f;
        return V{std::cos(a) * r, y, std::sin(a) * r};
    };
    // Hexagonal prism or frustum between two rings, with end caps.
    auto prism = [&](std::vector<Vertex> &out, float r0, float y0, float r1, float y1, V inside) {
        std::vector<Poly> polys;
        for (unsigned i = 0; i < 6; ++i)
            polys.push_back({hex(i, r0, y0), hex(i + 1, r0, y0), hex(i + 1, r1, y1), hex(i, r1, y1)});
        Poly bottom, top;
        for (unsigned i = 0; i < 6; ++i)
        {
            bottom.push_back(hex(i, r0, y0));
            top.push_back(hex(i, r1, y1));
        }
        polys.push_back(bottom);
        polys.push_back(top);
        solid(out, polys, inside);
    };
    // Plinth: wall to y 0.22, chamfer to a smaller top at y 0.3.
    prism(frame, 1.2f, 0.0f, 1.2f, 0.22f, {0, 0.1f, 0});
    prism(frame, 1.2f, 0.22f, 1.0f, 0.3f, {0, 0.26f, 0});
    // Mast: buried in the plinth at the bottom, in the lamp at the top.
    prism(frame, 0.15f, 0.2f, 0.15f, 4.5f, {0, 2.3f, 0});
    // Three braces: triangular wedges in a radial plane, 0.08 m thick.
    for (unsigned k = 0; k < 3; ++k)
    {
        const float a = kPi * 0.5f + 2.0f * kPi * static_cast<float>(k) / 3.0f;
        const float c = std::cos(a), s = std::sin(a);
        auto at = [&](float radial, float y, float side) {
            return V{c * radial - s * side, y, s * radial + c * side};
        };
        const float t = 0.04f;
        const V a0 = at(0.8f, 0.25f, t), b0 = at(0.1f, 0.25f, t), c0 = at(0.1f, 1.4f, t);
        const V a1 = at(0.8f, 0.25f, -t), b1 = at(0.1f, 0.25f, -t), c1 = at(0.1f, 1.4f, -t);
        solid(frame, {{a0, b0, c0}, {a1, b1, c1}, {a0, b0, b1, a1}, {b0, c0, c1, b1}, {a0, c0, c1, a1}},
              at(0.35f, 0.6f, 0.0f));
    }
    // Lamp diamond: octahedron centred at y 5, tips at 4.1 and 5.9.
    {
        const V bottom{0, 4.1f, 0}, top{0, 5.9f, 0};
        const V e[4] = {{0.6f, 5.0f, 0}, {0, 5.0f, 0.6f}, {-0.6f, 5.0f, 0}, {0, 5.0f, -0.6f}};
        std::vector<Poly> polys;
        for (unsigned i = 0; i < 4; ++i)
        {
            polys.push_back({e[i], e[(i + 1) % 4], top});
            polys.push_back({e[(i + 1) % 4], e[i], bottom});
        }
        solid(lamp, polys, {0, 5.0f, 0});
    }
    // Landing-zone chevrons: flat, both faces, 0.05 m above the ground.
    for (unsigned k = 0; k < 4; ++k)
    {
        const float a = 2.0f * kPi * static_cast<float>(k) / 4.0f;
        const float c = std::cos(a), s = std::sin(a);
        auto at = [&](float radial, float side) { return V{c * radial - s * side, 0.05f, s * radial + c * side}; };
        const Poly arms[2] = {{at(2.2f, 0), at(2.8f, 0.6f), at(3.2f, 0.6f), at(2.6f, 0)},
                              {at(2.2f, 0), at(2.6f, 0), at(3.2f, -0.6f), at(2.8f, -0.6f)}};
        for (const auto &arm : arms)
        {
            facet(lamp, arm, {0, 1, 0});
            facet(lamp, arm, {0, -1, 0});
        }
    }

    V lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    float radius = 0;
    Bytes body{0};
    uint32_t triangles = 0;
    for (const auto &[material, vertices] :
         {std::pair<const char *, const std::vector<Vertex> *>{"openshim_rally_beacon_frame", &frame},
          std::pair<const char *, const std::vector<Vertex> *>{amberLamp ? "openshim_rally_beacon_lamp_fac" : "openshim_rally_beacon_lamp", &lamp}})
    {
        Geometry g;
        g.count = static_cast<uint32_t>(vertices->size());
        // Position, normal, uv0: the same declaration as CasingMesh.
        g.elements = {{0, 2, 1, 0, 0}, {0, 2, 4, 12, 0}, {0, 1, 7, 24, 0}};
        Buffer buffer{32, {}};
        std::vector<uint32_t> indices;
        for (const auto &v : *vertices)
        {
            for (float value : {v.p[0], v.p[1], v.p[2], v.n[0], v.n[1], v.n[2], v.u, v.v})
                put(buffer.data, value);
            indices.push_back(static_cast<uint32_t>(indices.size()));
        }
        g.buffers.emplace(uint16_t{0}, std::move(buffer));
        Bytes submesh;
        line(submesh, material);
        put(submesh, uint8_t{0});
        put(submesh, g.count);
        put(submesh, uint8_t{0});
        for (auto index : indices)
            put(submesh, static_cast<uint16_t>(index));
        chunk(submesh, 0x5000, emitGeometry(g, indices, Frame{}, lo, hi, radius));
        chunk(body, 0x4000, submesh);
        triangles += g.count / 3;
    }
    Bytes bounds;
    for (float v : lo)
        put(bounds, v);
    for (float v : hi)
        put(bounds, v);
    put(bounds, radius);
    chunk(body, 0x9000, bounds);
    Bytes out;
    put(out, uint16_t{0x1000});
    line(out, "[MeshSerializer_v1.100]");
    chunk(out, 0x3000, body);
    return {amberLamp ? "openshim_rally_beacon_fac" : "openshim_rally_beacon", std::move(out), triangles};
}
Piece LaserBeamMesh(unsigned sides)
{
    return LaserBeamSectionMesh(sides, 0, 1);
}
Piece LaserBeamSectionMesh(unsigned sides, unsigned section, unsigned sections, float span)
{
    if (sides < 3 || sides > 32 || sections < 1 || sections > 64 || section >= sections || !(span > 0.0f) ||
        span > 1.0f)
        return {};
    // Open tube along local +Z from the muzzle (z = 0, radius 1) to the far
    // end (z = 1, radius kFarRadius). The node scales x/y by the beam radius
    // and z by its length. u runs around the tube, v along it. A section
    // covers [section, section + 1) / sections of that taper and of v, so
    // `sections` pieces laid end to end read as one beam; section 0 of 1 is
    // the whole beam.
    constexpr float kFarRadius = 0.5f;
    constexpr float kPi = 3.14159265358979f;
    const float v0 = span * static_cast<float>(section) / static_cast<float>(sections);
    const float v1 = span * static_cast<float>(section + 1) / static_cast<float>(sections);
    const float r0 = 1.0f - (1.0f - kFarRadius) * v0;
    const float r1 = 1.0f - (1.0f - kFarRadius) * v1;
    struct Vertex
    {
        V p, n;
        float u, v;
    };
    std::vector<Vertex> vertices;
    vertices.reserve(sides * 6u);
    auto at = [&](unsigned i, float z, float radius, float v) {
        const float a = 2.0f * kPi * static_cast<float>(i % sides) / static_cast<float>(sides);
        // Normal of the cone surface: radial, tipped towards +Z by the taper
        // of the whole beam (each section is stretched along z alike).
        const float slope = 1.0f - kFarRadius;
        const float l = std::sqrt(1.0f + slope * slope);
        return Vertex{V{std::cos(a) * radius, std::sin(a) * radius, z},
                      V{std::cos(a) / l, std::sin(a) / l, slope / l},
                      static_cast<float>(i) / static_cast<float>(sides), v};
    };
    for (unsigned i = 0; i < sides; ++i)
    {
        const Vertex a0 = at(i, 0.0f, r0, v0), a1 = at(i + 1, 0.0f, r0, v0);
        const Vertex b0 = at(i, 1.0f, r1, v1), b1 = at(i + 1, 1.0f, r1, v1);
        for (const Vertex &v : {a0, a1, b1, a0, b1, b0})
            vertices.push_back(v);
    }
    Geometry g;
    g.count = static_cast<uint32_t>(vertices.size());
    // Position, normal, uv0: the casing declaration.
    g.elements = {{0, 2, 1, 0, 0}, {0, 2, 4, 12, 0}, {0, 1, 7, 24, 0}};
    Buffer buffer{32, {}};
    std::vector<uint32_t> indices;
    for (const auto &v : vertices)
    {
        for (float value : {v.p[0], v.p[1], v.p[2], v.n[0], v.n[1], v.n[2], v.u, v.v})
            put(buffer.data, value);
        indices.push_back(static_cast<uint32_t>(indices.size()));
    }
    g.buffers.emplace(uint16_t{0}, std::move(buffer));
    V lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    float radius = 0;
    Bytes sub;
    line(sub, "openshim_lasersight_beam");
    put(sub, uint8_t{0});
    put(sub, g.count);
    put(sub, uint8_t{0});
    for (auto index : indices)
        put(sub, static_cast<uint16_t>(index));
    chunk(sub, 0x5000, emitGeometry(g, indices, Frame{}, lo, hi, radius));
    Bytes body{0};
    chunk(body, 0x4000, sub);
    Bytes bounds;
    for (float v : lo)
        put(bounds, v);
    for (float v : hi)
        put(bounds, v);
    put(bounds, radius);
    chunk(body, 0x9000, bounds);
    Bytes out;
    put(out, uint16_t{0x1000});
    line(out, "[MeshSerializer_v1.100]");
    chunk(out, 0x3000, body);
    return {"openshim_lasersight", std::move(out), g.count / 3};
}
std::string SkeletonName(const Bytes &b)
{
    try
    {
        // Resource discovery only needs the link. Walk the structure without
        // copying vertex buffers so a cache hit stays cheap.
        return model(b, false).skeleton;
    }
    catch (...)
    {
        return {};
    }
}
bool FragmentOriginShift(const float right[3], const float up[3], const float front[3], const float center[3],
                         double out[3])
{
    out[0] = out[1] = out[2] = 0;
    // Ogre local -> sim local mirrors Z (see the proxy's render conversion).
    const double local[3] = {center[0], center[1], -static_cast<double>(center[2])};
    const float *basis[3] = {right, up, front};
    for (int column = 0; column < 3; ++column)
    {
        const double length = std::sqrt(static_cast<double>(basis[column][0]) * basis[column][0] +
                                        static_cast<double>(basis[column][1]) * basis[column][1] +
                                        static_cast<double>(basis[column][2]) * basis[column][2]);
        if (!std::isfinite(length) || length < 1e-6 || !std::isfinite(local[column]))
            return false;
        for (int axis = 0; axis < 3; ++axis)
            out[axis] += basis[column][axis] / length * local[column];
    }
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}
namespace
{
// Defined with the fracture cap helpers below.
bool buildOpenLoopCap(const std::vector<V> &tri, Bytes &submesh, uint32_t &capTriangles, V &lo, V &hi,
                      float &radius, ChunkCapStats &stats);
} // namespace
bool Extract(const Bytes &bytes, const Bytes &skeleton, std::vector<Piece> &pieces, std::string &error,
             ChunkCapStats *capStats)
{
    pieces.clear();
    error.clear();
    if (capStats)
        *capStats = {};
    try
    {
        if (bytes.size() > 64 * 1024 * 1024 || skeleton.size() > 16 * 1024 * 1024)
            throw std::runtime_error("oversized Ogre resource");
        auto m = model(bytes);
        auto bs = bones(skeleton);
        for (auto &[id, b] : bs)
            derive(id, bs);
        // Bucket each face once instead of rescanning every face for every
        // skeleton bone. Authored models can have hundreds of empty bones.
        std::vector<std::map<int, std::vector<uint32_t>>> faces;
        for (const auto &sub : m.subs)
        {
            const auto owners = triangleOwners(sub, m, bs);
            std::map<int, std::vector<uint32_t>> groups;
            for (size_t i = 0; i < owners.size(); ++i)
                if (owners[i] >= 0)
                {
                    auto &indices = groups[owners[i]];
                    indices.insert(indices.end(), sub.indices.begin() + i * 3, sub.indices.begin() + i * 3 + 3);
                }
            faces.push_back(std::move(groups));
        }
        for (const auto &[id, b] : bs)
        {
            Bytes body{0};
            uint32_t triangles = 0;
            V lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
            float radius = 0;
            Frame frame = boneFrame(b);
            // Centre the piece on its own bounds in the bone frame. A bone
            // pivot can sit far from its geometry (many exporters leave every
            // vertex-group bone at the model origin), and the engine spins a
            // fragment about its origin: without this it orbits empty space.
            bool any = false;
            for (size_t s = 0; s < m.subs.size(); ++s)
            {
                const auto group = faces[s].find(id);
                if (group == faces[s].end())
                    continue;
                const auto &g = m.subs[s].shared ? m.geometry : m.subs[s].geometry;
                for (auto index : group->second)
                {
                    const V p = toFrame(frame, position(g, index));
                    for (int i = 0; i < 3; ++i)
                    {
                        lo[i] = std::min(lo[i], p[i]);
                        hi[i] = std::max(hi[i], p[i]);
                    }
                    any = true;
                }
            }
            if (!any)
                continue;
            for (int i = 0; i < 3; ++i)
            {
                frame.center[i] = (lo[i] + hi[i]) * 0.5f;
                if (!std::isfinite(frame.center[i]) || std::abs(frame.center[i]) > 100000)
                    throw std::runtime_error("invalid piece centre");
            }
            lo = {1e30f, 1e30f, 1e30f};
            hi = {-1e30f, -1e30f, -1e30f};
            for (size_t s = 0; s < m.subs.size(); ++s)
            {
                const auto &sub = m.subs[s];
                const auto &g = sub.shared ? m.geometry : sub.geometry;
                const auto group = faces[s].find(id);
                if (group == faces[s].end())
                    continue;
                const auto &selected = group->second;
                const std::set<uint32_t> used(selected.begin(), selected.end());
                std::vector<uint32_t> vertices(used.begin(), used.end());
                std::map<uint32_t, uint32_t> remap;
                for (uint32_t i = 0; i < vertices.size(); ++i)
                    remap[vertices[i]] = i;
                Bytes data;
                line(data, sub.material);
                put(data, uint8_t{0});
                put(data, static_cast<uint32_t>(selected.size()));
                put(data, uint8_t{1});
                for (auto index : selected)
                    put(data, remap.at(index));
                chunk(data, 0x5000, emitGeometry(g, vertices, frame, lo, hi, radius));
                chunk(body, 0x4000, data);
                triangles += static_cast<uint32_t>(selected.size() / 3);
            }
            if (!triangles)
                continue;
            {
                // Parts of a multi-part model are open shells: close each
                // piece's open boundary loops (a tower with no floor).
                std::vector<V> corners;
                for (size_t s = 0; s < m.subs.size(); ++s)
                {
                    const auto group = faces[s].find(id);
                    if (group == faces[s].end())
                        continue;
                    const auto &g = m.subs[s].shared ? m.geometry : m.subs[s].geometry;
                    for (auto index : group->second)
                        {
                        V p = toFrame(frame, position(g, index));
                        for (int i = 0; i < 3; ++i)
                            p[i] -= frame.center[i];
                        corners.push_back(p);
                    }
                }
                Bytes capData;
                uint32_t capTriangles = 0;
                ChunkCapStats pieceStats;
                if (buildOpenLoopCap(corners, capData, capTriangles, lo, hi, radius, pieceStats))
                {
                    chunk(body, 0x4000, capData);
                    triangles += capTriangles;
                }
                if (capStats)
                {
                    capStats->capLoops += pieceStats.capLoops;
                    capStats->openLoops += pieceStats.openLoops;
                }
            }
            Bytes bounds;
            for (float v : lo)
                put(bounds, v);
            for (float v : hi)
                put(bounds, v);
            put(bounds, radius);
            chunk(body, 0x9000, bounds);
            Bytes out;
            put(out, uint16_t{0x1000});
            line(out, "[MeshSerializer_v1.100]");
            chunk(out, 0x3000, body);
            pieces.push_back({b.name, std::move(out), triangles, {frame.center[0], frame.center[1], frame.center[2]}});
        }
        if (pieces.empty())
            throw std::runtime_error("no complete bone-group faces");
        return true;
    }
    catch (const std::exception &e)
    {
        pieces.clear();
        error = e.what();
        if (capStats)
            *capStats = {};
        return false;
    }
}
// ---------------------------------------------------------------------------
// Skinned gibs: the runtime twin of scripts/export_gib_payloads.py. Follow
// that script when changing the split; the two must agree on which faces
// form which gib.
namespace
{
V sub3(V a, V b)
{
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}
V scale3(V a, float s)
{
    return {a[0] * s, a[1] * s, a[2] * s};
}
V cross3(V a, V b)
{
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
float dot3(V a, V b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
V normalize3(V a)
{
    const float length = std::sqrt(dot3(a, a));
    if (!(length >= 1e-12f))
        return {0, 1, 0};
    return scale3(a, 1.0f / length);
}
// Directed boundary edges (welded ids) chained into loops, tolerant of junk:
// the same walk as the script's _boundary_loops, open chains of three or more
// points included (`minPoints` lowers that for callers that join fragments).
// The edges must be distinct (the caller de-duplicates).
// `localOf` is caller scratch, at least (max welded id + 1) entries all -1; it
// is returned to that state.
std::vector<std::vector<int>> boundaryLoops(const std::vector<std::pair<int, int>> &edges,
                                            std::vector<int> &localOf, size_t minPoints = 3)
{
    // Dense node ids and, per node, its outgoing edges in input order (CSR).
    std::vector<int> nodes;
    std::vector<int> tail(edges.size()), head(edges.size());
    const auto node = [&](int id) {
        int &slot = localOf[static_cast<size_t>(id)];
        if (slot < 0)
        {
            slot = static_cast<int>(nodes.size());
            nodes.push_back(id);
        }
        return slot;
    };
    for (size_t i = 0; i < edges.size(); ++i)
    {
        tail[i] = node(edges[i].first);
        head[i] = node(edges[i].second);
    }
    std::vector<uint32_t> first(nodes.size() + 1, 0);
    for (size_t i = 0; i < edges.size(); ++i)
        ++first[static_cast<size_t>(tail[i]) + 1];
    for (size_t n = 0; n < nodes.size(); ++n)
        first[n + 1] += first[n];
    std::vector<uint32_t> outgoing(edges.size()), fill(first.begin(), first.end() - 1);
    for (size_t i = 0; i < edges.size(); ++i)
        outgoing[fill[static_cast<size_t>(tail[i])]++] = static_cast<uint32_t>(i);
    std::vector<uint32_t> cursor(first.begin(), first.end() - 1);
    std::vector<char> used(edges.size(), 0);
    std::vector<std::vector<int>> loops;
    for (size_t i = 0; i < edges.size(); ++i)
    {
        if (used[i])
            continue;
        const int a = edges[i].first;
        std::vector<int> loop{a};
        used[i] = 1;
        int current = head[i];
        size_t guard = 0;
        while (nodes[static_cast<size_t>(current)] != a && guard < edges.size() + 1)
        {
            loop.push_back(nodes[static_cast<size_t>(current)]);
            // First not-yet-used outgoing edge; used edges only accumulate, so
            // the cursor never needs to back up.
            const size_t n = static_cast<size_t>(current);
            while (cursor[n] < first[n + 1] && used[outgoing[cursor[n]]])
                ++cursor[n];
            if (cursor[n] == first[n + 1])
                break;
            const uint32_t e = outgoing[cursor[n]];
            used[e] = 1;
            current = head[e];
            ++guard;
        }
        if (loop.size() >= minPoints)
            loops.push_back(std::move(loop));
    }
    for (int id : nodes)
        localOf[static_cast<size_t>(id)] = -1;
    return loops;
}
// Open-addressing tables for the weld and cut-edge passes (std::map here was
// the bulk of gib generation time on dense meshes).
size_t tableSize(size_t entries)
{
    size_t n = 16;
    while (n < entries)
        n <<= 1;
    return n;
}
uint64_t mix64(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}
// Position (quantised to 1e-4) -> welded id, ids chosen by the caller.
class WeldTable
{
  public:
    explicit WeldTable(size_t expected) : slots_(tableSize(expected * 2)), mask_(slots_.size() - 1)
    {
    }
    // Existing id for `key`, or `fresh` = true and `newId` recorded.
    int find(const std::array<long long, 3> &key, int newId, bool &fresh)
    {
        uint64_t h = mix64(static_cast<uint64_t>(key[0]));
        h = mix64(h ^ static_cast<uint64_t>(key[1]));
        h = mix64(h ^ static_cast<uint64_t>(key[2]));
        for (size_t i = h & mask_;; i = (i + 1) & mask_)
        {
            Slot &s = slots_[i];
            if (s.id < 0)
            {
                s.key = key;
                s.id = newId;
                fresh = true;
                return newId;
            }
            if (s.key == key)
            {
                fresh = false;
                return s.id;
            }
        }
    }

  private:
    struct Slot
    {
        std::array<long long, 3> key{};
        int id = -1;
    };
    std::vector<Slot> slots_;
    size_t mask_;
};
inline uint64_t pairKey(int a, int b)
{
    return (static_cast<uint64_t>(static_cast<uint32_t>(a)) << 32) | static_cast<uint32_t>(b);
}
// Undirected welded edge -> (first piece seen, touched by another piece too).
class EdgeTable
{
  public:
    explicit EdgeTable(size_t edges) : slots_(tableSize(edges + edges / 2 + 1)), mask_(slots_.size() - 1)
    {
    }
    void touch(int u, int v, int piece)
    {
        Slot &s = slot(pairKey(std::min(u, v), std::max(u, v)));
        if (s.key == kEmpty)
        {
            s.key = pairKey(std::min(u, v), std::max(u, v));
            s.first = piece;
        }
        else if (s.first != piece)
            s.multi = true;
    }
    bool shared(int u, int v)
    {
        const Slot &s = slot(pairKey(std::min(u, v), std::max(u, v)));
        if (s.key == kEmpty)
            throw std::out_of_range("edge missing from piece topology");
        return s.multi;
    }

  private:
    static constexpr uint64_t kEmpty = ~0ULL;
    struct Slot
    {
        uint64_t key = kEmpty;
        int first = 0;
        bool multi = false;
    };
    Slot &slot(uint64_t key)
    {
        for (size_t i = mix64(key) & mask_;; i = (i + 1) & mask_)
            if (slots_[i].key == key || slots_[i].key == kEmpty)
                return slots_[i];
    }
    std::vector<Slot> slots_;
    size_t mask_;
};
// Insert-only set of ordered welded pairs.
class PairSet
{
  public:
    explicit PairSet(size_t entries) : slots_(tableSize(entries * 2), kEmpty), mask_(slots_.size() - 1)
    {
    }
    bool insert(int a, int b)
    {
        const uint64_t key = pairKey(a, b);
        for (size_t i = mix64(key) & mask_;; i = (i + 1) & mask_)
        {
            if (slots_[i] == key)
                return false;
            if (slots_[i] == kEmpty)
            {
                slots_[i] = key;
                return true;
            }
        }
    }

  private:
    static constexpr uint64_t kEmpty = ~0ULL;
    std::vector<uint64_t> slots_;
    size_t mask_;
};
// re.sub(r"[^A-Za-z0-9_]+", "_", key).lower(), bounded for the cache.
std::string gibPieceName(const std::string &key)
{
    std::string out = "gib_";
    bool underscoreRun = false;
    for (unsigned char c : key.substr(0, 60))
    {
        const bool keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (keep)
        {
            out.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c));
            underscoreRun = false;
        }
        else if (!underscoreRun)
        {
            out.push_back('_');
            underscoreRun = true;
        }
    }
    return out;
}
struct GibFace
{
    size_t sub;
    size_t face;
};
// One cap vertex: position, normal and planar UVs. Hue deliberately does not
// ride on vertex colours: every DX11 path reads a packed colour as raw RGBA
// (RenderSystem_Direct3D11's D3D11Mappings::get maps VET_COLOUR, _ARGB and
// _ABGR all to R8G8B8A8_UNORM), and the stock/compat programs swizzle with
// .bgra while a generated fixed-function shader would not, so red would draw
// blue on one of them. Zones are separate submeshes with their own material
// colours instead, which every path (DX9 fixed function, DX11 compat, DX11
// generated) handles identically.
struct CapVertex
{
    V p, n;
    float u, v;
};
enum CapZone : size_t
{
    kZoneSkin,   // thin dark dermis edge
    kZoneFat,    // pale subcutaneous fat band, thin and uneven
    kZoneClot,   // darker clotted muscle just inside the fat (softens the step to the red)
    kZoneMuscle, // textured muscle, the main body of the cap
    kZoneBone,   // limb cuts: ivory ring
    kZoneMarrow, // limb cuts: dark centre
    kZoneCount
};
struct CapMesh
{
    uint32_t ringLoops = 0, earLoops = 0, fanLoops = 0; // how each cut loop was closed
    std::vector<CapVertex> vertices;
    std::vector<uint32_t> indices[kZoneCount];
    size_t triangles() const
    {
        size_t n = 0;
        for (const auto &list : indices)
            n += list.size() / 3;
        return n;
    }
};
// Stable per-position noise in [0,1): the hash of the welded (1e-4 quantised)
// position and a salt, so a cut gets the same ragged edge on every run and on
// both sides of a shared boundary point.
float positionNoise(const V &p, uint32_t salt)
{
    uint32_t h = 0x9e3779b9U * (salt + 1);
    for (int i = 0; i < 3; ++i)
    {
        h ^= static_cast<uint32_t>(static_cast<int32_t>(std::llround(static_cast<double>(p[i]) / 1e-4)));
        h ^= h >> 16;
        h *= 0x7feb352dU;
        h ^= h >> 15;
        h *= 0x846ca68bU;
        h ^= h >> 16;
    }
    return static_cast<float>(h >> 8) * (1.0f / 16777216.0f);
}
constexpr uint16_t kCapStride = 32;
// Smooth deterministic 2D value noise in [0,1): bilinear (smoothstep) over a
// hashed integer lattice, so relief is lumpy rather than per-vertex static.
float latticeNoise(int ix, int iy, uint32_t salt)
{
    uint32_t h = 0x9e3779b9U * (salt + 1) ^ (static_cast<uint32_t>(ix) * 0x85ebca6bU) ^
                 (static_cast<uint32_t>(iy) * 0xc2b2ae35U);
    h ^= h >> 16;
    h *= 0x7feb352dU;
    h ^= h >> 15;
    h *= 0x846ca68bU;
    h ^= h >> 16;
    return static_cast<float>(h >> 8) * (1.0f / 16777216.0f);
}
float smoothNoise2(float x, float y, uint32_t salt)
{
    const float fx = std::floor(x), fy = std::floor(y);
    const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
    const float tx = (x - fx) * (x - fx) * (3.0f - 2.0f * (x - fx)), ty = (y - fy) * (y - fy) * (3.0f - 2.0f * (y - fy));
    const float a = latticeNoise(ix, iy, salt), b = latticeNoise(ix + 1, iy, salt);
    const float c = latticeNoise(ix, iy + 1, salt), d = latticeNoise(ix + 1, iy + 1, salt);
    return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * ty;
} // position, normal, uv0
constexpr size_t kMinRingLoop = 4, kMaxRingLoop = 96, kMaxRingTriangles = 60000;
// Loops smaller than this (about 2 mm) are not worth rings.
constexpr float kMinRingRadius = 2e-3f;
// A ring layer: radius as a fraction of the loop's (smoothed) radius, normal
// lift (fraction of the radius) and which zone the band OUTSIDE it belongs to.
struct CapLayer
{
    float scale, lift;
    float smoothing;  // how much of one Laplacian pass this ring takes: the skin edge hugs the rim
    float jitter;     // multiplier on the ring's deterministic radial jitter (fat is deliberately uneven)
    float radial;     // per-vertex radial irregularity as a fraction of the ring radius (bone is not a circle)
    float relief;     // amplitude of the smooth normal-direction relief noise (fraction of the loop radius)
    CapZone bandZone; // the band between the previous layer and this one
};
// Skin ~3% of the radius, fat ~4% and uneven, a darker clotted band, then muscle
// in to the centre; limb cuts end the muscle at 0.22 with a thin, small, irregular
// bone ring around a marrow core. Layers repeat a zone to subdivide its band so
// the relief noise has interior vertices to move; lifts domed outward for muscle,
// recessed for fat/clot, bone proud, marrow sunk (the centre vertex).
// {scale, lift, smoothing, jitter, radial, relief, zone}
constexpr CapLayer kPlainLayers[] = {{0.97f, -0.015f, 0.3f, 1.0f, 0.00f, 0.015f, kZoneSkin},
                                     {0.925f, -0.050f, 0.5f, 7.0f, 0.00f, 0.030f, kZoneFat},
                                     {0.865f, -0.060f, 0.6f, 4.0f, 0.03f, 0.040f, kZoneClot},
                                     {0.80f, -0.065f, 0.8f, 3.0f, 0.04f, 0.040f, kZoneClot},
                                     {0.66f, 0.000f, 1.0f, 1.0f, 0.03f, 0.030f, kZoneMuscle},
                                     {0.50f, 0.050f, 1.0f, 1.0f, 0.03f, 0.030f, kZoneMuscle},
                                     {0.30f, 0.090f, 1.0f, 1.0f, 0.03f, 0.030f, kZoneMuscle}};
constexpr CapLayer kLimbLayers[] = {{0.97f, -0.015f, 0.3f, 1.0f, 0.00f, 0.015f, kZoneSkin},
                                    {0.925f, -0.050f, 0.5f, 7.0f, 0.00f, 0.030f, kZoneFat},
                                    {0.865f, -0.060f, 0.6f, 4.0f, 0.03f, 0.040f, kZoneClot},
                                    {0.80f, -0.065f, 0.8f, 3.0f, 0.04f, 0.040f, kZoneClot},
                                    {0.68f, 0.000f, 1.0f, 1.0f, 0.03f, 0.030f, kZoneMuscle},
                                    {0.55f, 0.040f, 1.0f, 1.0f, 0.03f, 0.030f, kZoneMuscle},
                                    {0.42f, 0.060f, 1.0f, 1.0f, 0.04f, 0.030f, kZoneMuscle},
                                    {0.30f, 0.070f, 1.0f, 1.0f, 0.05f, 0.030f, kZoneMuscle},
                                    {0.22f, 0.070f, 1.0f, 1.0f, 0.07f, 0.070f, kZoneMuscle},
                                    {0.13f, 0.140f, 1.0f, 1.0f, 0.16f, 0.030f, kZoneBone}};
// Torn-tissue cap over one cut loop. `points` are the welded boundary points,
// `normal` faces away from the piece. The rim is the boundary itself (it must
// seal the skin); every inner ring is an in-plane Laplacian-smoothed copy of
// the one outside it, scaled toward the centre, with a few percent of
// deterministic jitter, so the surface follows the rim's shape instead of
// fanning out in flaps. Every triangle is validated (positive area in the cap
// plane, facing the cap normal); a loop that folds is retried with weaker
// inset and smoothing and finally keeps the plain fan.
enum class RingResult
{
    Built,
    NotStarShaped, // a band triangle has negative area: weaker inset cannot help, try another pivot
    Folded         // degenerate or too steep: retry weaker
};
RingResult addRingCap(CapMesh &cap, const std::vector<V> &points, V normal, V centre, bool limb, float uvScale,
                      float radius, float strength, bool flaps)
{
    const size_t n = points.size();
    const CapLayer *layers = limb ? kLimbLayers : kPlainLayers;
    const size_t layerCount = limb ? sizeof(kLimbLayers) / sizeof(CapLayer) : sizeof(kPlainLayers) / sizeof(CapLayer);
    const V tangent = normalize3(cross3(normal, std::abs(normal[1]) < 0.9f ? V{0, 1, 0} : V{1, 0, 0}));
    const V bitangent = cross3(normal, tangent);
    // Cap-plane coordinates relative to the centre: x along tangent, y along
    // bitangent, z along the normal. Ring 0 is the boundary, wound CCW about N.
    std::vector<std::array<float, 3>> ring(n);
    for (size_t i = 0; i < n; ++i)
    {
        const V d = sub3(points[i], centre);
        ring[i] = {dot3(d, tangent), dot3(d, bitangent), dot3(d, normal)};
    }
    double area2 = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const auto &a = ring[i], &b = ring[(i + 1) % n];
        area2 += static_cast<double>(a[0]) * b[1] - static_cast<double>(b[0]) * a[1];
    }
    if (area2 < 0)
        std::reverse(ring.begin(), ring.end());
    std::vector<V> boundary = points;
    if (area2 < 0)
        std::reverse(boundary.begin(), boundary.end());

    // Rings keep each boundary point's polar angle and move only along its
    // ray (radius) and the normal: the radius is Laplacian-smoothed, scaled
    // toward the centre and always kept inside the ring outside it, so every
    // band triangle stays positively oriented in the cap plane (no folds).
    std::vector<float> angle(n);
    for (size_t i = 0; i < n; ++i)
        angle[i] = std::atan2(ring[i][1], ring[i][0]);
    std::vector<std::vector<std::array<float, 3>>> rings{ring};
    std::vector<float> rho(n), height(n);
    for (size_t i = 0; i < n; ++i)
    {
        rho[i] = std::sqrt(ring[i][0] * ring[i][0] + ring[i][1] * ring[i][1]);
        height[i] = ring[i][2];
    }
    float previousScale = 1.0f;
    for (size_t j = 0; j < layerCount; ++j)
    {
        const CapLayer &layer = layers[j];
        const float s = 1.0f - (1.0f - layer.scale) * strength;
        const float ratio = s / previousScale;
        std::vector<float> nextRho(n), nextHeight(n);
        for (size_t i = 0; i < n; ++i)
        {
            const size_t before = (i + n - 1) % n, after = (i + 1) % n;
            const float smoothRho = (rho[before] + 2.0f * rho[i] + rho[after]) * 0.25f;
            const float smoothHeight = (height[before] + 2.0f * height[i] + height[after]) * 0.25f;
            const float blendRho = rho[i] + (smoothRho - rho[i]) * strength * layer.smoothing;
            const float blendHeight = height[i] + (smoothHeight - height[i]) * strength * layer.smoothing;
            // Jitter: a few percent of the local edge length, deterministic.
            const float edge = std::sqrt((rho[after] * std::cos(angle[after]) - rho[i] * std::cos(angle[i])) *
                                             (rho[after] * std::cos(angle[after]) - rho[i] * std::cos(angle[i])) +
                                         (rho[after] * std::sin(angle[after]) - rho[i] * std::sin(angle[i])) *
                                             (rho[after] * std::sin(angle[after]) - rho[i] * std::sin(angle[i])));
            const float jr = (2.0f * positionNoise(boundary[i], 10 + static_cast<uint32_t>(j)) - 1.0f) * 0.04f * edge * layer.jitter;
            const float jz = (2.0f * positionNoise(boundary[i], 30 + static_cast<uint32_t>(j)) - 1.0f) * 0.05f * edge;
            // Per-vertex radial irregularity (bone is not a circle).
            const float rr = (2.0f * positionNoise(boundary[i], 50 + static_cast<uint32_t>(j)) - 1.0f) * layer.radial *
                             blendRho * ratio;
            // Never reach the ring outside along the same ray.
            nextRho[i] = std::max(std::min(blendRho * ratio + jr + rr, rho[i] * 0.97f), 0.03f * radius);
            // Smooth lumpy relief along the normal, from the ring's own plane position.
            const float px = nextRho[i] * std::cos(angle[i]), py = nextRho[i] * std::sin(angle[i]);
            // Two octaves: broad torn swells and a smaller lumpy layer.
            const float lump = 0.65f * (2.0f * smoothNoise2(px / (0.8f * radius) + 7.0f, py / (0.8f * radius) + 3.0f,
                                                            100 + static_cast<uint32_t>(j)) - 1.0f) +
                               0.35f * (2.0f * smoothNoise2(px / (0.3f * radius) + 1.0f, py / (0.3f * radius) + 9.0f,
                                                            140 + static_cast<uint32_t>(j)) - 1.0f);
            // A few small torn ridges / tags of tissue on the muscle, away from the rim.
            float tag = 0.0f;
            if (layer.bandZone == kZoneMuscle)
            {
                const float field = smoothNoise2(px / (0.22f * radius) + 4.0f, py / (0.22f * radius) + 2.0f, 180);
                const float gate = smoothNoise2(px / (0.7f * radius) + 5.0f, py / (0.7f * radius) + 8.0f, 181);
                const float edgeDistance = std::abs(field - 0.5f);
                tag = (1.0f - std::min(1.0f, edgeDistance / 0.06f)) * std::max(0.0f, std::min(1.0f, (gate - 0.55f) / 0.2f)) * 0.07f;
            }
            nextHeight[i] = blendHeight * ratio * 0.5f + (layer.lift + layer.relief * lump + tag) * radius * strength + jz;
        }
        previousScale = s;
        rho = std::move(nextRho);
        height = std::move(nextHeight);
        std::vector<std::array<float, 3>> next(n);
        for (size_t i = 0; i < n; ++i)
            next[i] = {rho[i] * std::cos(angle[i]), rho[i] * std::sin(angle[i]), height[i]};
        rings.push_back(std::move(next));
    }
    const float centreLift = (limb ? -0.09f - 0.04f * positionNoise(centre, 40) : 0.09f + 0.05f * positionNoise(centre, 40)) * radius * strength;

    // ---- Cap-plane vertices ------------------------------------------------
    // Everything below works in cap-plane coordinates (x along tangent, y along
    // bitangent, h along the normal) and converts to model space at the end.
    struct LocalVertex
    {
        float x, y, h;
        float t;       // muscle annulus parameter: 0 inner edge .. 1 outer edge (muscle vertices only)
        bool muscle;   // free muscle-interior vertex (gets the torn displacement)
    };
    std::vector<LocalVertex> lv;
    lv.reserve(rings.size() * n + 64);
    for (const auto &r : rings)
        for (const auto &q : r)
            lv.push_back({q[0], q[1], q[2], 0.0f, false});
    const uint32_t centreLocal = static_cast<uint32_t>(rings.size() * n);
    lv.push_back({0.0f, 0.0f, centreLift, 0.0f, false});
    const auto index = [&](size_t layer, size_t i) { return static_cast<uint32_t>(layer * n + i % n); };

    // Muscle region: the bands whose zone is muscle, plus the centre fan on a
    // plain cut. Its outer boundary is ring `outerRing` (shared with the clot
    // band); on a limb cut its inner boundary is the ring the bone band starts at.
    size_t firstMuscle = layerCount, lastMuscle = 0;
    for (size_t j = 0; j < layerCount; ++j)
        if (layers[j].bandZone == kZoneMuscle)
        {
            firstMuscle = std::min(firstMuscle, j);
            lastMuscle = std::max(lastMuscle, j);
        }
    const size_t outerRing = firstMuscle, innerRing = lastMuscle + 1;
    for (size_t k = outerRing; k <= innerRing && k < rings.size(); ++k)
        for (size_t i = 0; i < n; ++i)
        {
            const LocalVertex &outer = lv[index(outerRing, i)], &inner = lv[index(innerRing, i)];
            LocalVertex &v = lv[index(k, i)];
            const float ro = std::sqrt(outer.x * outer.x + outer.y * outer.y);
            const float ri = limb ? std::sqrt(inner.x * inner.x + inner.y * inner.y) : 0.0f;
            const float rk = std::sqrt(v.x * v.x + v.y * v.y);
            v.t = ro > ri + 1e-9f ? std::min(1.0f, std::max(0.0f, (rk - ri) / (ro - ri))) : 0.0f;
            v.muscle = k > outerRing && (k < innerRing || !limb);
        }
    lv[centreLocal].muscle = !limb;
    lv[centreLocal].t = 0.0f;

    struct LocalTriangle
    {
        uint32_t v[3];
        size_t zone;
    };
    std::vector<LocalTriangle> tris;
    for (size_t j = 0; j + 1 < rings.size(); ++j)
    {
        const size_t zone = layers[j].bandZone;
        for (size_t i = 0; i < n; ++i)
        {
            tris.push_back({{index(j, i), index(j, i + 1), index(j + 1, i + 1)}, zone});
            tris.push_back({{index(j, i), index(j + 1, i + 1), index(j + 1, i)}, zone});
        }
    }
    // The innermost band is the fan: marrow for limbs, muscle otherwise.
    for (size_t i = 0; i < n; ++i)
        tris.push_back({{index(rings.size() - 1, i), index(rings.size() - 1, i + 1), centreLocal},
                        limb ? static_cast<size_t>(kZoneMarrow) : static_cast<size_t>(kZoneMuscle)});

    const auto area2d = [&](uint32_t a, uint32_t b, uint32_t c) {
        return 0.5f * ((lv[b].x - lv[a].x) * (lv[c].y - lv[a].y) - (lv[c].x - lv[a].x) * (lv[b].y - lv[a].y));
    };
    const auto localWorld = [&](float x, float y, float h) {
        return add(add(centre, add(scale3(tangent, x), scale3(bitangent, y))), scale3(normal, h));
    };
    const float minArea = 1e-4f * radius * radius;

    // ---- Non-concentric muscle: scattered points, then edge flips ----------
    // Split the largest muscle triangles with a deterministic jittered interior
    // point (1 -> 3, always valid, boundaries untouched), then Lawson-flip the
    // interior edges so the triangulation stops following the rings.
    {
        std::vector<size_t> candidates;
        for (size_t t = 0; t < tris.size(); ++t)
            if (tris[t].zone == kZoneMuscle && area2d(tris[t].v[0], tris[t].v[1], tris[t].v[2]) > 40.0f * minArea)
                candidates.push_back(t);
        std::stable_sort(candidates.begin(), candidates.end(), [&](size_t a, size_t b) {
            return area2d(tris[a].v[0], tris[a].v[1], tris[a].v[2]) > area2d(tris[b].v[0], tris[b].v[1], tris[b].v[2]);
        });
        size_t muscleCount = 0;
        for (const auto &t : tris)
            muscleCount += t.zone == kZoneMuscle;
        // Big loops only get the torn displacement: scatter and flips cost O(n^2).
        const size_t splits = n > 40 ? 0 : std::min(candidates.size(), std::max<size_t>(1, std::min<size_t>(muscleCount / 2, 12)));
        for (size_t s = 0; s < splits; ++s)
        {
            const size_t ti = candidates[s];
            const uint32_t a = tris[ti].v[0], b = tris[ti].v[1], c = tris[ti].v[2];
            const V seed = localWorld((lv[a].x + lv[b].x + lv[c].x) / 3.0f, (lv[a].y + lv[b].y + lv[c].y) / 3.0f, 0.0f);
            float w[3];
            for (int k = 0; k < 3; ++k)
                w[k] = 0.22f + 0.56f * positionNoise(seed, 200 + static_cast<uint32_t>(k));
            const float sum = w[0] + w[1] + w[2];
            for (float &x : w)
                x /= sum;
            LocalVertex p;
            p.x = w[0] * lv[a].x + w[1] * lv[b].x + w[2] * lv[c].x;
            p.y = w[0] * lv[a].y + w[1] * lv[b].y + w[2] * lv[c].y;
            p.h = w[0] * lv[a].h + w[1] * lv[b].h + w[2] * lv[c].h;
            p.t = w[0] * lv[a].t + w[1] * lv[b].t + w[2] * lv[c].t;
            p.muscle = true;
            const uint32_t pi = static_cast<uint32_t>(lv.size());
            lv.push_back(p);
            tris[ti] = {{a, b, pi}, kZoneMuscle};
            tris.push_back({{b, c, pi}, kZoneMuscle});
            tris.push_back({{c, a, pi}, kZoneMuscle});
        }
        for (int pass = 0; pass < (splits ? 2 : 0); ++pass)
        {
            // Flat sorted edge list instead of a map of vectors: two entries with
            // the same key are the two muscle triangles sharing an interior edge.
            std::vector<std::pair<uint64_t, uint32_t>> edgeList;
            edgeList.reserve(tris.size() * 3);
            for (size_t t = 0; t < tris.size(); ++t)
                if (tris[t].zone == kZoneMuscle)
                    for (int e = 0; e < 3; ++e)
                    {
                        const uint32_t u = tris[t].v[e], v = tris[t].v[(e + 1) % 3];
                        edgeList.push_back({(static_cast<uint64_t>(std::min(u, v)) << 32) | std::max(u, v),
                                            static_cast<uint32_t>(t)});
                    }
            std::sort(edgeList.begin(), edgeList.end());
            std::vector<char> touched(tris.size(), 0);
            bool flipped = false;
            for (size_t e0 = 0; e0 + 1 < edgeList.size(); ++e0)
            {
                if (edgeList[e0].first != edgeList[e0 + 1].first || (e0 + 2 < edgeList.size() && edgeList[e0 + 2].first == edgeList[e0].first))
                    continue;
                const std::pair<uint32_t, uint32_t> edge{static_cast<uint32_t>(edgeList[e0].first >> 32),
                                                         static_cast<uint32_t>(edgeList[e0].first & 0xFFFFFFFFu)};
                const size_t owners[2] = {edgeList[e0].second, edgeList[e0 + 1].second};
                ++e0; // the pair is consumed
                if (touched[owners[0]] || touched[owners[1]])
                    continue;
                // Orient: t1 = (a, b, c), t2 = (b, a, d).
                uint32_t a = 0, b = 0, c = 0, d = 0;
                bool found = false, haveD = false;
                for (int e = 0; e < 3 && !found; ++e)
                {
                    const auto &t1 = tris[owners[0]].v;
                    if (std::min(t1[e], t1[(e + 1) % 3]) == edge.first && std::max(t1[e], t1[(e + 1) % 3]) == edge.second)
                    {
                        a = t1[e];
                        b = t1[(e + 1) % 3];
                        c = t1[(e + 2) % 3];
                        found = true;
                    }
                }
                const auto &t2 = tris[owners[1]].v;
                for (int e = 0; e < 3; ++e)
                    if (t2[e] == b && t2[(e + 1) % 3] == a)
                    {
                        d = t2[(e + 2) % 3];
                        haveD = true;
                    }
                if (!found || !haveD)
                    continue;
                // Delaunay: flip when d lies inside the circumcircle of (a, b, c).
                const double ax = lv[a].x - lv[d].x, ay = lv[a].y - lv[d].y, bx = lv[b].x - lv[d].x, by = lv[b].y - lv[d].y,
                             cx = lv[c].x - lv[d].x, cy = lv[c].y - lv[d].y;
                const double det = (ax * ax + ay * ay) * (bx * cy - cx * by) - (bx * bx + by * by) * (ax * cy - cx * ay) +
                                   (cx * cx + cy * cy) * (ax * by - bx * ay);
                if (!(det > 1e-9))
                    continue;
                // The new triangles (c, a, d) and (c, d, b) must both be positive.
                if (!(area2d(c, a, d) > minArea) || !(area2d(c, d, b) > minArea))
                    continue;
                tris[owners[0]] = {{c, a, d}, kZoneMuscle};
                tris[owners[1]] = {{c, d, b}, kZoneMuscle};
                touched[owners[0]] = touched[owners[1]] = 1;
                flipped = true;
            }
            if (!flipped)
                break;
        }
    }

    // ---- Torn displacement on the free muscle vertices ---------------------
    // Ridged and billow noise, stretched strand bundles along the fibre (x)
    // axis, pits where blood pools and a few creases that step the surface; the
    // blend weight is zero on the zone boundaries so fat/clot/bone stay welded.
    {
        const float unit = radius * strength;
        const auto smoothstep = [](float e0, float e1, float x) {
            const float t = std::min(1.0f, std::max(0.0f, (x - e0) / (e1 - e0)));
            return t * t * (3.0f - 2.0f * t);
        };
        struct Crease
        {
            float cx, cy, dx, dy, sign;
        };
        Crease creases[3];
        for (int k = 0; k < 3; ++k)
        {
            const float angle2 = 6.2831853f * positionNoise(centre, 300 + static_cast<uint32_t>(k));
            creases[k] = {(positionNoise(centre, 310 + static_cast<uint32_t>(k)) - 0.5f) * 0.9f,
                          (positionNoise(centre, 320 + static_cast<uint32_t>(k)) - 0.5f) * 0.9f, std::cos(angle2),
                          std::sin(angle2), positionNoise(centre, 330 + static_cast<uint32_t>(k)) > 0.5f ? 1.0f : -1.0f};
        }
        for (LocalVertex &v : lv)
        {
            if (!v.muscle)
                continue;
            const float u = v.x / radius, w = v.y / radius;
            const float ridged = 1.0f - std::abs(2.0f * smoothNoise2(u * 1.6f + 3.0f, w * 1.6f + 5.0f, 210) - 1.0f);
            const float billow = std::abs(2.0f * smoothNoise2(u * 3.4f + 1.0f, w * 3.4f + 7.0f, 211) - 1.0f);
            float torn = 0.07f * (ridged - 0.5f) + 0.05f * (billow - 0.5f);
            const float strandField = 1.0f - std::abs(2.0f * smoothNoise2(w * 7.0f + 2.0f, u * 0.9f + 4.0f, 212) - 1.0f);
            torn += 0.05f * smoothstep(0.55f, 0.95f, strandField);
            torn -= 0.09f * smoothstep(0.72f, 0.92f, smoothNoise2(u * 4.2f + 8.0f, w * 4.2f + 1.0f, 213));
            for (const Crease &c : creases)
            {
                const float rx = u - c.cx, ry = w - c.cy;
                const float along = rx * c.dx + ry * c.dy, across = -rx * c.dy + ry * c.dx;
                const float fade = 1.0f - smoothstep(0.27f, 0.45f, std::abs(along));
                torn += c.sign * 0.07f * std::max(-1.0f, std::min(1.0f, across / 0.03f)) * 0.5f * fade;
                torn -= 0.04f * fade * std::exp(-(across / 0.025f) * (across / 0.025f));
            }
            torn = std::max(-0.15f, std::min(0.15f, torn));
            const float weight = smoothstep(0.0f, 0.25f, 1.0f - v.t) * (limb ? smoothstep(0.0f, 0.25f, v.t) : 1.0f);
            v.h += weight * torn * unit;
        }
    }

    // ---- Model-space vertices, validation ----------------------------------
    const size_t base = cap.vertices.size();
    for (const V &p : boundary)
        cap.vertices.push_back({p, normal, 0, 0}); // the rim is the cut itself, bit for bit
    for (size_t k = n; k < lv.size(); ++k)
        cap.vertices.push_back({localWorld(lv[k].x, lv[k].y, lv[k].h), normal, 0, 0});
    bool valid = true, negative = false;
    const auto check = [&](const LocalTriangle &t) {
        const V &pa = cap.vertices[base + t.v[0]].p, &pb = cap.vertices[base + t.v[1]].p, &pc = cap.vertices[base + t.v[2]].p;
        const V face = cross3(sub3(pb, pa), sub3(pc, pa));
        const float length = std::sqrt(dot3(face, face));
        const float planar = 0.5f * dot3(face, normal);
        if (planar < minArea || !(dot3(face, normal) >= 0.05f * length))
        {
            if (valid && strength == 1.0f)
                CAP_STAT(planar < 0 ? 5 : (planar < minArea ? 6 : 7));
            if (planar < 0)
                negative = true;
            valid = false;
        }
    };
    for (const LocalTriangle &t : tris)
        check(t);
    if (!valid)
    {
        cap.vertices.resize(base);
        return negative ? RingResult::NotStarShaped : RingResult::Folded;
    }

    // ---- Ragged flaps at the rim -------------------------------------------
    // A few small torn tissue flaps attached to rim edges, in the skin / blood
    // film material: some fold inward over the cut and rise, some droop out.
    // The rim vertices stay the exact (welded) cut points.
    std::vector<LocalTriangle> flapTris;
    if (flaps && n >= 5)
    {
        size_t made = 0;
        bool previous = false;
        for (size_t i = 0; i < n && made < 4; ++i)
        {
            const bool pick = !previous && positionNoise(boundary[i], 60) > 0.6f;
            previous = pick;
            if (!pick)
                continue;
            const V &p0 = boundary[i], &p1 = boundary[(i + 1) % n];
            const V mid = scale3(add(p0, p1), 0.5f);
            const V edge = sub3(p1, p0);
            const float length = std::sqrt(dot3(edge, edge));
            const V toRim = sub3(mid, centre);
            const V outward = normalize3(sub3(toRim, scale3(normal, dot3(toRim, normal))));
            const bool inward = positionNoise(boundary[i], 61) > 0.5f;
            const float reach = std::min(length * (0.45f + 0.5f * positionNoise(boundary[i], 62)), 0.09f * radius);
            const float lift = (inward ? 1.0f : -0.6f) * (0.03f + 0.04f * positionNoise(boundary[i], 63)) * radius * strength;
            const V apex = add(add(mid, scale3(outward, inward ? -reach : reach)), scale3(normal, lift));
            const V face = cross3(sub3(p1, p0), sub3(apex, p0));
            const float len = std::sqrt(dot3(face, face));
            if (!(len > 1e-9f) || std::abs(dot3(face, normal)) < 0.15f * len)
                continue; // would be edge-on to the cut plane
            const uint32_t apexIndex = static_cast<uint32_t>(cap.vertices.size() - base);
            cap.vertices.push_back({apex, normal, 0, 0});
            if (dot3(face, normal) > 0)
                flapTris.push_back({{static_cast<uint32_t>(i), static_cast<uint32_t>((i + 1) % n), apexIndex}, kZoneSkin});
            else
                flapTris.push_back({{static_cast<uint32_t>((i + 1) % n), static_cast<uint32_t>(i), apexIndex}, kZoneSkin});
            ++made;
            CAP_STAT(9);
        }
    }
    for (const LocalTriangle &t : flapTris)
        check(t);
    if (!valid)
    {
        cap.vertices.resize(base);
        return negative ? RingResult::NotStarShaped : RingResult::Folded;
    }
    tris.insert(tris.end(), flapTris.begin(), flapTris.end());

    // ---- Normals: smooth, with faceted creases ------------------------------
    std::vector<V> accumulated(cap.vertices.size() - base, V{0, 0, 0});
    std::vector<V> faceNormal(tris.size());
    for (size_t t = 0; t < tris.size(); ++t)
    {
        const V &a = cap.vertices[base + tris[t].v[0]].p, &b = cap.vertices[base + tris[t].v[1]].p,
                &c = cap.vertices[base + tris[t].v[2]].p;
        const V face = cross3(sub3(b, a), sub3(c, a));
        faceNormal[t] = normalize3(face);
        for (const uint32_t v : tris[t].v)
            accumulated[v] = add(accumulated[v], face);
    }
    for (size_t k = 0; k < accumulated.size(); ++k)
    {
        const V smoothed = normalize3(accumulated[k]);
        cap.vertices[base + k].n = dot3(smoothed, normal) > 0.1f ? smoothed : normal;
    }
    // Steep muscle triangles (a crease or cliff) get their own flat-shaded
    // vertices, so the tear catches light sharply; flaps are flat too.
    for (size_t t = 0; t < tris.size(); ++t)
    {
        float lo = 1e30f, hi = -1e30f, longest = 0.0f;
        for (int e = 0; e < 3; ++e)
        {
            const LocalVertex *va = e < 3 && tris[t].v[e] < lv.size() ? &lv[tris[t].v[e]] : nullptr;
            const LocalVertex *vb = tris[t].v[(e + 1) % 3] < lv.size() ? &lv[tris[t].v[(e + 1) % 3]] : nullptr;
            if (!va || !vb)
                continue;
            lo = std::min(lo, va->h);
            hi = std::max(hi, va->h);
            longest = std::max(longest, std::sqrt((va->x - vb->x) * (va->x - vb->x) + (va->y - vb->y) * (va->y - vb->y)));
        }
        const bool flap = tris[t].zone == kZoneSkin && tris[t].v[2] >= lv.size();
        const bool steep = tris[t].zone == kZoneMuscle && longest > 1e-9f && (hi - lo) / longest > 0.45f;
        if (!steep && !flap)
            continue;
        for (uint32_t &v : tris[t].v)
        {
            CapVertex copy = cap.vertices[base + v];
            copy.n = faceNormal[t];
            v = static_cast<uint32_t>(cap.vertices.size() - base);
            cap.vertices.push_back(copy);
        }
    }
    for (size_t k = base; k < cap.vertices.size(); ++k)
    {
        const V &p = cap.vertices[k].p;
        cap.vertices[k].u = dot3(p, tangent) * uvScale;
        cap.vertices[k].v = dot3(p, bitangent) * uvScale;
    }
    for (const LocalTriangle &t : tris)
        for (const uint32_t v : t.v)
            cap.indices[t.zone].push_back(static_cast<uint32_t>(base + v));
    return RingResult::Built;
}
// The plain fan from the loop centroid: the fallback for loops that are
// degenerate, huge, far from planar, or that fold when ringed. Same winding
// logic as the original cap.
void addFanCap(CapMesh &cap, const std::vector<V> &points, V normal, V centre, float uvScale)
{
    const size_t n = points.size();
    const V tangent = normalize3(cross3(normal, std::abs(normal[1]) < 0.9f ? V{0, 1, 0} : V{1, 0, 0}));
    const V bitangent = cross3(normal, tangent);
    const size_t base = cap.vertices.size();
    for (const V &p : points)
        cap.vertices.push_back({p, normal, dot3(p, tangent) * uvScale, dot3(p, bitangent) * uvScale});
    cap.vertices.push_back({centre, normal, dot3(centre, tangent) * uvScale, dot3(centre, bitangent) * uvScale});
    const uint32_t centreIndex = static_cast<uint32_t>(base + n);
    for (size_t i = 0; i < n; ++i)
    {
        uint32_t p0 = static_cast<uint32_t>(base + i), p1 = static_cast<uint32_t>(base + (i + 1 == n ? 0 : i + 1));
        if (dot3(cross3(sub3(cap.vertices[p0].p, centre), sub3(cap.vertices[p1].p, centre)), normal) < 0)
            std::swap(p0, p1);
        cap.indices[kZoneMuscle].push_back(centreIndex);
        cap.indices[kZoneMuscle].push_back(p0);
        cap.indices[kZoneMuscle].push_back(p1);
    }
}
// ---- Ear-clipped caps -------------------------------------------------------
// Loops that rings cannot follow (not star-shaped, non-planar, tiny, three
// points) are triangulated as the polygons they are: projected into the cap
// plane (Newell normal) and ear-clipped, so a simple loop of n points gives
// exactly n-2 triangles and no flaps. Where it does not self-intersect, a thin
// skin band and a fat band are inset along the rim edges; otherwise the whole
// loop is muscle.
struct P2
{
    float x, y;
};
float cross2(const P2 &o, const P2 &a, const P2 &b)
{
    return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
}
bool segmentsCross(const P2 &a, const P2 &b, const P2 &c, const P2 &d)
{
    const float d1 = cross2(a, b, c), d2 = cross2(a, b, d), d3 = cross2(c, d, a), d4 = cross2(c, d, b);
    return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0)) && d1 != 0 && d2 != 0 && d3 != 0 && d4 != 0;
}
// Does the closed polygon cross itself? (O(n^2); callers cap n.) On a hit,
// `first`/`second` are the indices of the two crossing edges' start points.
bool selfIntersects(const std::vector<P2> &poly, size_t *first = nullptr, size_t *second = nullptr)
{
    const size_t n = poly.size();
    for (size_t i = 0; i < n; ++i)
        for (size_t j = i + 2; j < n; ++j)
        {
            if (i == 0 && j == n - 1)
                continue;
            if (segmentsCross(poly[i], poly[(i + 1) % n], poly[j], poly[(j + 1) % n]))
            {
                if (first)
                    *first = i;
                if (second)
                    *second = j;
                return true;
            }
        }
    return false;
}
// Ear-clips a CCW polygon. Returns index triples into `poly`; empty on failure.
// Collinear vertices are removed without a triangle once no true ear remains.
std::vector<std::array<uint32_t, 3>> earClip(const std::vector<P2> &poly, float epsilon)
{
    const size_t n = poly.size();
    std::vector<std::array<uint32_t, 3>> out;
    std::vector<uint32_t> idx(n);
    for (size_t i = 0; i < n; ++i)
        idx[i] = static_cast<uint32_t>(i);
    size_t guard = 0;
    while (idx.size() > 3 && guard++ < n * n + 8)
    {
        bool clipped = false;
        for (size_t k = 0; k < idx.size() && !clipped; ++k)
        {
            const size_t m = idx.size();
            const uint32_t ia = idx[(k + m - 1) % m], ib = idx[k], ic = idx[(k + 1) % m];
            const P2 &a = poly[ia], &b = poly[ib], &c = poly[ic];
            if (!(cross2(a, b, c) > epsilon))
                continue;
            bool empty = true;
            for (size_t q = 0; q < m && empty; ++q)
            {
                const uint32_t iq = idx[q];
                if (iq == ia || iq == ib || iq == ic)
                    continue;
                const P2 &p = poly[iq];
                if (cross2(a, b, p) >= -epsilon && cross2(b, c, p) >= -epsilon && cross2(c, a, p) >= -epsilon)
                    empty = false;
            }
            if (!empty)
                continue;
            out.push_back({ia, ib, ic});
            idx.erase(idx.begin() + static_cast<std::ptrdiff_t>(k));
            clipped = true;
        }
        if (clipped)
            continue;
        // No ear: drop a collinear/degenerate vertex (no triangle), else fail.
        bool dropped = false;
        for (size_t k = 0; k < idx.size() && !dropped; ++k)
        {
            const size_t m = idx.size();
            if (std::abs(cross2(poly[idx[(k + m - 1) % m]], poly[idx[k]], poly[idx[(k + 1) % m]])) <= epsilon)
            {
                idx.erase(idx.begin() + static_cast<std::ptrdiff_t>(k));
                dropped = true;
            }
        }
        if (!dropped)
            return {};
    }
    if (idx.size() == 3 && cross2(poly[idx[0]], poly[idx[1]], poly[idx[2]]) > epsilon)
        out.push_back({idx[0], idx[1], idx[2]});
    return out;
}
// Returns false when the loop cannot be ear-clipped (self-intersecting or
// degenerate); `banded` tells whether the inset skin/fat bands were built.
bool addEarCap(CapMesh &cap, const std::vector<V> &points, V normal, V centre, float uvScale, bool wantBands,
               bool &banded)
{
    banded = false;
    size_t n = points.size();
    if (n < 3 || n > 300)
        return false;
    if (n == 3)
    {
        // A triangle is its own triangulation (no allocation: svapcbed has tens
        // of thousands of these).
        const size_t base3 = cap.vertices.size();
        const V tangent3 = normalize3(cross3(normal, std::abs(normal[1]) < 0.9f ? V{0, 1, 0} : V{1, 0, 0}));
        const V bitangent3 = cross3(normal, tangent3);
        for (const V &p : points)
            cap.vertices.push_back({p, normal, dot3(p, tangent3) * uvScale, dot3(p, bitangent3) * uvScale});
        const V face = cross3(sub3(points[1], points[0]), sub3(points[2], points[0]));
        if (!(dot3(face, face) > 0))
        {
            cap.vertices.resize(base3);
            return false;
        }
        const bool flip = dot3(face, normal) < 0;
        auto &list = cap.indices[kZoneMuscle];
        list.push_back(static_cast<uint32_t>(base3));
        list.push_back(static_cast<uint32_t>(base3 + (flip ? 2 : 1)));
        list.push_back(static_cast<uint32_t>(base3 + (flip ? 1 : 2)));
        return true;
    }
    const V tangent = normalize3(cross3(normal, std::abs(normal[1]) < 0.9f ? V{0, 1, 0} : V{1, 0, 0}));
    const V bitangent = cross3(normal, tangent);
    std::vector<P2> poly(n);
    std::vector<float> height(n);
    float extent = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const V d = sub3(points[i], centre);
        poly[i] = {dot3(d, tangent), dot3(d, bitangent)};
        height[i] = dot3(d, normal);
        extent = std::max(extent, std::max(std::abs(poly[i].x), std::abs(poly[i].y)));
    }
    if (!(extent > 1e-6f))
        return false;
    std::vector<V> boundary = points;
    double area2 = 0;
    for (size_t i = 0; i < n; ++i)
        area2 += static_cast<double>(poly[i].x) * poly[(i + 1) % n].y - static_cast<double>(poly[(i + 1) % n].x) * poly[i].y;
    if (area2 < 0)
    {
        std::reverse(poly.begin(), poly.end());
        std::reverse(height.begin(), height.end());
        std::reverse(boundary.begin(), boundary.end());
    }
    const float epsilon = 1e-7f * extent * extent;
    // A self-crossing loop: remove the sharpest spike vertex among the
    // vertices of the crossing edges and look again (a handful of times).
    for (int repair = 0; repair < 8; ++repair)
    {
        size_t e0 = 0, e1 = 0;
        if (!selfIntersects(poly, &e0, &e1))
            break;
        if (n <= 3)
            return false;
        const size_t candidates[4] = {e0, (e0 + 1) % n, e1, (e1 + 1) % n};
        size_t worst = candidates[0];
        float best = 1e30f;
        for (const size_t c : candidates)
        {
            const float turn = std::abs(cross2(poly[(c + n - 1) % n], poly[c], poly[(c + 1) % n]));
            if (turn < best)
            {
                best = turn;
                worst = c;
            }
        }
        poly.erase(poly.begin() + static_cast<std::ptrdiff_t>(worst));
        height.erase(height.begin() + static_cast<std::ptrdiff_t>(worst));
        boundary.erase(boundary.begin() + static_cast<std::ptrdiff_t>(worst));
        --n;
    }
    if (selfIntersects(poly))
        return false;
    const auto position = [&](const P2 &p, float h) {
        return add(add(centre, add(scale3(tangent, p.x), scale3(bitangent, p.y))), scale3(normal, h));
    };
    const size_t base = cap.vertices.size();
    const auto pushVertex = [&](V p) {
        cap.vertices.push_back({p, normal, dot3(p, tangent) * uvScale, dot3(p, bitangent) * uvScale});
    };
    // Rim vertices exactly as given.
    for (const V &p : boundary)
        pushVertex(p);

    // Inset rings along the rim edges (skin ~5% of the extent, fat ~8% more),
    // kept only when each is simple, wound the same way and every band
    // triangle has positive area.
    std::vector<std::vector<P2>> insets;
    std::vector<std::vector<float>> insetHeight;
    if (wantBands && n >= 5 && n <= 256)
    {
        const float depth[2] = {0.03f * extent, 0.07f * extent};
        for (const float d : depth)
        {
            std::vector<P2> ring(n);
            std::vector<float> h(n);
            for (size_t i = 0; i < n; ++i)
            {
                const P2 &prev = poly[(i + n - 1) % n], &cur = poly[i], &next = poly[(i + 1) % n];
                const auto left = [](const P2 &a, const P2 &b) {
                    const float ex = b.x - a.x, ey = b.y - a.y, l = std::sqrt(ex * ex + ey * ey);
                    return l > 1e-12f ? P2{-ey / l, ex / l} : P2{0, 0};
                };
                const P2 l0 = left(prev, cur), l1 = left(cur, next);
                P2 m{l0.x + l1.x, l0.y + l1.y};
                const float ml = std::sqrt(m.x * m.x + m.y * m.y);
                if (ml < 1e-6f)
                {
                    ring.clear();
                    break;
                }
                m = {m.x / ml, m.y / ml};
                const float miter = std::max(0.35f, m.x * l1.x + m.y * l1.y);
                ring[i] = {cur.x + m.x * d / miter, cur.y + m.y * d / miter};
                h[i] = height[i] * (d < depth[1] ? 0.7f : 0.45f) - 0.01f * extent;
            }
            if (ring.empty() || selfIntersects(ring))
                break;
            double a = 0;
            for (size_t i = 0; i < n; ++i)
                a += static_cast<double>(ring[i].x) * ring[(i + 1) % n].y - static_cast<double>(ring[(i + 1) % n].x) * ring[i].y;
            if (a <= 0)
                break;
            const std::vector<P2> &outer = insets.empty() ? poly : insets.back();
            bool ok = true;
            for (size_t i = 0; i < n && ok; ++i)
            {
                const size_t j = (i + 1) % n;
                ok = cross2(outer[i], outer[j], ring[j]) > epsilon && cross2(outer[i], ring[j], ring[i]) > epsilon;
            }
            if (!ok)
                break;
            insets.push_back(std::move(ring));
            insetHeight.push_back(std::move(h));
        }
    }
    const std::vector<P2> &inner = insets.empty() ? poly : insets.back();
    const auto interior = earClip(inner, epsilon);
    if (interior.empty())
    {
        cap.vertices.resize(base);
        return false;
    }
    banded = !insets.empty();
    // Inset ring vertices follow the rim in order.
    for (size_t r = 0; r < insets.size(); ++r)
        for (size_t i = 0; i < n; ++i)
            pushVertex(position(insets[r][i], insetHeight[r][i]));
    const auto ringIndex = [&](size_t ring, size_t i) { return static_cast<uint32_t>(base + ring * n + i % n); };
    const size_t zones[2] = {kZoneSkin, kZoneFat};
    for (size_t r = 0; r < insets.size(); ++r)
        for (size_t i = 0; i < n; ++i)
        {
            auto &list = cap.indices[zones[r]];
            list.insert(list.end(), {ringIndex(r, i), ringIndex(r, i + 1), ringIndex(r + 1, i + 1)});
            list.insert(list.end(), {ringIndex(r, i), ringIndex(r + 1, i + 1), ringIndex(r + 1, i)});
        }
    const size_t last = insets.size();
    for (const auto &t : interior)
    {
        const size_t zone = kZoneMuscle;
        auto &list = cap.indices[zone];
        list.insert(list.end(), {ringIndex(last, t[0]), ringIndex(last, t[1]), ringIndex(last, t[2])});
    }
    return true;
}
void addCap(CapMesh &cap, const std::vector<V> &points, V normal, V centre, float newellLength, bool limb,
            bool rings, bool bands, bool flaps, float uvScale)
{
    const size_t n = points.size();
    float radius = 0, planarity = 0;
    for (const V &p : points)
    {
        const V d = sub3(p, centre);
        const float along = dot3(d, normal);
        radius += std::sqrt(std::max(0.0f, dot3(d, d) - along * along));
        planarity = std::max(planarity, std::abs(along));
    }
    radius /= static_cast<float>(n);
    const bool ringed = rings && n >= kMinRingLoop && n <= kMaxRingLoop && radius > kMinRingRadius &&
                        planarity <= 0.4f * radius && newellLength >= 0.5f * radius * radius &&
                        cap.triangles() < kMaxRingTriangles;
    if (ringed)
    {
        // Full inset and smoothing first; on a fold, weaker, then the fan.
        // Rings need a pivot every boundary point can be seen from in order
        // (star-shaped). Try the vertex mean, then the polygon's area centroid
        // and bounding-box centre in the cap plane.
        const V tangent = normalize3(cross3(normal, std::abs(normal[1]) < 0.9f ? V{0, 1, 0} : V{1, 0, 0}));
        const V bitangent = cross3(normal, tangent);
        std::vector<V> pivots{centre};
        {
            double a2 = 0, cx = 0, cy = 0;
            float lox = 1e30f, hix = -1e30f, loy = 1e30f, hiy = -1e30f;
            for (size_t i = 0; i < n; ++i)
            {
                const V d0 = sub3(points[i], centre), d1 = sub3(points[(i + 1) % n], centre);
                const double x0 = dot3(d0, tangent), y0 = dot3(d0, bitangent), x1 = dot3(d1, tangent), y1 = dot3(d1, bitangent);
                const double w = x0 * y1 - x1 * y0;
                a2 += w;
                cx += (x0 + x1) * w;
                cy += (y0 + y1) * w;
                lox = std::min(lox, static_cast<float>(x0));
                hix = std::max(hix, static_cast<float>(x0));
                loy = std::min(loy, static_cast<float>(y0));
                hiy = std::max(hiy, static_cast<float>(y0));
            }
            if (std::abs(a2) > 1e-12)
                pivots.push_back(add(add(centre, scale3(tangent, static_cast<float>(cx / (3.0 * a2)))),
                                     scale3(bitangent, static_cast<float>(cy / (3.0 * a2)))));
            pivots.push_back(add(add(centre, scale3(tangent, 0.5f * (lox + hix))), scale3(bitangent, 0.5f * (loy + hiy))));
        }
        size_t attempt = 0;
        for (const V &pivot : pivots)
            for (const float strength : {1.0f, 0.6f, 0.3f})
            {
                const RingResult result = addRingCap(cap, points, normal, pivot, limb, uvScale, radius, strength, flaps);
                if (result == RingResult::Built)
                {
                    CAP_STAT(attempt < 3 ? attempt : 2);
                    ++cap.ringLoops;
                    return;
                }
                ++attempt;
                if (result == RingResult::NotStarShaped)
                    break; // a weaker inset cannot fix the loop's shape; try the next pivot
            }
    }
    // Not ringable: triangulate the polygon itself. The fan from the centroid
    // is the very last resort (self-intersecting or degenerate loops).
    if (newellLength > 1e-9f)
    {
        bool banded = false;
        if (addEarCap(cap, points, normal, centre, uvScale, bands, banded))
        {
            CAP_STAT(banded ? 4 : 3);
            ++cap.earLoops;
            return;
        }
    }
    CAP_STAT(8);
    ++cap.fanLoops;
    addFanCap(cap, points, normal, centre, uvScale);
}
} // namespace
bool ExtractGibs(const Bytes &bytes, const Bytes &skeleton, const GibOptions &options, std::vector<GibPiece> &gibs,
                 std::string &error)
{
    gibs.clear();
    error.clear();
    try
    {
        GIB_PHASE_BEGIN;
        if (bytes.size() > 64 * 1024 * 1024 || skeleton.size() > 16 * 1024 * 1024)
            throw std::runtime_error("oversized Ogre resource");
        if (!std::isfinite(options.minFaceFraction) || options.minFaceFraction < 0 || options.minFaceFraction > 1)
            throw std::runtime_error("invalid gib face fraction");
        const auto flags = std::regex::ECMAScript | std::regex::icase;
        // An empty pattern matches nothing.
        const auto pattern = [&](const std::string &text) { return std::regex(text.empty() ? "$^" : text, flags); };
        const std::regex keep = pattern(options.keepPattern);
        const std::regex drop = pattern(options.dropPattern);
        const std::regex weapon = pattern(options.weaponMaterialPattern);
        const std::regex limbRegex = pattern(options.limbPattern);
        GIB_PHASE(0); // regex setup
        const auto m = model(bytes);
        auto bs = bones(skeleton);
        for (auto &[id, b] : bs)
            derive(id, bs);
        GIB_PHASE(1); // parse mesh + skeleton
        // derive() already rejected cycles and missing parents.
        const auto depth = [&](uint16_t id) {
            int d = 0;
            for (int p = bs.at(id).parent; p >= 0; p = bs.at(static_cast<uint16_t>(p)).parent)
                ++d;
            return d;
        };

        // 1. Dominant bone per face; weapon submeshes are counted apart.
        std::vector<std::vector<int>> owners;
        std::vector<bool> weaponSub;
        // Dense by bone handle (a uint16_t): the hot loops below bump it per face.
        std::vector<uint32_t> counts(65536, 0);
        std::vector<std::pair<uint16_t, uint32_t>> weaponCounts; // first-seen order breaks ties
        uint32_t totalFaces = 0;
        for (const auto &sub : m.subs)
        {
            owners.push_back(triangleOwners(sub, m, bs, false));
            weaponSub.push_back(std::regex_search(sub.material, weapon));
            for (int owner : owners.back())
            {
                if (owner < 0)
                    continue;
                ++totalFaces;
                const auto bone = static_cast<uint16_t>(owner);
                if (!weaponSub.back())
                {
                    ++counts[bone];
                    continue;
                }
                auto found = std::find_if(weaponCounts.begin(), weaponCounts.end(),
                                          [bone](const std::pair<uint16_t, uint32_t> &entry) {
                                              return entry.first == bone;
                                          });
                if (found == weaponCounts.end())
                    weaponCounts.push_back({bone, 1});
                else
                    ++found->second;
            }
        }
        if (!totalFaces)
            throw std::runtime_error("no skinned faces");
        GIB_PHASE(2); // dominant bone per face

        // 2. Roll small bones into their parent, deepest first, so fingers
        //    fold into the hand before the (now heavier) hand is judged. A
        //    root never merges; the keep pattern always stays its own gib.
        const auto minFaces =
            std::max<uint32_t>(1, static_cast<uint32_t>(static_cast<double>(totalFaces) * options.minFaceFraction));
        std::map<uint16_t, uint16_t> target;
        std::vector<uint16_t> order;
        for (const auto &[id, b] : bs)
        {
            target[id] = id;
            order.push_back(id);
        }
        std::stable_sort(order.begin(), order.end(), [&](uint16_t a, uint16_t b) { return depth(a) > depth(b); });
        for (uint16_t id : order)
        {
            const auto &bone = bs.at(id);
            if (!counts[id] || bone.parent < 0 || std::regex_search(bone.name, keep))
                continue;
            if (!std::regex_search(bone.name, drop) && counts[id] >= minFaces)
                continue;
            const auto parent = static_cast<uint16_t>(bone.parent);
            counts[parent] += counts[id];
            counts[id] = 0;
            for (auto &[source, mapped] : target)
                if (mapped == id)
                    mapped = parent;
        }
        uint16_t weaponBone = 0;
        uint32_t weaponBest = 0;
        for (const auto &[bone, count] : weaponCounts)
            if (count > weaponBest)
            {
                weaponBone = bone;
                weaponBest = count;
            }

        // 3. Group faces into pieces keyed like the script (gib bone name, or
        //    "weapon"); std::map gives the script's sorted output order.
        static const std::string kWeaponKey = "weapon";
        struct PieceEntry
        {
            std::vector<GibFace> faces;
            uint16_t bone = 0; // the last face's driving bone, like the script's dict overwrite
        };
        std::map<std::string, PieceEntry> pieceFaces;
        // Bone -> entry, so the per-face work is two array reads, not a string-keyed map lookup.
        std::vector<PieceEntry *> entryOfBone(65536, nullptr);
        PieceEntry *weaponEntry = nullptr;
        for (size_t s = 0; s < m.subs.size(); ++s)
            for (size_t f = 0; f < owners[s].size(); ++f)
            {
                if (owners[s][f] < 0)
                    continue;
                const uint16_t bone = weaponSub[s] ? weaponBone : target.at(static_cast<uint16_t>(owners[s][f]));
                PieceEntry *&slot = weaponSub[s] ? weaponEntry : entryOfBone[bone];
                if (!slot)
                    slot = &pieceFaces[weaponSub[s] ? kWeaponKey : bs.at(bone).name];
                slot->faces.push_back({s, f});
                slot->bone = bone;
            }
        std::map<std::string, int> pieceIds;
        for (const auto &entry : pieceFaces)
            pieceIds.emplace(entry.first, static_cast<int>(pieceIds.size()));
        std::vector<std::vector<int>> facePiece(m.subs.size());
        for (size_t s = 0; s < m.subs.size(); ++s)
            facePiece[s].assign(owners[s].size(), -1);
        for (const auto &[key, entry] : pieceFaces)
        {
            const int id = pieceIds.at(key);
            for (const auto &face : entry.faces)
                facePiece[face.sub][face.face] = id;
        }

        GIB_PHASE(3); // roll-up + piece grouping
        // 4. Position-welded topology: a cut is an edge shared by faces of
        //    more than one body piece, wherever the exporter split vertices.
        //    Weld ids are handed out in first-seen order (the output depends
        //    on them only through that order).
        std::vector<V> weldPosition;
        std::map<const Geometry *, std::vector<int>> weldCache;
        {
            size_t vertexTotal = 0;
            for (const auto &sub : m.subs)
                vertexTotal += (sub.shared ? m.geometry : sub.geometry).count;
            WeldTable table(vertexTotal);
            for (const auto &sub : m.subs)
            {
                const Geometry &g = sub.shared ? m.geometry : sub.geometry;
                if (weldCache.count(&g))
                    continue;
                std::vector<int> ids(g.count);
                if (g.count)
                {
                    const PositionReader position(g);
                    for (uint32_t v = 0; v < g.count; ++v)
                    {
                        const V p = position(v);
                        const std::array<long long, 3> key{std::llround(static_cast<double>(p[0]) / 1e-4),
                                                           std::llround(static_cast<double>(p[1]) / 1e-4),
                                                           std::llround(static_cast<double>(p[2]) / 1e-4)};
                        bool fresh = false;
                        ids[v] = table.find(key, static_cast<int>(weldPosition.size()), fresh);
                        if (fresh)
                            weldPosition.push_back(p);
                    }
                }
                weldCache.emplace(&g, std::move(ids));
            }
        }
        std::vector<const std::vector<int> *> subWelds(m.subs.size());
        for (size_t s = 0; s < m.subs.size(); ++s)
        {
            const Sub &sub = m.subs[s];
            subWelds[s] = &weldCache.at(sub.shared ? &m.geometry : &sub.geometry);
        }
        // Triangle indices were range-checked against the vertex count by
        // triangleOwners, which sized the weld id arrays.
        const auto faceWelds = [&](size_t s, size_t f) {
            const Sub &sub = m.subs[s];
            const auto &ids = *subWelds[s];
            return std::array<int, 3>{ids[sub.indices[f * 3]], ids[sub.indices[f * 3 + 1]],
                                      ids[sub.indices[f * 3 + 2]]};
        };
        // Per welded edge: the first body piece to touch it and whether any
        // other piece does too (all the cut test needs).
        // A shared edge needs both ends on more than one piece, so find those
        // vertices first and keep only edges between them in the table.
        std::vector<int> vertexPiece(weldPosition.size(), -1);
        std::vector<char> vertexMulti(weldPosition.size(), 0);
        const auto forBodyFaces = [&](auto &&fn) {
            for (size_t s = 0; s < m.subs.size(); ++s)
            {
                if (weaponSub[s])
                    continue;
                for (size_t f = 0; f < owners[s].size(); ++f)
                    if (facePiece[s][f] >= 0)
                        fn(faceWelds(s, f), facePiece[s][f]);
            }
        };
        forBodyFaces([&](const std::array<int, 3> &w, int piece) {
            for (const int id : w)
            {
                int &first = vertexPiece[static_cast<size_t>(id)];
                if (first < 0)
                    first = piece;
                else if (first != piece)
                    vertexMulti[static_cast<size_t>(id)] = 1;
            }
        });
        const auto multiEdge = [&](int u, int v) {
            return vertexMulti[static_cast<size_t>(u)] && vertexMulti[static_cast<size_t>(v)];
        };
        size_t candidateEdges = 0;
        forBodyFaces([&](const std::array<int, 3> &w, int) {
            for (int e = 0; e < 3; ++e)
                candidateEdges += multiEdge(w[e], w[(e + 1) % 3]);
        });
        EdgeTable edgePieces(candidateEdges);
        forBodyFaces([&](const std::array<int, 3> &w, int piece) {
            for (int e = 0; e < 3; ++e)
                if (multiEdge(w[e], w[(e + 1) % 3]))
                    edgePieces.touch(w[e], w[(e + 1) % 3], piece);
        });

        GIB_PHASE(4); // weld + edge->piece topology
        std::set<std::string> usedNames;
        std::vector<std::optional<PositionReader>> positionReaders(m.subs.size());
        const auto positionOf = [&](size_t s) -> const PositionReader & {
            if (!positionReaders[s])
            {
                const Sub &sub = m.subs[s];
                positionReaders[s].emplace(sub.shared ? m.geometry : sub.geometry);
            }
            return *positionReaders[s];
        };
        std::vector<int> loopScratch(weldPosition.size(), -1);
        std::vector<uint32_t> remapScratch;
        for (const auto &[key, entry] : pieceFaces)
        {
            const auto &faces = entry.faces;
            const bool isWeapon = key == kWeaponKey;
            const uint16_t boneId = entry.bone;
            const Bone &bone = bs.at(boneId);
            Frame frame = boneFrame(bone);

            // Model-space centroid of every face corner (duplicates counted,
            // as the script does): caps face away from it.
            V centroid{};
            size_t corners = 0;
            V lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
            std::vector<std::vector<uint32_t>> bySub(m.subs.size());
            for (const auto &face : faces)
            {
                const Sub &sub = m.subs[face.sub];
                const PositionReader &position = positionOf(face.sub);
                auto &indices = bySub[face.sub];
                for (size_t k = 0; k < 3; ++k)
                {
                    const uint32_t index = sub.indices[face.face * 3 + k];
                    indices.push_back(index);
                    const V p = position(index);
                    centroid = add(centroid, p);
                    ++corners;
                    const V local = toFrame(frame, p);
                    for (int i = 0; i < 3; ++i)
                    {
                        lo[i] = std::min(lo[i], local[i]);
                        hi[i] = std::max(hi[i], local[i]);
                    }
                }
            }
            centroid = scale3(centroid, 1.0f / static_cast<float>(corners));
            for (int i = 0; i < 3; ++i)
            {
                frame.center[i] = (lo[i] + hi[i]) * 0.5f;
                if (!std::isfinite(frame.center[i]) || std::abs(frame.center[i]) > 100000)
                    throw std::runtime_error("invalid gib centre");
            }

            GIB_PHASE(5); // per-piece centroid + bounds
            // 5. Torn-flesh caps over every cut loop, built in model space.
            CapMesh caps;
            if (!isWeapon && options.caps)
            {
                std::vector<std::pair<int, int>> cutEdges;
                PairSet seen(faces.size() * 3);
                for (const auto &face : faces)
                {
                    const auto w = faceWelds(face.sub, face.face);
                    for (int e = 0; e < 3; ++e)
                    {
                        const int u = w[e], v = w[(e + 1) % 3];
                        // Reversed, so the cap winds opposite to the skin it closes.
                        if (multiEdge(u, v) && edgePieces.shared(u, v) && seen.insert(v, u))
                            cutEdges.push_back({v, u});
                    }
                }
                GIB_PHASE(8); // cut edges
                const auto cutLoops = boundaryLoops(cutEdges, loopScratch);
                GIB_PHASE(9); // boundary loops
                const bool limb = std::regex_search(bone.name, limbRegex);
                std::vector<V> points;
                for (const auto &loop : cutLoops)
                {
                    points.clear();
                    for (int w : loop)
                        points.push_back(weldPosition.at(static_cast<size_t>(w)));
                    V center{};
                    for (const auto &p : points)
                        center = add(center, p);
                    center = scale3(center, 1.0f / static_cast<float>(points.size()));
                    V newell{};
                    for (size_t i = 0; i < points.size(); ++i)
                    {
                        const V p = points[i], q = points[i + 1 == points.size() ? 0 : i + 1];
                        newell = add(newell, V{(p[1] - q[1]) * (p[2] + q[2]), (p[2] - q[2]) * (p[0] + q[0]),
                                               (p[0] - q[0]) * (p[1] + q[1])});
                    }
                    V normal = normalize3(newell);
                    if (dot3(normal, sub3(center, centroid)) < 0)
                    {
                        normal = scale3(normal, -1.0f);
                        std::reverse(points.begin(), points.end());
                    }
                    addCap(caps, points, normal, center, std::sqrt(dot3(newell, newell)), limb, options.capRings, options.capBands, options.capFlaps, options.capUvScale);
                }
                GIB_PHASE(10); // cap triangles
                if (caps.triangles() > 1000000)
                    throw std::runtime_error("oversized gib cap");
            }

            GIB_PHASE(6); // caps
            // 6. Serialize in the bone frame, centred on the piece bounds,
            //    exactly as Extract writes a chunk piece.
            Bytes body;
            put(body, uint16_t{0x1000});
            line(body, "[MeshSerializer_v1.100]");
            const size_t meshChunk = openChunk(body, 0x3000);
            put(body, uint8_t{0});
            uint32_t triangles = 0;
            float radius = 0;
            lo = {1e30f, 1e30f, 1e30f};
            hi = {-1e30f, -1e30f, -1e30f};
            for (size_t s = 0; s < bySub.size(); ++s)
            {
                const auto &selected = bySub[s];
                if (selected.empty())
                    continue;
                const Sub &sub = m.subs[s];
                const Geometry &g = sub.shared ? m.geometry : sub.geometry;
                // Distinct vertices ascending; every selected index was
                // range-checked against g.count by the bounds pass above.
                constexpr uint32_t kUnused = 0xFFFFFFFFu, kMarked = 0xFFFFFFFEu;
                if (remapScratch.size() < g.count)
                    remapScratch.resize(g.count);
                std::fill(remapScratch.begin(), remapScratch.begin() + g.count, kUnused);
                for (const uint32_t index : selected)
                    remapScratch[index] = kMarked;
                std::vector<uint32_t> vertices;
                for (uint32_t v = 0; v < g.count; ++v)
                    if (remapScratch[v] == kMarked)
                    {
                        remapScratch[v] = static_cast<uint32_t>(vertices.size());
                        vertices.push_back(v);
                    }
                const size_t subChunk = openChunk(body, 0x4000);
                line(body, sub.material);
                put(body, uint8_t{0});
                put(body, static_cast<uint32_t>(selected.size()));
                put(body, uint8_t{1});
                {
                    const size_t base = body.size();
                    body.resize(base + selected.size() * sizeof(uint32_t));
                    for (size_t i = 0; i < selected.size(); ++i)
                        std::memcpy(body.data() + base + i * sizeof(uint32_t), &remapScratch[selected[i]],
                                    sizeof(uint32_t));
                }
                const size_t geometryChunk = openChunk(body, 0x5000);
                appendGeometry(body, g, vertices, frame, lo, hi, radius);
                closeChunk(body, geometryChunk);
                closeChunk(body, subChunk);
                triangles += static_cast<uint32_t>(selected.size() / 3);
            }
            const std::string *zoneMaterial[kZoneCount] = {&options.capSkinMaterial, &options.capFatMaterial,
                                                           &options.capClotMaterial, &options.capMaterial,
                                                           &options.capBoneMaterial, &options.capMarrowMaterial};
            for (size_t zone = 0; zone < kZoneCount; ++zone)
            {
                const auto &zoneIndices = caps.indices[zone];
                if (zoneIndices.empty())
                    continue;
                // One submesh per zone (its own material colour), with only
                // the vertices that zone uses: position, normal, uv0. Planar
                // UVs in each cap's plane so the flesh texture tiles evenly;
                // positions and normals go through the piece frame.
                std::vector<uint32_t> used;
                std::vector<uint32_t> local(caps.vertices.size(), 0xFFFFFFFFu);
                std::vector<uint32_t> indices;
                indices.reserve(zoneIndices.size());
                for (const uint32_t index : zoneIndices)
                {
                    if (local[index] == 0xFFFFFFFFu)
                    {
                        local[index] = static_cast<uint32_t>(used.size());
                        used.push_back(index);
                    }
                    indices.push_back(local[index]);
                }
                Geometry g;
                g.count = static_cast<uint32_t>(used.size());
                g.elements = {{0, 2, 1, 0, 0}, {0, 2, 4, 12, 0}, {0, 1, 7, 24, 0}};
                Buffer buffer{kCapStride, {}};
                buffer.data.resize(used.size() * kCapStride);
                uint8_t *dst = buffer.data.data();
                for (const uint32_t index : used)
                {
                    const CapVertex &vertex = caps.vertices[index];
                    std::memcpy(dst, vertex.p.data(), 12);
                    std::memcpy(dst + 12, vertex.n.data(), 12);
                    std::memcpy(dst + 24, &vertex.u, 4);
                    std::memcpy(dst + 28, &vertex.v, 4);
                    dst += kCapStride;
                }
                std::vector<uint32_t> vertices(used.size());
                for (size_t i = 0; i < vertices.size(); ++i)
                    vertices[i] = static_cast<uint32_t>(i);
                g.buffers.emplace(uint16_t{0}, std::move(buffer));
                const size_t subChunk = openChunk(body, 0x4000);
                line(body, *zoneMaterial[zone]);
                put(body, uint8_t{0});
                put(body, static_cast<uint32_t>(indices.size()));
                put(body, uint8_t{1});
                body.insert(body.end(), reinterpret_cast<const uint8_t *>(indices.data()),
                            reinterpret_cast<const uint8_t *>(indices.data() + indices.size()));
                const size_t geometryChunk = openChunk(body, 0x5000);
                appendGeometry(body, g, vertices, frame, lo, hi, radius);
                closeChunk(body, geometryChunk);
                closeChunk(body, subChunk);
                triangles += static_cast<uint32_t>(indices.size() / 3);
            }
            Bytes bounds;
            for (float v : lo)
                put(bounds, v);
            for (float v : hi)
                put(bounds, v);
            put(bounds, radius);
            chunk(body, 0x9000, bounds);
            closeChunk(body, meshChunk);
            Bytes &out = body;

            std::string name = gibPieceName(key);
            for (int suffix = 2; !usedNames.insert(name).second; ++suffix)
                name = gibPieceName(key) + "_" + std::to_string(suffix);
            GibPiece gib;
            gib.piece.name = name;
            gib.piece.mesh = std::move(out);
            gib.piece.triangles = triangles;
            for (int i = 0; i < 3; ++i)
                gib.piece.center[i] = frame.center[i];
            gib.bone = boneId;
            gib.boneName = bone.name;
            gib.radius = radius;
            gib.capTriangles = static_cast<uint32_t>(caps.triangles());
            gib.capRingLoops = caps.ringLoops;
            gib.capEarLoops = caps.earLoops;
            gib.capFanLoops = caps.fanLoops;
            gib.weapon = isWeapon;
            gibs.push_back(std::move(gib));
            GIB_PHASE(7); // serialize
        }
        if (gibs.empty())
            throw std::runtime_error("no gib pieces");
        return true;
    }
    catch (const std::exception &e)
    {
        gibs.clear();
        error = e.what();
        return false;
    }
}
// ---------------------------------------------------------------------------
// Runtime fracture: cut a one-piece model into capped pieces (see
// FractureOptions in native_chunk_mesh.h).
namespace
{
struct FracSub
{
    std::string material;
    Geometry g;
    std::vector<uint32_t> indices;
};
struct FracPiece
{
    std::vector<FracSub> subs;
    bool dead = false;
    size_t faces() const
    {
        size_t n = 0;
        for (const FracSub &s : subs)
            n += s.indices.size() / 3;
        return n;
    }
};
struct FracRng
{
    uint64_t state;
    float next()
    {
        state = mix64(state + 0x9e3779b97f4a7c15ULL);
        return static_cast<float>(state >> 40) * (1.0f / 16777216.0f);
    }
};
// Bytes per element, 0 for a type the cutter copies from the first vertex.
size_t fractureElementBytes(uint16_t type)
{
    if (type <= 3)
        return (static_cast<size_t>(type) + 1) * 4;
    if (type == 4 || (type >= 9 && type <= 11))
        return 4;
    if (type >= 5 && type <= 8)
        return (static_cast<size_t>(type) - 4) * 2;
    return 0;
}
void blendElement(const Element &e, uint8_t *dst, const uint8_t *a, const uint8_t *b, float t)
{
    if (e.type <= 3)
    {
        const size_t n = static_cast<size_t>(e.type) + 1;
        float fa[4], fb[4], out[4];
        std::memcpy(fa, a, n * 4);
        std::memcpy(fb, b, n * 4);
        for (size_t i = 0; i < n; ++i)
            out[i] = fa[i] + (fb[i] - fa[i]) * t;
        if (isDirection(e.semantic) && n >= 3)
        {
            const V d = normalize3({out[0], out[1], out[2]});
            const float length = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
            if (length >= 1e-12f)
                std::memcpy(out, d.data(), 12);
            else
                std::memcpy(out, fa, 12);
        }
        std::memcpy(dst, out, n * 4);
    }
    else if (e.type == 4 || (e.type >= 9 && e.type <= 11))
    {
        for (int i = 0; i < 4; ++i)
            dst[i] = static_cast<uint8_t>(std::clamp(std::lround(a[i] + (static_cast<float>(b[i]) - a[i]) * t), 0L, 255L));
    }
    else if (e.type >= 5 && e.type <= 8)
    {
        const size_t n = static_cast<size_t>(e.type) - 4;
        for (size_t i = 0; i < n; ++i)
        {
            int16_t sa, sb;
            std::memcpy(&sa, a + i * 2, 2);
            std::memcpy(&sb, b + i * 2, 2);
            const long v = std::clamp(std::lround(sa + (static_cast<float>(sb) - sa) * t), -32768L, 32767L);
            const int16_t out = static_cast<int16_t>(v);
            std::memcpy(dst + i * 2, &out, 2);
        }
    }
}
// Appends a vertex a + t (b - a) with every kept element interpolated.
uint32_t lerpVertex(Geometry &g, uint32_t a, uint32_t b, float t)
{
    const uint32_t index = g.count;
    for (auto &[source, buf] : g.buffers)
    {
        const size_t stride = buf.stride;
        buf.data.resize((static_cast<size_t>(index) + 1) * stride);
        uint8_t *dst = buf.data.data() + static_cast<size_t>(index) * stride;
        const uint8_t *pa = buf.data.data() + static_cast<size_t>(a) * stride;
        const uint8_t *pb = buf.data.data() + static_cast<size_t>(b) * stride;
        std::memcpy(dst, pa, stride);
        for (const Element &e : g.elements)
        {
            if (e.source != source || e.semantic == 2 || e.semantic == 3)
                continue;
            const size_t bytes = fractureElementBytes(e.type);
            if (!bytes || static_cast<size_t>(e.offset) + bytes > stride)
                continue;
            blendElement(e, dst + e.offset, pa + e.offset, pb + e.offset, t);
        }
    }
    ++g.count;
    return index;
}
// Keeps only referenced vertices.
void compactSub(FracSub &sub)
{
    Geometry &g = sub.g;
    std::vector<uint32_t> remap(g.count, 0xFFFFFFFFu);
    uint32_t used = 0;
    for (uint32_t &index : sub.indices)
    {
        if (index >= g.count)
            throw std::runtime_error("index outside vertex data");
        if (remap[index] == 0xFFFFFFFFu)
            remap[index] = used++;
        index = remap[index];
    }
    for (auto &[source, buf] : g.buffers)
    {
        Bytes data(static_cast<size_t>(used) * buf.stride);
        for (uint32_t v = 0; v < g.count; ++v)
            if (remap[v] != 0xFFFFFFFFu)
                std::memcpy(data.data() + static_cast<size_t>(remap[v]) * buf.stride,
                            buf.data.data() + static_cast<size_t>(v) * buf.stride, buf.stride);
        buf.data = std::move(data);
    }
    g.count = used;
}
void compactPiece(FracPiece &piece)
{
    auto &subs = piece.subs;
    subs.erase(std::remove_if(subs.begin(), subs.end(), [](const FracSub &s) { return s.indices.empty(); }), subs.end());
    for (FracSub &s : subs)
        compactSub(s);
}
bool pieceBounds(const FracPiece &piece, V &lo, V &hi)
{
    lo = {1e30f, 1e30f, 1e30f};
    hi = {-1e30f, -1e30f, -1e30f};
    bool any = false;
    for (const FracSub &s : piece.subs)
    {
        if (s.indices.empty())
            continue;
        const PositionReader position(s.g);
        for (const uint32_t index : s.indices)
        {
            const V p = position(index);
            for (int i = 0; i < 3; ++i)
            {
                lo[i] = std::min(lo[i], p[i]);
                hi[i] = std::max(hi[i], p[i]);
            }
            any = true;
        }
    }
    return any;
}
std::array<long long, 3> fractureWeldKey(const V &p)
{
    return {std::llround(static_cast<double>(p[0]) / 1e-4), std::llround(static_cast<double>(p[1]) / 1e-4),
            std::llround(static_cast<double>(p[2]) / 1e-4)};
}
struct FractureCut
{
    FracPiece a, b; // a: signed distance > 0, b: < 0
    std::vector<std::pair<int, int>> edgesA, edgesB; // directed cap edges (welded ids), already reversed
    std::vector<V> weldPosition;
};
// Splits `src` (whose geometry grows by the new vertices) by the plane
// dot(n, x) = planeD. Straddling triangles are clipped, interpolating every kept
// vertex element; the cut points of both sides are position-identical.
FractureCut cutPiece(FracPiece &src, V n, float planeD, float eps)
{
    FractureCut out;
    std::map<std::array<long long, 3>, int> weld;
    const auto weldId = [&](const V &p) {
        const auto key = fractureWeldKey(p);
        const auto found = weld.find(key);
        if (found != weld.end())
            return found->second;
        const int id = static_cast<int>(out.weldPosition.size());
        weld.emplace(key, id);
        out.weldPosition.push_back(p);
        return id;
    };
    struct PolyVertex
    {
        uint32_t index;
        bool cut;
    };
    out.a.subs.resize(src.subs.size());
    out.b.subs.resize(src.subs.size());
    for (size_t s = 0; s < src.subs.size(); ++s)
    {
        FracSub &sub = src.subs[s];
        Geometry &g = sub.g;
        out.a.subs[s].material = out.b.subs[s].material = sub.material;
        std::vector<uint32_t> &outA = out.a.subs[s].indices, &outB = out.b.subs[s].indices;
        const uint32_t originalCount = g.count;
        std::vector<float> dist(originalCount);
        {
            const PositionReader position(g);
            for (uint32_t v = 0; v < originalCount; ++v)
                dist[v] = dot3(n, position(v)) - planeD;
        }
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> crossings;
        const auto distanceOf = [&](uint32_t index) { return dist.at(index); };
        const auto crossing = [&](uint32_t i0, uint32_t i1) {
            const V p0 = position(g, i0), p1 = position(g, i1);
            if (p1 < p0)
                std::swap(i0, i1);
            const auto key = std::make_pair(i0, i1);
            const auto found = crossings.find(key);
            if (found != crossings.end())
                return found->second;
            const float d0 = distanceOf(i0), d1 = distanceOf(i1);
            float t = d0 / (d0 - d1);
            t = std::clamp(t, 0.0f, 1.0f);
            const uint32_t index = lerpVertex(g, i0, i1, t);
            crossings.emplace(key, index);
            return index;
        };
        const auto addEdge = [&](std::vector<std::pair<int, int>> &edges, const V &x, const V &y) {
            const int wx = weldId(x), wy = weldId(y);
            if (wx != wy)
                edges.push_back({wy, wx}); // reversed: the cap winds opposite to the skin
        };
        for (size_t f = 0; f + 2 < sub.indices.size(); f += 3)
        {
            const uint32_t idx[3] = {sub.indices[f], sub.indices[f + 1], sub.indices[f + 2]};
            float d[3];
            int pos = 0, neg = 0;
            for (int k = 0; k < 3; ++k)
            {
                d[k] = distanceOf(idx[k]);
                if (std::abs(d[k]) <= eps)
                    d[k] = 0.0f;
                pos += d[k] > 0;
                neg += d[k] < 0;
            }
            if (!pos || !neg)
            {
                bool toA = neg == 0;
                if (!pos && !neg)
                {
                    const V p0 = position(g, idx[0]), p1 = position(g, idx[1]), p2 = position(g, idx[2]);
                    toA = dot3(cross3(sub3(p1, p0), sub3(p2, p0)), n) >= 0;
                }
                else if (pos + neg == 1)
                {
                    // Two vertices on the plane: that triangle edge is a boundary of this side.
                    for (int k = 0; k < 3; ++k)
                        if (d[k] == 0.0f && d[(k + 1) % 3] == 0.0f)
                            addEdge(toA ? out.edgesA : out.edgesB, position(g, idx[k]), position(g, idx[(k + 1) % 3]));
                }
                auto &list = toA ? outA : outB;
                list.insert(list.end(), {idx[0], idx[1], idx[2]});
                continue;
            }
            std::vector<PolyVertex> polyA, polyB;
            for (int k = 0; k < 3; ++k)
            {
                const int next = (k + 1) % 3;
                if (d[k] > 0)
                    polyA.push_back({idx[k], false});
                else if (d[k] < 0)
                    polyB.push_back({idx[k], false});
                else
                {
                    polyA.push_back({idx[k], true});
                    polyB.push_back({idx[k], true});
                }
                if ((d[k] > 0 && d[next] < 0) || (d[k] < 0 && d[next] > 0))
                {
                    const uint32_t made = crossing(idx[k], idx[next]);
                    polyA.push_back({made, true});
                    polyB.push_back({made, true});
                }
            }
            const auto emit = [&](const std::vector<PolyVertex> &poly, std::vector<uint32_t> &list,
                                  std::vector<std::pair<int, int>> &edges) {
                const size_t m = poly.size();
                if (m < 3)
                    return;
                for (size_t i = 1; i + 1 < m; ++i)
                    list.insert(list.end(), {poly[0].index, poly[i].index, poly[i + 1].index});
                for (size_t i = 0; i < m; ++i)
                    if (poly[i].cut && poly[(i + 1) % m].cut)
                    {
                        addEdge(edges, position(g, poly[i].index), position(g, poly[(i + 1) % m].index));
                        break;
                    }
            };
            emit(polyA, outA, out.edgesA);
            emit(polyB, outB, out.edgesB);
        }
        out.a.subs[s].g = g;
        out.b.subs[s].g = std::move(g);
    }
    compactPiece(out.a);
    compactPiece(out.b);
    return out;
}
const Element kCapElements[3] = {{0, 2, 1, 0, 0}, {0, 2, 4, 12, 0}, {0, 1, 7, 24, 0}};
bool isCapSub(const FracSub &s, const std::string &material)
{
    if (s.material != material || s.g.elements.size() != 3 || s.g.buffers.size() != 1)
        return false;
    for (int i = 0; i < 3; ++i)
        if (std::memcmp(&s.g.elements[static_cast<size_t>(i)], &kCapElements[i], sizeof(Element)) != 0)
            return false;
    return s.g.buffers.begin()->first == 0 && s.g.buffers.begin()->second.stride == kCapStride;
}
void appendCapTriangles(FracPiece &piece, const CapMesh &cap, const std::string &material)
{
    const auto &list = cap.indices[kZoneMuscle];
    if (list.empty())
        return;
    FracSub *target = nullptr;
    for (FracSub &s : piece.subs)
        if (isCapSub(s, material))
            target = &s;
    if (!target)
    {
        piece.subs.emplace_back();
        target = &piece.subs.back();
        target->material = material;
        target->g.elements.assign(kCapElements, kCapElements + 3);
        target->g.buffers.emplace(uint16_t{0}, Buffer{kCapStride, {}});
    }
    Geometry &g = target->g;
    Buffer &buffer = g.buffers.begin()->second;
    const uint32_t base = g.count;
    buffer.data.resize((static_cast<size_t>(base) + cap.vertices.size()) * kCapStride);
    uint8_t *dst = buffer.data.data() + static_cast<size_t>(base) * kCapStride;
    for (const CapVertex &vertex : cap.vertices)
    {
        std::memcpy(dst, vertex.p.data(), 12);
        std::memcpy(dst + 12, vertex.n.data(), 12);
        std::memcpy(dst + 24, &vertex.u, 4);
        std::memcpy(dst + 28, &vertex.v, 4);
        dst += kCapStride;
    }
    g.count = base + static_cast<uint32_t>(cap.vertices.size());
    for (const uint32_t index : list)
        target->indices.push_back(base + index);
}
// The ear clipper drops collinear rim points without a triangle, which would
// leave a T-junction against the skin that still has them. Splits the cap
// triangle owning the edge each dropped point lies on, so the piece stays
// watertight.
void splitDroppedRimPoints(CapMesh &cap, size_t first)
{
    auto &list = cap.indices[kZoneMuscle];
    std::vector<char> referenced(cap.vertices.size(), 0);
    for (const uint32_t index : list)
        referenced[index] = 1;
    for (size_t v = first; v < cap.vertices.size(); ++v)
    {
        if (referenced[v])
            continue;
        const V p = cap.vertices[v].p;
        for (size_t t = 0; t + 2 < list.size(); t += 3)
        {
            bool split = false;
            for (int e = 0; e < 3 && !split; ++e)
            {
                const uint32_t a = list[t + static_cast<size_t>(e)], b = list[t + static_cast<size_t>((e + 1) % 3)],
                               c = list[t + static_cast<size_t>((e + 2) % 3)];
                const V ab = sub3(cap.vertices[b].p, cap.vertices[a].p);
                const float length2 = dot3(ab, ab);
                if (!(length2 > 1e-12f))
                    continue;
                const float along = dot3(sub3(p, cap.vertices[a].p), ab) / length2;
                if (!(along > 1e-4f && along < 1.0f - 1e-4f))
                    continue;
                const V off = sub3(sub3(p, cap.vertices[a].p), scale3(ab, along));
                if (dot3(off, off) > 1e-6f * length2)
                    continue;
                list[t] = a;
                list[t + 1] = static_cast<uint32_t>(v);
                list[t + 2] = c;
                list.insert(list.end(), {static_cast<uint32_t>(v), b, c});
                referenced[v] = 1;
                split = true;
            }
            if (split)
                break;
        }
    }
}
// Joins the open cut chains of one side into polygons: each chain is followed
// by the chain whose start is nearest its end, until closing back on itself is
// at least as near. An open shell (a building with no floor) cuts into chains,
// not loops; the joins bridge its gaps along the cut plane so it is filled
// instead of hollow. Chains keep their winding, so a joined loop faces like one
// the skin closed. Flat sheets join into zero-area loops and stay open.
std::vector<std::vector<int>> joinOpenChains(std::vector<std::vector<int>> chains, const std::vector<V> &weldPosition)
{
    const auto gap = [&](int a, int b) {
        const V d = sub3(weldPosition.at(static_cast<size_t>(b)), weldPosition.at(static_cast<size_t>(a)));
        return dot3(d, d);
    };
    std::vector<std::vector<int>> joined;
    std::vector<char> taken(chains.size(), 0);
    for (size_t i = 0; i < chains.size(); ++i)
    {
        if (taken[i])
            continue;
        taken[i] = 1;
        std::vector<int> loop = std::move(chains[i]);
        for (;;)
        {
            float best = gap(loop.back(), loop.front());
            size_t next = chains.size();
            for (size_t j = 0; j < chains.size(); ++j)
                if (!taken[j])
                {
                    const float d = gap(loop.back(), chains[j].front());
                    if (d < best)
                    {
                        best = d;
                        next = j;
                    }
                }
            if (next == chains.size())
                break;
            taken[next] = 1;
            const auto &more = chains[next];
            loop.insert(loop.end(), more.begin() + (more.front() == loop.back() ? 1 : 0), more.end());
        }
        if (loop.size() > 1 && loop.back() == loop.front())
            loop.pop_back();
        if (loop.size() >= 3)
            joined.push_back(std::move(loop));
    }
    return joined;
}
// True when two non-adjacent edges of the loop cross, seen along `normal`.
// Joined loops only; capped at the ear-clip size so the check stays cheap.
bool crossesItself(const std::vector<V> &points, V normal)
{
    const size_t n = points.size();
    if (n < 4)
        return false;
    if (n > 300)
        return true;
    const V u = normalize3(cross3(normal, std::abs(normal[1]) < 0.9f ? V{0, 1, 0} : V{1, 0, 0}));
    const V w = cross3(normal, u);
    std::vector<std::array<float, 2>> p(n);
    for (size_t i = 0; i < n; ++i)
        p[i] = {dot3(points[i], u), dot3(points[i], w)};
    const auto orient = [](const std::array<float, 2> &a, const std::array<float, 2> &b, const std::array<float, 2> &c) {
        return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    };
    for (size_t i = 0; i < n; ++i)
        for (size_t j = i + 2; j < n; ++j)
        {
            if (i == 0 && j == n - 1)
                continue; // adjacent through the closing edge
            const auto &a = p[i], &b = p[(i + 1) % n], &c = p[j], &d = p[(j + 1) % n];
            const float o1 = orient(a, b, c), o2 = orient(a, b, d), o3 = orient(c, d, a), o4 = orient(c, d, b);
            if (((o1 > 0 && o2 < 0) || (o1 < 0 && o2 > 0)) && ((o3 > 0 && o4 < 0) || (o3 < 0 && o4 > 0)))
                return true;
        }
    return false;
}
// Closes the cut loops of one side. `outward` points out of the piece through
// the cut plane. Loops whose winding runs against it (holes, or a source with
// flipped winding) are left open unless every loop does. Open chains are
// joined into loops first (joinOpenChains).
void capSide(FracPiece &piece, const std::vector<std::pair<int, int>> &rawEdges, const std::vector<V> &weldPosition,
             V outward, const FractureOptions &options, FractureStats &stats)
{
    std::set<std::pair<int, int>> edgeSet(rawEdges.begin(), rawEdges.end());
    const std::vector<std::pair<int, int>> edges(edgeSet.begin(), edgeSet.end());
    if (edges.empty())
        return;
    std::vector<int> scratch(weldPosition.size(), -1);
    std::vector<std::vector<int>> loops, open;
    for (auto &loop : boundaryLoops(edges, scratch, 2))
    {
        bool isClosed = loop.size() >= 3;
        for (size_t i = 0; isClosed && i < loop.size(); ++i)
            isClosed = edgeSet.count({loop[i], loop[(i + 1) % loop.size()]}) != 0;
        (isClosed ? loops : open).push_back(std::move(loop));
    }
    const size_t skinClosed = loops.size();
    for (auto &loop : joinOpenChains(std::move(open), weldPosition))
        loops.push_back(std::move(loop));
    struct Candidate
    {
        std::vector<V> points;
        V centre, newell;
        float length;
        float facing;
    };
    std::vector<Candidate> closed;
    for (size_t li = 0; li < loops.size(); ++li)
    {
        const auto &loop = loops[li];
        Candidate c;
        for (const int w : loop)
            c.points.push_back(weldPosition.at(static_cast<size_t>(w)));
        c.centre = {};
        for (const V &p : c.points)
            c.centre = add(c.centre, p);
        c.centre = scale3(c.centre, 1.0f / static_cast<float>(c.points.size()));
        c.newell = {};
        for (size_t i = 0; i < c.points.size(); ++i)
        {
            const V p = c.points[i], q = c.points[i + 1 == c.points.size() ? 0 : i + 1];
            c.newell = add(c.newell, V{(p[1] - q[1]) * (p[2] + q[2]), (p[2] - q[2]) * (p[0] + q[0]),
                                       (p[0] - q[0]) * (p[1] + q[1])});
        }
        c.length = std::sqrt(dot3(c.newell, c.newell));
        if (li >= skinClosed)
        {
            // A joined chain from a flat sheet is collinear: its area is only
            // float noise. Judge it against its perimeter so it stays open.
            float perimeter = 0.f;
            for (size_t i = 0; i < c.points.size(); ++i)
            {
                const V d = sub3(c.points[i + 1 == c.points.size() ? 0 : i + 1], c.points[i]);
                perimeter += std::sqrt(dot3(d, d));
            }
            // A join that bridged separate surfaces (two fins, a building and a
            // flag) crosses itself in the cut plane: leave it open too.
            if (!(c.length > 1e-4f * perimeter * perimeter) || crossesItself(c.points, outward))
            {
                c.newell = {};
                c.length = 0.f;
            }
        }
        c.facing = dot3(c.newell, outward);
        closed.push_back(std::move(c));
    }
    // Loops the skin closed decide whether the source winding is flipped; joined
    // loops only decide it when there are no such loops (an open shell).
    bool anyOutward = false;
    for (size_t li = 0; li < closed.size(); ++li)
        if (li < skinClosed || skinClosed == 0)
            anyOutward = anyOutward || closed[li].facing > 0;
    CapMesh cap;
    for (Candidate &c : closed)
    {
        if (!anyOutward)
        {
            std::reverse(c.points.begin(), c.points.end());
            c.facing = -c.facing;
        }
        if (!(c.facing > 0) || !(c.length > 1e-9f))
        {
            ++stats.openLoops;
            continue;
        }
        bool banded = false;
        const size_t loopFirst = cap.vertices.size();
        if (addEarCap(cap, c.points, outward, c.centre, options.capUvScale, false, banded))
            splitDroppedRimPoints(cap, loopFirst);
        else
        {
            addFanCap(cap, c.points, outward, c.centre, options.capUvScale);
            ++stats.fanLoops;
        }
        ++stats.capLoops;
    }
    appendCapTriangles(piece, cap, options.interiorMaterial);
    compactPiece(piece);
}
// Closes the open boundary loops of one multi-part piece (see Extract). `tri`
// holds three corner positions per triangle in the piece frame. On success
// `submesh` is a ready 0x4000 body (material, 32-bit indices, geometry) and
// the bounds are extended by the cap vertices.
bool buildOpenLoopCap(const std::vector<V> &tri, Bytes &submesh, uint32_t &capTriangles, V &lo, V &hi,
                      float &radius, ChunkCapStats &stats)
{
    submesh.clear();
    capTriangles = 0;
    const size_t corners = tri.size() - tri.size() % 3;
    if (!corners)
        return false;
    V blo = tri[0], bhi = tri[0];
    for (size_t i = 0; i < corners; ++i)
        for (int k = 0; k < 3; ++k)
        {
            blo[k] = std::min(blo[k], tri[i][k]);
            bhi[k] = std::max(bhi[k], tri[i][k]);
        }
    const float diagonal = std::sqrt(dot3(sub3(bhi, blo), sub3(bhi, blo)));
    if (!std::isfinite(diagonal) || !(diagonal > 1e-6f))
        return false;
    // Weld positions on a grid of the tolerance; a point is looked up in its
    // own cell first and only then in the 26 neighbours.
    const double tolerance = 1e-5 * static_cast<double>(diagonal);
    std::map<std::array<int64_t, 3>, std::vector<int>> cells;
    std::vector<V> weld;
    const auto weldId = [&](const V &p) {
        std::array<int64_t, 3> cell;
        for (int k = 0; k < 3; ++k)
            cell[static_cast<size_t>(k)] = static_cast<int64_t>(std::floor(static_cast<double>(p[k]) / tolerance));
        const auto matchIn = [&](const std::vector<int> &ids) {
            for (const int id : ids)
            {
                const V d = sub3(weld[static_cast<size_t>(id)], p);
                if (static_cast<double>(dot3(d, d)) <= tolerance * tolerance)
                    return id;
            }
            return -1;
        };
        const auto own = cells.find(cell);
        if (own != cells.end())
        {
            const int id = matchIn(own->second);
            if (id >= 0)
                return id;
        }
        for (int dx = -1; dx <= 1; ++dx)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dz = -1; dz <= 1; ++dz)
                {
                    if (!dx && !dy && !dz)
                        continue;
                    const auto it = cells.find({cell[0] + dx, cell[1] + dy, cell[2] + dz});
                    if (it == cells.end())
                        continue;
                    const int id = matchIn(it->second);
                    if (id >= 0)
                        return id;
                }
        const int id = static_cast<int>(weld.size());
        weld.push_back(p);
        cells[cell].push_back(id);
        return id;
    };
    std::map<std::pair<int, int>, int> directed;
    std::map<std::pair<int, int>, V> faceNormal; // unit normal of the face owning each directed edge
    for (size_t t = 0; t < corners; t += 3)
    {
        const int a = weldId(tri[t]), b = weldId(tri[t + 1]), c = weldId(tri[t + 2]);
        if (a == b || b == c || a == c)
            continue;
        const V n = cross3(sub3(weld[static_cast<size_t>(b)], weld[static_cast<size_t>(a)]),
                           sub3(weld[static_cast<size_t>(c)], weld[static_cast<size_t>(a)]));
        if (!(dot3(n, n) > 0))
            continue;
        const V unit = normalize3(n);
        for (const auto &edge : {std::pair<int, int>{a, b}, std::pair<int, int>{b, c}, std::pair<int, int>{c, a}})
        {
            ++directed[edge];
            faceNormal[edge] = unit;
        }
    }
    // A boundary edge is used once and has no reverse. Reversed, a loop of
    // them walks in the cap's own winding.
    std::vector<std::pair<int, int>> edges;
    for (const auto &[edge, count] : directed)
        if (count == 1 && directed.find({edge.second, edge.first}) == directed.end())
            edges.push_back({edge.second, edge.first});
    if (edges.empty())
        return false;
    const std::set<std::pair<int, int>> edgeSet(edges.begin(), edges.end());
    std::vector<int> scratch(weld.size(), -1);
    CapMesh cap;
    for (const auto &loop : boundaryLoops(edges, scratch))
    {
        bool isClosed = loop.size() >= 3;
        for (size_t i = 0; isClosed && i < loop.size(); ++i)
            isClosed = edgeSet.count({loop[i], loop[i + 1 == loop.size() ? 0 : i + 1]}) != 0;
        std::vector<int> sorted = loop;
        std::sort(sorted.begin(), sorted.end());
        if (!isClosed || loop.size() > 300 || std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end())
        {
            ++stats.openLoops; // open chain, pinched loop or too big
            continue;
        }
        std::vector<V> points;
        V centre{};
        for (const int w : loop)
        {
            points.push_back(weld[static_cast<size_t>(w)]);
            centre = add(centre, points.back());
        }
        centre = scale3(centre, 1.0f / static_cast<float>(points.size()));
        V newell{};
        for (size_t i = 0; i < points.size(); ++i)
        {
            const V p = points[i], q = points[i + 1 == points.size() ? 0 : i + 1];
            newell = add(newell, V{(p[1] - q[1]) * (p[2] + q[2]), (p[2] - q[2]) * (p[0] + q[0]),
                                   (p[0] - q[0]) * (p[1] + q[1])});
        }
        const float area = 0.5f * std::sqrt(dot3(newell, newell));
        if (!(area > 1e-5f * diagonal * diagonal)) // noise
        {
            ++stats.openLoops;
            continue;
        }
        const V normal = normalize3(newell);
        // The outline of a flat sheet (a fin, a panel) would gain a coincident
        // back face (z-fight): its rim faces lie in the cap plane, where a
        // real hole's walls stand across it. Judged per loop, so a sheet that
        // shares a piece with a solid part still stays open.
        size_t inPlane = 0;
        for (size_t i = 0; i < loop.size(); ++i)
        {
            const auto owner = faceNormal.find({loop[i + 1 == loop.size() ? 0 : i + 1], loop[i]});
            if (owner != faceNormal.end() && std::abs(dot3(owner->second, normal)) > 0.9f)
                ++inPlane;
        }
        float offPlane = 0;
        for (const V &p : points)
            offPlane = std::max(offPlane, std::abs(dot3(sub3(p, centre), normal)));
        if (inPlane * 2 > loop.size() || offPlane > 0.25f * std::sqrt(area))
        {
            ++stats.openLoops;
            continue;
        }
        bool banded = false;
        const size_t loopFirst = cap.vertices.size();
        if (addEarCap(cap, points, normal, centre, FractureOptions{}.capUvScale, false, banded))
            splitDroppedRimPoints(cap, loopFirst);
        else
            addFanCap(cap, points, normal, centre, FractureOptions{}.capUvScale);
        ++stats.capLoops;
    }
    if (cap.indices[kZoneMuscle].empty())
        return false;
    FracPiece holder;
    const std::string material = FractureOptions{}.interiorMaterial;
    appendCapTriangles(holder, cap, material);
    const FracSub &sub = holder.subs.front();
    std::vector<uint32_t> vertices(sub.g.count);
    for (uint32_t i = 0; i < vertices.size(); ++i)
        vertices[i] = i;
    line(submesh, material);
    put(submesh, uint8_t{0});
    put(submesh, static_cast<uint32_t>(sub.indices.size()));
    put(submesh, uint8_t{1});
    for (const uint32_t index : sub.indices)
        put(submesh, index);
    Bytes data = emitGeometry(sub.g, vertices, Frame{}, lo, hi, radius);
    Bytes wrapped;
    chunk(wrapped, 0x5000, data);
    submesh.insert(submesh.end(), wrapped.begin(), wrapped.end());
    capTriangles = static_cast<uint32_t>(sub.indices.size() / 3);
    return true;
}
// Splits every piece into its disconnected islands: triangles joined by shared
// (welded) vertices form components, and components that touch (crossing
// triangles, or a vertex within margin of the other) are kept together, so a
// barrel sunk into a hull stays whole while a part separated by a gap splits
// off. Groups smaller than minSideFaces, and any beyond maxPieces in total,
// merge into the nearest group of the same source piece.
struct IslandGroup
{
    size_t tris = 0;
    V lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    int parent = -1; // -1: live
};
int islandFind(std::vector<int> &p, int x)
{
    while (p[static_cast<size_t>(x)] != x)
    {
        p[static_cast<size_t>(x)] = p[static_cast<size_t>(p[static_cast<size_t>(x)])];
        x = p[static_cast<size_t>(x)];
    }
    return x;
}
struct IslandTri
{
    V p[3];
    V lo, hi;
    int island;
    int w[3]; // welded vertex ids
};
// Segment a-b against the triangle (Moller-Trumbore, closed interval).
bool segmentHitsTriangle(const V &a, const V &b, const V *t)
{
    const V dir = sub3(b, a);
    const V e1 = sub3(t[1], t[0]), e2 = sub3(t[2], t[0]);
    const V pv = cross3(dir, e2);
    const float det = dot3(e1, pv);
    if (std::abs(det) < 1e-20f)
        return false;
    const float inv = 1.0f / det;
    const V tv = sub3(a, t[0]);
    const float u = dot3(tv, pv) * inv;
    if (u < -1e-6f || u > 1.0f + 1e-6f)
        return false;
    const V qv = cross3(tv, e1);
    const float v = dot3(dir, qv) * inv;
    if (v < -1e-6f || u + v > 1.0f + 1e-6f)
        return false;
    const float s = dot3(e2, qv) * inv;
    return s >= -1e-6f && s <= 1.0f + 1e-6f;
}
// Squared distance from p to the triangle (closest point, Ericson). Zero-area
// triangles fall back to the nearest edge point instead of dividing by ~0.
float safeDiv(float n, float d)
{
    return std::abs(d) > 1e-30f ? n / d : 0.0f;
}
V closestOnSegment(const V &p, const V &a, const V &b)
{
    const V ab = sub3(b, a);
    return add(a, scale3(ab, std::min(1.0f, std::max(0.0f, safeDiv(dot3(sub3(p, a), ab), dot3(ab, ab))))));
}
float pointTriangleDistSq(const V &p, const V *t)
{
    const V ab = sub3(t[1], t[0]), ac = sub3(t[2], t[0]), ap = sub3(p, t[0]);
    const float d1 = dot3(ab, ap), d2 = dot3(ac, ap);
    V c;
    if (d1 <= 0 && d2 <= 0)
        c = t[0];
    else
    {
        const V bp = sub3(p, t[1]);
        const float d3 = dot3(ab, bp), d4 = dot3(ac, bp);
        const V cp = sub3(p, t[2]);
        const float d5 = dot3(ab, cp), d6 = dot3(ac, cp);
        const float vc = d1 * d4 - d3 * d2, vb = d5 * d2 - d1 * d6, va = d3 * d6 - d5 * d4;
        if (d3 >= 0 && d4 <= d3)
            c = t[1];
        else if (vc <= 0 && d1 >= 0 && d3 <= 0)
            c = add(t[0], scale3(ab, safeDiv(d1, d1 - d3)));
        else if (d6 >= 0 && d5 <= d6)
            c = t[2];
        else if (vb <= 0 && d2 >= 0 && d6 <= 0)
            c = add(t[0], scale3(ac, safeDiv(d2, d2 - d6)));
        else if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0)
            c = add(t[1], scale3(sub3(t[2], t[1]), safeDiv(d4 - d3, (d4 - d3) + (d5 - d6))));
        else
        {
            const float sum = va + vb + vc;
            if (std::abs(sum) > 1e-30f)
            {
                const float denom = 1.0f / sum;
                c = add(t[0], add(scale3(ab, vb * denom), scale3(ac, vc * denom)));
            }
            else
            {
                // Zero area: the nearest of the three edges.
                float best = 1e30f;
                c = t[0];
                for (int i = 0; i < 3; ++i)
                {
                    const V q = closestOnSegment(p, t[i], t[(i + 1) % 3]);
                    const V dq = sub3(p, q);
                    const float dd = dot3(dq, dq);
                    if (dd < best)
                    {
                        best = dd;
                        c = q;
                    }
                }
            }
        }
    }
    const V d = sub3(p, c);
    return dot3(d, d);
}
// Two triangles touch when they cross or a vertex of one lies within margin of the other.
bool trianglesTouch(const IslandTri &a, const IslandTri &b, float marginSq)
{
    for (int i = 0; i < 3; ++i)
        if (pointTriangleDistSq(a.p[i], b.p) <= marginSq || pointTriangleDistSq(b.p[i], a.p) <= marginSq)
            return true;
    for (int i = 0; i < 3; ++i)
        if (segmentHitsTriangle(a.p[i], a.p[(i + 1) % 3], b.p) || segmentHitsTriangle(b.p[i], b.p[(i + 1) % 3], a.p))
            return true;
    return false;
}
void splitIslandPieces(std::vector<FracPiece> &pieces, float radius, size_t minSideFaces, size_t maxPieces,
                       FractureStats &stats)
{
    const float cell = 1e-4f * std::max(radius, 1e-3f);
    const float margin = 0.005f * radius;
    struct Split
    {
        std::vector<std::vector<int>> triIsland; // per sub, per triangle: group index
        std::vector<IslandGroup> groups;
        std::vector<int> live;
    };
    std::vector<Split> splits(pieces.size());
    size_t total = 0;
    for (size_t k = 0; k < pieces.size(); ++k)
    {
        const FracPiece &piece = pieces[k];
        Split &sp = splits[k];
        // 1. weld by position, union triangle vertices.
        std::map<std::array<long long, 3>, int> weld;
        std::vector<int> dsu;
        std::vector<std::vector<int>> vertexId(piece.subs.size());
        for (size_t si = 0; si < piece.subs.size(); ++si)
        {
            const FracSub &sub = piece.subs[si];
            const PositionReader position(sub.g);
            vertexId[si].assign(sub.g.count, -1);
            for (const uint32_t index : sub.indices)
            {
                if (vertexId[si][index] >= 0)
                    continue;
                const V pt = position(index);
                const std::array<long long, 3> key{std::llround(static_cast<double>(pt[0]) / cell),
                                                   std::llround(static_cast<double>(pt[1]) / cell),
                                                   std::llround(static_cast<double>(pt[2]) / cell)};
                const auto it = weld.emplace(key, static_cast<int>(dsu.size()));
                if (it.second)
                    dsu.push_back(static_cast<int>(dsu.size()));
                vertexId[si][index] = it.first->second;
            }
        }
        for (size_t si = 0; si < piece.subs.size(); ++si)
        {
            const auto &idx = piece.subs[si].indices;
            for (size_t t = 0; t + 2 < idx.size(); t += 3)
            {
                const int a = islandFind(dsu, vertexId[si][idx[t]]);
                const int b = islandFind(dsu, vertexId[si][idx[t + 1]]);
                dsu[static_cast<size_t>(b)] = a;
                const int c = islandFind(dsu, vertexId[si][idx[t + 2]]);
                dsu[static_cast<size_t>(c)] = a;
            }
        }
        std::map<int, int> islandOf; // vertex root -> island index (first-use order)
        std::vector<IslandGroup> islands;
        sp.triIsland.resize(piece.subs.size());
        for (size_t si = 0; si < piece.subs.size(); ++si)
        {
            const FracSub &sub = piece.subs[si];
            const PositionReader position(sub.g);
            const auto &idx = sub.indices;
            sp.triIsland[si].resize(idx.size() / 3);
            for (size_t t = 0; t + 2 < idx.size(); t += 3)
            {
                const int root = islandFind(dsu, vertexId[si][idx[t]]);
                const auto it = islandOf.emplace(root, static_cast<int>(islands.size()));
                if (it.second)
                    islands.emplace_back();
                IslandGroup &g = islands[static_cast<size_t>(it.first->second)];
                sp.triIsland[si][t / 3] = it.first->second;
                ++g.tris;
                for (size_t v = 0; v < 3; ++v)
                {
                    const V pt = position(idx[t + v]);
                    for (int i = 0; i < 3; ++i)
                    {
                        g.lo[i] = std::min(g.lo[i], pt[i]);
                        g.hi[i] = std::max(g.hi[i], pt[i]);
                    }
                }
            }
        }
        // 2. join welded components that touch: triangles that cross, or a vertex
        // within margin of the other component's triangle. A uniform grid of
        // triangle bounds is the broad phase.
        const int n = static_cast<int>(islands.size());
        stats.rawComponents.push_back(static_cast<uint32_t>(n));
        std::vector<int> group(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i)
            group[static_cast<size_t>(i)] = i;
        if (n > 1)
        {
            std::vector<IslandTri> tris;
            for (size_t si = 0; si < piece.subs.size(); ++si)
            {
                const FracSub &sub = piece.subs[si];
                const PositionReader position(sub.g);
                for (size_t t = 0; t < sp.triIsland[si].size(); ++t)
                {
                    IslandTri tri;
                    tri.island = sp.triIsland[si][t];
                    tri.lo = {1e30f, 1e30f, 1e30f};
                    tri.hi = {-1e30f, -1e30f, -1e30f};
                    for (size_t v = 0; v < 3; ++v)
                    {
                        tri.p[v] = position(sub.indices[t * 3 + v]);
                        tri.w[v] = vertexId[si][sub.indices[t * 3 + v]];
                        for (int i = 0; i < 3; ++i)
                        {
                            tri.lo[i] = std::min(tri.lo[i], tri.p[v][i] - margin);
                            tri.hi[i] = std::max(tri.hi[i], tri.p[v][i] + margin);
                        }
                    }
                    tris.push_back(tri);
                }
            }
            const float marginSq = margin * margin;
            const auto overlap = [](const IslandTri &a, const IslandTri &b) {
                for (int i = 0; i < 3; ++i)
                    if (a.lo[i] > b.hi[i] || b.lo[i] > a.hi[i])
                        return false;
                return true;
            };
            const auto tryJoin = [&](int i, int j) {
                const IslandTri &a = tris[static_cast<size_t>(i)], &b = tris[static_cast<size_t>(j)];
                const int ra = islandFind(group, a.island), rb = islandFind(group, b.island);
                if (ra == rb || !overlap(a, b) || !trianglesTouch(a, b, marginSq))
                    return;
                group[static_cast<size_t>(std::max(ra, rb))] = std::min(ra, rb);
            };
            const float gridCell = std::max(0.03f * radius, 1e-3f);
            struct GridEntry
            {
                std::array<long long, 3> cell;
                int tri;
            };
            std::vector<GridEntry> grid;
            std::vector<int> big; // triangles spanning too many cells are tested against everything
            for (size_t ti = 0; ti < tris.size(); ++ti)
            {
                std::array<long long, 3> c0, c1;
                long long cells = 1;
                for (int i = 0; i < 3; ++i)
                {
                    c0[static_cast<size_t>(i)] = static_cast<long long>(std::floor(tris[ti].lo[i] / gridCell));
                    c1[static_cast<size_t>(i)] = static_cast<long long>(std::floor(tris[ti].hi[i] / gridCell));
                    cells *= c1[static_cast<size_t>(i)] - c0[static_cast<size_t>(i)] + 1;
                }
                if (cells > 512)
                {
                    big.push_back(static_cast<int>(ti));
                    continue;
                }
                for (long long x = c0[0]; x <= c1[0]; ++x)
                    for (long long y = c0[1]; y <= c1[1]; ++y)
                        for (long long z = c0[2]; z <= c1[2]; ++z)
                            grid.push_back({{x, y, z}, static_cast<int>(ti)});
            }
            std::sort(grid.begin(), grid.end(), [](const GridEntry &a, const GridEntry &b) {
                return a.cell != b.cell ? a.cell < b.cell : a.tri < b.tri;
            });
            for (size_t run = 0; run < grid.size();)
            {
                size_t end = run + 1;
                while (end < grid.size() && grid[end].cell == grid[run].cell)
                    ++end;
                for (size_t a = run; a < end; ++a)
                    for (size_t b = a + 1; b < end; ++b)
                    {
                        const IslandTri &ta = tris[static_cast<size_t>(grid[a].tri)], &tb = tris[static_cast<size_t>(grid[b].tri)];
                        if (ta.island == tb.island)
                            continue;
                        // Test the pair only in the cell holding the min corner of their bounds overlap.
                        bool owner = true;
                        for (size_t c = 0; c < 3 && owner; ++c)
                            owner = static_cast<long long>(std::floor(std::max(ta.lo[c], tb.lo[c]) / gridCell)) ==
                                    grid[run].cell[c];
                        if (owner)
                            tryJoin(grid[a].tri, grid[b].tri);
                    }
                run = end;
            }
            for (const int bi : big)
                for (size_t tj = 0; tj < tris.size(); ++tj)
                    if (tris[static_cast<size_t>(bi)].island != tris[tj].island)
                        tryJoin(bi, static_cast<int>(tj));
            // A group wholly inside another (no surface contact) is part of it: cast a
            // +X ray from a point of A through B; an odd crossing count means inside.
            // Per group: triangle list, bounds, probe triangle, and whether it is closed.
            struct GroupInfo
            {
                std::vector<int> tris;
                V lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
                bool closed = true;
                int probe = 0; // lowest triangle index
            };
            std::vector<GroupInfo> info(static_cast<size_t>(n));
            for (size_t ti = 0; ti < tris.size(); ++ti)
            {
                GroupInfo &gi = info[static_cast<size_t>(tris[ti].island)];
                if (gi.tris.empty())
                    gi.probe = static_cast<int>(ti);
                gi.tris.push_back(static_cast<int>(ti));
                for (const V &pt : tris[ti].p)
                    for (int c = 0; c < 3; ++c)
                    {
                        gi.lo[c] = std::min(gi.lo[c], pt[c]);
                        gi.hi[c] = std::max(gi.hi[c], pt[c]);
                    }
            }
            for (GroupInfo &gi : info)
            {
                // Parity is only meaningful for a closed surface: every welded edge shared by two triangles.
                std::vector<uint64_t> edges;
                for (const int ti : gi.tris)
                    for (int e = 0; e < 3; ++e)
                    {
                        const uint64_t w0 = static_cast<uint32_t>(tris[static_cast<size_t>(ti)].w[e]);
                        const uint64_t w1 = static_cast<uint32_t>(tris[static_cast<size_t>(ti)].w[(e + 1) % 3]);
                        edges.push_back((std::min(w0, w1) << 32) | std::max(w0, w1));
                    }
                std::sort(edges.begin(), edges.end());
                for (size_t r = 0; r < edges.size() && gi.closed;)
                {
                    size_t e = r + 1;
                    while (e < edges.size() && edges[e] == edges[r])
                        ++e;
                    gi.closed = e - r == 2;
                    r = e;
                }
            }
            const V rayDir{1.0f, 1.7e-3f, 2.9e-3f};
            const float boxEps = 1e-4f * std::max(radius, 1e-3f);
            // Test raw islands against raw closed islands: a folded union of nested shells would count an
            // even number of crossings and read as "outside". Union on every hit (no early break) so the
            // result is the transitive closure of containment, independent of island order.
            for (int a = 0; a < n; ++a)
            {
                const IslandTri &ft = tris[static_cast<size_t>(info[static_cast<size_t>(a)].probe)];
                const V origin = scale3(add(ft.p[0], add(ft.p[1], ft.p[2])), 1.0f / 3.0f);
                for (int b = 0; b < n; ++b)
                {
                    if (b == a || islandFind(group, a) == islandFind(group, b))
                        continue;
                    const GroupInfo &gb = info[static_cast<size_t>(b)];
                    if (!gb.closed)
                        continue;
                    bool inBox = true;
                    for (int c = 0; c < 3 && inBox; ++c)
                        inBox = origin[c] >= gb.lo[c] - boxEps && origin[c] <= gb.hi[c] + boxEps;
                    if (!inBox)
                        continue;
                    int crossings = 0;
                    for (const int ti : gb.tris)
                    {
                        const IslandTri &tri = tris[static_cast<size_t>(ti)];
                        const V e1 = sub3(tri.p[1], tri.p[0]), e2 = sub3(tri.p[2], tri.p[0]);
                        const V pv = cross3(rayDir, e2);
                        const float det = dot3(e1, pv);
                        if (std::abs(det) < 1e-20f)
                            continue;
                        const V tv = sub3(origin, tri.p[0]);
                        const float u = dot3(tv, pv) / det;
                        if (u < 0 || u > 1)
                            continue;
                        const V qv = cross3(tv, e1);
                        const float v = dot3(rayDir, qv) / det;
                        if (v < 0 || u + v > 1)
                            continue;
                        if (dot3(e2, qv) / det > 0)
                            ++crossings;
                    }
                    if (crossings & 1)
                    {
                        const int ra = islandFind(group, a), rb = islandFind(group, b);
                        group[static_cast<size_t>(std::max(ra, rb))] = std::min(ra, rb);
                    }
                }
            }
        }
        sp.groups.resize(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i)
        {
            const int r = islandFind(group, i);
            IslandGroup &g = sp.groups[static_cast<size_t>(r)];
            const IslandGroup &src = islands[static_cast<size_t>(i)];
            g.tris += src.tris;
            for (int c = 0; c < 3; ++c)
            {
                g.lo[c] = std::min(g.lo[c], src.lo[c]);
                g.hi[c] = std::max(g.hi[c], src.hi[c]);
            }
        }
        for (int i = 0; i < n; ++i)
        {
            const int r = islandFind(group, i);
            if (r != i)
                sp.groups[static_cast<size_t>(i)].parent = r;
            else
                sp.live.push_back(i);
        }
        for (auto &row : sp.triIsland)
            for (int &v : row)
                v = islandFind(group, v);
        total += sp.live.size();
    }
    // 3. merge tiny groups, then enforce the piece cap, always into the nearest
    // group of the same source piece.
    const auto mergeSmallest = [&](bool onlyTiny) {
        int bk = -1;
        size_t bi = 0;
        size_t bestTris = static_cast<size_t>(-1);
        for (size_t k = 0; k < splits.size(); ++k)
        {
            if (splits[k].live.size() < 2)
                continue;
            for (size_t li = 0; li < splits[k].live.size(); ++li)
            {
                const size_t t = splits[k].groups[static_cast<size_t>(splits[k].live[li])].tris;
                if (t < bestTris && (!onlyTiny || t < minSideFaces))
                {
                    bestTris = t;
                    bk = static_cast<int>(k);
                    bi = li;
                }
            }
        }
        if (bk < 0)
            return false;
        Split &sp = splits[static_cast<size_t>(bk)];
        IslandGroup &from = sp.groups[static_cast<size_t>(sp.live[bi])];
        float bestDist = 1e30f;
        size_t bj = bi == 0 ? 1 : 0;
        for (size_t lj = 0; lj < sp.live.size(); ++lj)
        {
            if (lj == bi)
                continue;
            const IslandGroup &o = sp.groups[static_cast<size_t>(sp.live[lj])];
            // Gap between the bounding boxes (0 when they overlap); ties go to the lowest group index.
            float d = 0;
            for (int c = 0; c < 3; ++c)
            {
                const float dc = std::max(0.0f, std::max(from.lo[c] - o.hi[c], o.lo[c] - from.hi[c]));
                d += dc * dc;
            }
            if (d < bestDist)
            {
                bestDist = d;
                bj = lj;
            }
        }
        IslandGroup &into = sp.groups[static_cast<size_t>(sp.live[bj])];
        into.tris += from.tris;
        for (int c = 0; c < 3; ++c)
        {
            into.lo[c] = std::min(into.lo[c], from.lo[c]);
            into.hi[c] = std::max(into.hi[c], from.hi[c]);
        }
        from.parent = sp.live[bj];
        sp.live.erase(sp.live.begin() + static_cast<std::ptrdiff_t>(bi));
        --total;
        return true;
    };
    while (mergeSmallest(true))
    {
    }
    while (total > maxPieces && mergeSmallest(false))
    {
    }
    // 4. build the pieces.
    std::vector<FracPiece> out;
    for (size_t k = 0; k < pieces.size(); ++k)
    {
        Split &sp = splits[k];
        if (sp.live.size() < 2)
        {
            out.push_back(std::move(pieces[k]));
            continue;
        }
        for (const int gi : sp.live)
        {
            FracPiece np;
            for (size_t si = 0; si < pieces[k].subs.size(); ++si)
            {
                const FracSub &src = pieces[k].subs[si];
                FracSub ns;
                ns.material = src.material;
                ns.g = src.g;
                for (size_t t = 0; t < sp.triIsland[si].size(); ++t)
                {
                    int r = sp.triIsland[si][t];
                    while (sp.groups[static_cast<size_t>(r)].parent >= 0)
                        r = sp.groups[static_cast<size_t>(r)].parent;
                    if (r == gi)
                        ns.indices.insert(ns.indices.end(), src.indices.begin() + static_cast<std::ptrdiff_t>(t * 3),
                                          src.indices.begin() + static_cast<std::ptrdiff_t>(t * 3 + 3));
                }
                np.subs.push_back(std::move(ns));
            }
            compactPiece(np);
            out.push_back(std::move(np));
        }
        stats.islandSplits += static_cast<uint32_t>(sp.live.size() - 1);
    }
    pieces = std::move(out);
}
uint64_t fnv1a64(const Bytes &b)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    for (const uint8_t c : b)
    {
        h ^= c;
        h *= 0x100000001b3ULL;
    }
    return h;
}
std::string lowerAscii(std::string text)
{
    for (char &c : text)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return text;
}
// Dense by bone handle: 1 for each named bone (exact name, else
// case-insensitive) and every bone below it. Empty when any non-empty name
// matched no bone, so the caller fails closed rather than cut a part that was
// already thrown. derive() already rejected cycles and
// missing parents.
std::vector<uint8_t> excludedBoneMask(const std::map<uint16_t, Bone> &bs, const std::vector<std::string> &names)
{
    if (bs.empty() || names.empty())
        return {};
    std::vector<uint8_t> named(static_cast<size_t>(bs.rbegin()->first) + 1, 0);
    bool any = false;
    for (const std::string &name : names)
    {
        if (name.empty())
            continue;
        bool exact = false;
        for (const auto &[id, b] : bs)
            if (b.name == name)
                named[id] = 1, exact = true;
        if (!exact)
        {
            const std::string lowered = lowerAscii(name);
            for (const auto &[id, b] : bs)
                if (lowerAscii(b.name) == lowered)
                    named[id] = 1, exact = true;
        }
        if (!exact)
            return {};
        any = true;
    }
    if (!any)
        return {};
    std::vector<uint8_t> mask(named.size(), 0);
    for (const auto &[id, b] : bs)
        for (int p = id; p >= 0; p = bs.at(static_cast<uint16_t>(p)).parent)
            if (named[static_cast<size_t>(p)])
            {
                mask[id] = 1;
                break;
            }
    return mask;
}
} // namespace
std::string FractureExcludeKey(const std::vector<std::string> &names)
{
    std::vector<std::string> lowered;
    for (const std::string &name : names)
        if (!name.empty())
            lowered.push_back(lowerAscii(name));
    std::sort(lowered.begin(), lowered.end());
    lowered.erase(std::unique(lowered.begin(), lowered.end()), lowered.end());
    std::string key;
    for (const std::string &name : lowered)
    {
        if (!key.empty())
            key += '\n';
        key += name;
    }
    return key;
}
bool ExtractFracture(const Bytes &bytes, const Bytes &skeleton, const FractureOptions &options,
                     std::vector<GibPiece> &fragments, std::string &error, FractureStats *statsOut)
{
    fragments.clear();
    error.clear();
    FractureStats stats;
    try
    {
        if (bytes.size() > 64 * 1024 * 1024 || skeleton.size() > 16 * 1024 * 1024)
            throw std::runtime_error("oversized Ogre resource");
        if (!(options.minFaceFraction >= 0 && options.minFaceFraction <= 0.5f) || options.minPieces < 2 ||
            options.maxPieces < options.minPieces || options.maxPieces > 64 || options.cutAttempts < 1 ||
            !(options.highRadius > options.lowRadius) || !(options.tiltDegrees >= 0 && options.tiltDegrees <= 60))
            throw std::runtime_error("invalid fracture options");
        const auto m = model(bytes);

        // The cut happens in mesh space; the output bone only decides the frame
        // the pieces are written in and spawned from.
        Frame frame;
        uint16_t boneId = 0;
        std::string boneName;
        std::map<uint16_t, Bone> bs;
        if (!skeleton.empty())
        {
            bs = bones(skeleton);
            for (auto &[id, b] : bs)
                derive(id, bs);
            // The whole hull is cut as one piece in bind pose, in the frame of the
            // skeleton's single root bone, so pieces follow the craft's body rather
            // than an animated leg, rotor or dish; with several roots, the bone that
            // carries the most vertex weight. Which models fracture at all (no
            // turret part) is decided by the caller from the live part tree.
            std::map<uint16_t, double> driving;
            const auto addWeights = [&](const std::vector<Assignment> &list) {
                for (const Assignment &a : list)
                    if (a.weight > 0)
                    {
                        driving[a.bone] += a.weight;
                    }
            };
            bool sharedCounted = false; // shared geometry counts once, however many subs use it
            for (const Sub &sub : m.subs)
                if (!sub.shared)
                    addWeights(sub.assignments);
                else if (!sharedCounted)
                {
                    sharedCounted = true;
                    addWeights(m.assignments);
                }
            int roots = 0;
            uint16_t rootId = 0;
            for (const auto &[id, b] : bs)
                if (b.parent < 0)
                {
                    ++roots;
                    rootId = id;
                }
            if (roots == 1)
                boneId = rootId;
            else if (!driving.empty())
            {
                const auto top = std::max_element(driving.begin(), driving.end(),
                                                  [](const auto &l, const auto &r) { return l.second < r.second; });
                boneId = top->first;
            }
            const auto bone = bs.find(boneId);
            if (bone != bs.end())
            {
                frame = boneFrame(bone->second);
                boneName = bone->second.name;
            }
            else if (!driving.empty())
                throw std::runtime_error("driving bone missing from skeleton");
        }

        // Parts the stock partial fragment already threw stay out of the cut.
        const std::vector<uint8_t> excluded = excludedBoneMask(bs, options.excludeBones);
        // One of them not found: a cut could throw that part a second time.
        if (excluded.empty() && !FractureExcludeKey(options.excludeBones).empty())
            throw std::runtime_error("no excluded bone in skeleton");
        // One part on its own: only its triangles (and its descendants') are cut.
        const std::vector<uint8_t> included = excludedBoneMask(bs, options.includeBones);
        const bool includeOnly = !FractureExcludeKey(options.includeBones).empty();
        if (includeOnly && included.empty())
            throw std::runtime_error("no included bone in skeleton");
        FracPiece whole;
        size_t sourceFaces = 0, excludedFaces = 0;
        for (const Sub &sub : m.subs)
        {
            if (sub.operation != 4)
                throw std::runtime_error("unsupported primitive operation");
            if (sub.indices.size() % 3)
                throw std::runtime_error("incomplete triangle list");
            if (sub.indices.empty())
                continue;
            FracSub fs;
            fs.material = sub.material;
            fs.g = sub.shared ? m.geometry : sub.geometry;
            if (excluded.empty() && !includeOnly)
                fs.indices = sub.indices;
            else
            {
                const std::vector<int> owners = triangleOwners(sub, m, bs, false);
                fs.indices.reserve(sub.indices.size());
                for (size_t t = 0; t < owners.size(); ++t)
                {
                    const int owner = owners[t];
                    const auto inMask = [owner](const std::vector<uint8_t> &mask) {
                        return owner >= 0 && static_cast<size_t>(owner) < mask.size() && mask[static_cast<size_t>(owner)];
                    };
                    if (inMask(excluded) || (includeOnly && !inMask(included)))
                    {
                        ++excludedFaces;
                        continue;
                    }
                    fs.indices.insert(fs.indices.end(), sub.indices.begin() + 3 * t, sub.indices.begin() + 3 * t + 3);
                }
                if (fs.indices.empty())
                    continue;
            }
            sourceFaces += fs.indices.size() / 3;
            whole.subs.push_back(std::move(fs));
        }
        if (!sourceFaces && excludedFaces)
            throw std::runtime_error("every face excluded");
        if (sourceFaces < options.minFaces)
            throw std::runtime_error("too few faces to fracture");
        compactPiece(whole);
        V lo, hi;
        if (!pieceBounds(whole, lo, hi))
            throw std::runtime_error("empty mesh");
        const V diagonal = sub3(hi, lo);
        const float radius = 0.5f * std::sqrt(dot3(diagonal, diagonal));
        if (!std::isfinite(radius) || radius > 100000)
            throw std::runtime_error("invalid bounds");
        if (radius < options.minRadius)
            throw std::runtime_error("below minimum fracture radius");
        const float blend = std::clamp((radius - options.lowRadius) / (options.highRadius - options.lowRadius), 0.0f, 1.0f);
        const uint32_t target = options.minPieces + static_cast<uint32_t>(std::lround(blend * (options.maxPieces - options.minPieces)));
        const float eps = 2e-5f * std::max(radius, 1e-3f);
        const size_t minSideFaces = std::max<size_t>(1, static_cast<size_t>(std::ceil(options.minFaceFraction * static_cast<float>(sourceFaces))));
        const uint64_t seed = fnv1a64(bytes);

        std::vector<FracPiece> pieces;
        pieces.push_back(std::move(whole));
        const float tilt = options.tiltDegrees * 3.14159265f / 180.0f;
        uint32_t cutIndex = 0;
        while (pieces.size() < target)
        {
            int best = -1;
            float bestExtent = 0;
            V bestLo{}, bestHi{};
            for (size_t i = 0; i < pieces.size(); ++i)
            {
                if (pieces[i].dead || pieces[i].faces() < 2 * minSideFaces || pieces[i].faces() < 4)
                    continue;
                V plo, phi;
                if (!pieceBounds(pieces[i], plo, phi))
                    continue;
                const V e = sub3(phi, plo);
                const float extent = std::max({e[0], e[1], e[2]});
                if (extent > bestExtent)
                {
                    bestExtent = extent;
                    best = static_cast<int>(i);
                    bestLo = plo;
                    bestHi = phi;
                }
            }
            if (best < 0)
                break;
            FracPiece &victim = pieces[static_cast<size_t>(best)];
            const V e = sub3(bestHi, bestLo);
            const int axis = e[0] >= e[1] && e[0] >= e[2] ? 0 : (e[1] >= e[2] ? 1 : 2);
            bool done = false;
            for (uint32_t attempt = 0; attempt < options.cutAttempts && !done; ++attempt)
            {
                FracRng rng{seed ^ mix64((static_cast<uint64_t>(cutIndex) << 8) + attempt + 1)};
                const float t = 0.35f + 0.30f * rng.next();
                const float angle = tilt * rng.next();
                const float phi = 6.2831853f * rng.next();
                V base{};
                base[static_cast<size_t>(axis)] = 1.0f;
                V u{}, w{};
                u[static_cast<size_t>((axis + 1) % 3)] = 1.0f;
                w[static_cast<size_t>((axis + 2) % 3)] = 1.0f;
                const V perp = add(scale3(u, std::cos(phi)), scale3(w, std::sin(phi)));
                const V n = normalize3(add(scale3(base, std::cos(angle)), scale3(perp, std::sin(angle))));
                V point = scale3(add(bestLo, bestHi), 0.5f);
                point[static_cast<size_t>(axis)] = bestLo[static_cast<size_t>(axis)] + t * e[static_cast<size_t>(axis)];
                const float planeD = dot3(n, point);
                FracPiece copy = victim; // a rejected cut must leave the piece untouched
                FractureCut cut = cutPiece(copy, n, planeD, eps);
                if (cut.a.faces() < minSideFaces || cut.b.faces() < minSideFaces ||
                    cut.edgesA.empty() || cut.edgesB.empty())
                    continue;
                capSide(cut.a, cut.edgesA, cut.weldPosition, scale3(n, -1.0f), options, stats);
                capSide(cut.b, cut.edgesB, cut.weldPosition, n, options, stats);
                ++stats.cuts;
                victim = std::move(cut.a);
                pieces.push_back(std::move(cut.b));
                done = true;
            }
            ++cutIndex;
            if (!done)
                victim.dead = true;
        }
        if (pieces.size() < 2)
            throw std::runtime_error("could not cut the model");

        // Split disconnected islands so no piece carries geometry attached to nothing.
        splitIslandPieces(pieces, radius, minSideFaces, target + target / 2, stats);

        // Serialize like ExtractGibs: bone frame, centred on the piece bounds.
        std::vector<GibPiece> result;
        for (size_t k = 0; k < pieces.size(); ++k)
        {
            const FracPiece &piece = pieces[k];
            Frame pieceFrame = frame;
            V plo{1e30f, 1e30f, 1e30f}, phi{-1e30f, -1e30f, -1e30f};
            uint32_t capTriangles = 0;
            for (const FracSub &s : piece.subs)
            {
                if (s.material == options.interiorMaterial)
                    capTriangles += static_cast<uint32_t>(s.indices.size() / 3);
                const PositionReader position(s.g);
                for (uint32_t v = 0; v < s.g.count; ++v)
                {
                    const V local = toFrame(frame, position(v));
                    for (int i = 0; i < 3; ++i)
                    {
                        plo[i] = std::min(plo[i], local[i]);
                        phi[i] = std::max(phi[i], local[i]);
                    }
                }
            }
            for (int i = 0; i < 3; ++i)
            {
                pieceFrame.center[i] = (plo[i] + phi[i]) * 0.5f;
                if (!std::isfinite(pieceFrame.center[i]) || std::abs(pieceFrame.center[i]) > 100000)
                    throw std::runtime_error("invalid fracture centre");
            }
            Bytes body;
            put(body, uint16_t{0x1000});
            line(body, "[MeshSerializer_v1.100]");
            const size_t meshChunk = openChunk(body, 0x3000);
            put(body, uint8_t{0});
            uint32_t triangles = 0;
            float pieceRadius = 0;
            V lo2{1e30f, 1e30f, 1e30f}, hi2{-1e30f, -1e30f, -1e30f};
            for (const FracSub &s : piece.subs)
            {
                if (s.indices.empty())
                    continue;
                std::vector<uint32_t> vertices(s.g.count);
                for (uint32_t v = 0; v < s.g.count; ++v)
                    vertices[v] = v;
                const size_t subChunk = openChunk(body, 0x4000);
                line(body, s.material);
                put(body, uint8_t{0});
                put(body, static_cast<uint32_t>(s.indices.size()));
                put(body, uint8_t{1});
                body.insert(body.end(), reinterpret_cast<const uint8_t *>(s.indices.data()),
                            reinterpret_cast<const uint8_t *>(s.indices.data() + s.indices.size()));
                const size_t geometryChunk = openChunk(body, 0x5000);
                appendGeometry(body, s.g, vertices, pieceFrame, lo2, hi2, pieceRadius);
                closeChunk(body, geometryChunk);
                closeChunk(body, subChunk);
                triangles += static_cast<uint32_t>(s.indices.size() / 3);
            }
            if (!triangles)
                continue;
            Bytes bounds;
            for (float v : lo2)
                put(bounds, v);
            for (float v : hi2)
                put(bounds, v);
            put(bounds, pieceRadius);
            chunk(body, 0x9000, bounds);
            closeChunk(body, meshChunk);
            GibPiece out;
            out.piece.name = "frac_" + std::to_string(result.size());
            out.piece.mesh = std::move(body);
            out.piece.triangles = triangles;
            for (int i = 0; i < 3; ++i)
                out.piece.center[i] = pieceFrame.center[i];
            out.bone = boneId;
            out.boneName = boneName;
            out.radius = pieceRadius;
            out.capTriangles = capTriangles;
            result.push_back(std::move(out));
        }
        if (result.size() < 2)
            throw std::runtime_error("no fracture pieces");
        fragments = std::move(result);
        if (statsOut)
            *statsOut = stats;
        return true;
    }
    catch (const std::bad_alloc &)
    {
        fragments.clear();
        error = "out of memory";
        if (statsOut)
        {
            *statsOut = stats;
            statsOut->transient = true;
        }
        return false;
    }
    catch (const std::exception &e)
    {
        fragments.clear();
        error = e.what();
        if (statsOut)
            *statsOut = stats;
        return false;
    }
}
} // namespace BZROpenShim::NativeChunks
