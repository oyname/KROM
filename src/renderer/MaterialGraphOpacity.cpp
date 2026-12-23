#include "renderer/MaterialGraphOpacity.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <string_view>

namespace engine::renderer {

namespace {

using math::Vec2;
using math::Vec4;

template<size_t N>
bool ReadIndexed(const MaterialParam& param, std::string_view prefix, std::array<Vec4, N>& out) noexcept
{
    std::string_view name = param.name;
    if (!name.starts_with(prefix))
        return false;
    name.remove_prefix(prefix.size());
    size_t index = 0u;
    const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), index);
    if (error == std::errc{} && end == name.data() + name.size() && index < N)
        out[index] = {param.value.f[0], param.value.f[1], param.value.f[2], param.value.f[3]};
    return true;
}

// Instruction of an encoded link (index + 1, 5 bits); -1 without one.
int Link(float encoded, int shift = 0) noexcept
{
    return ((static_cast<int>(encoded) >> shift) & 31) - 1;
}

int Op(const Vec4& node) noexcept { return static_cast<int>(node.w); }

int Slot(const Vec4& node) noexcept
{
    return std::clamp(static_cast<int>(node.x), 0, static_cast<int>(assets::kMaterialGraphMaxTextures) - 1);
}

// As in HLSL: 0 for what is not a number.
float Saturate(float value) noexcept { return value > 0.f ? std::min(value, 1.f) : 0.f; }

// Share of input b in a Mix instruction, without its mask.
float MixFactor(const Vec4& node) noexcept
{
    return (node.w - std::floor(node.w)) / 0.999f;
}

// -----------------------------------------------------------------------------
// Symbolic evaluation: how a value depends on the mesh coordinates (u, v)
// -----------------------------------------------------------------------------

enum Trait : uint32_t
{
    kTimed     = 1u << 0u,   // depends on the time
    kWorld     = 1u << 1u,   // ... on the position in the world
    kNormal    = 1u << 2u,   // ... on a decoded normal (screen derivatives)
    kCurved    = 1u << 3u,   // not a linear function of u and v
    kNoRepeat  = 1u << 4u,   // the curved part is not the same in every unit square
    kAlongU    = 1u << 5u,   // the linear part uses u (a timed one: at some time)
    kAlongV    = 1u << 6u,
};
constexpr uint32_t kOrigin = kTimed | kWorld | kNormal;

// cu * u + cv * v + c0, plus an unknown part when kCurved.
struct Channel
{
    float cu = 0.f, cv = 0.f, c0 = 0.f;
    uint32_t traits = 0u;

    // The same at every point (but maybe not at every time).
    [[nodiscard]] bool Uniform() const noexcept { return (traits & (kCurved | kAlongU | kAlongV)) == 0u; }
};

Channel Number(float value) noexcept { return Channel{0.f, 0.f, value, 0u}; }

Channel MeshCoordinate(size_t axis) noexcept
{
    return axis == 0u ? Channel{1.f, 0.f, 0.f, kAlongU} : Channel{0.f, 1.f, 0.f, kAlongV};
}

Channel Settle(Channel c) noexcept
{
    // A coefficient that is zero now stays zero unless time moves it.
    if ((c.traits & kTimed) == 0u)
    {
        c.traits &= ~static_cast<uint32_t>(kAlongU | kAlongV);
        c.traits |= (c.cu != 0.f ? kAlongU : 0u) | (c.cv != 0.f ? kAlongV : 0u);
    }
    return c;
}

// origin: traits of the factor and the offset.
Channel Scaled(const Channel& a, float factor, float offset = 0.f, uint32_t origin = 0u) noexcept
{
    return Settle(Channel{a.cu * factor, a.cv * factor, a.c0 * factor + offset, a.traits | (origin & kOrigin)});
}

Channel Sum(const Channel& a, const Channel& b) noexcept
{
    return Settle(Channel{a.cu + b.cu, a.cv + b.cv, a.c0 + b.c0, a.traits | b.traits});
}

// Exactly: a small remainder adds up with every repetition.
bool WholeNumber(float value) noexcept { return value == std::round(value); }

// Is a function of the value the same in every unit square?
bool Repeats(const Channel& c) noexcept
{
    return (c.traits & (kNoRepeat | kAlongU | kAlongV)) == 0u;
}

// ... a function with period 1 in the value: a repeated texture, a sine.
bool RepeatsAsCoordinate(const Channel& c) noexcept
{
    return (c.traits & kNoRepeat) == 0u && WholeNumber(c.cu) && WholeNumber(c.cv);
}

Channel Curved(uint32_t origin, bool repeats) noexcept
{
    return Channel{0.f, 0.f, 0.f, (origin & kOrigin) | kCurved | (repeats ? 0u : kNoRepeat)};
}

Channel Product(const Channel& a, const Channel& b) noexcept
{
    if (a.Uniform())
        return Scaled(b, a.c0, 0.f, a.traits);
    if (b.Uniform())
        return Scaled(a, b.c0, 0.f, b.traits);
    return Curved(a.traits | b.traits, Repeats(a) && Repeats(b));
}

// Alpha of an instruction: 1, or gain * alpha of one sample + bias, or more than that.
struct Alpha
{
    int sample = -1;           // instruction; -1: 1 everywhere
    float gain = 0.f;
    float bias = 1.f;
    bool curved = false;       // a function of more than one sample
    bool timedLevel = false;   // gain and bias
    uint32_t traits = 0u;      // kOrigin, and kNoRepeat as a function of u and v

    [[nodiscard]] bool One() const noexcept { return sample < 0 && !curved; }
};

Alpha CurvedAlpha(uint32_t traits) noexcept
{
    Alpha a{};
    a.curved = true;
    a.traits = traits & (kOrigin | kNoRepeat);
    return a;
}

Alpha MultiplyAlpha(const Alpha& a, const Alpha& b) noexcept
{
    if (a.One())
        return b;
    return b.One() ? a : CurvedAlpha(a.traits | b.traits);
}

struct Value
{
    std::array<Channel, 3> rgb{};
    Alpha alpha{};
};

// Where a sample reads its texture.
struct Coordinates
{
    Channel x{}, y{};

    // Only scaled and moved, each axis on its own.
    [[nodiscard]] bool Simple() const noexcept
    {
        return (x.traits & (kCurved | kAlongV)) == 0u && (y.traits & (kCurved | kAlongU)) == 0u;
    }
    // Of what is read there.
    [[nodiscard]] uint32_t Traits() const noexcept
    {
        return ((x.traits | y.traits) & kOrigin) |
               (RepeatsAsCoordinate(x) && RepeatsAsCoordinate(y) ? 0u : static_cast<uint32_t>(kNoRepeat));
    }
};

class Evaluation
{
public:
    Evaluation(const MaterialGraphValues& graph, float time) noexcept
        : m_graph(graph), m_time(time) {}

    void Run() noexcept
    {
        const int count = m_graph.NodeCount();
        for (int i = 0; i < count; ++i)
            values[static_cast<size_t>(i)] = Instruction(i);
    }

    // Value of a link as seen by instruction `before`; without a link all 1.
    [[nodiscard]] Value Input(int link, int before) const noexcept
    {
        if (link < 0)
            return Value{{Number(1.f), Number(1.f), Number(1.f)}, {}};
        if (link >= before)   // the compiler orders inputs first
        {
            const Channel unknown = Curved(kOrigin, false);
            return Value{{unknown, unknown, unknown}, CurvedAlpha(kOrigin | kNoRepeat)};
        }
        return values[static_cast<size_t>(link)];
    }

    std::array<Value, assets::kMaterialGraphMaxNodes> values{};
    std::array<Coordinates, assets::kMaterialGraphMaxNodes> coordinates{};   // of the samples

private:
    // KromGraphTextureUV
    [[nodiscard]] Coordinates TextureUV(const Vec4& node, int before) const noexcept
    {
        const size_t slot = static_cast<size_t>(Slot(node));
        const Vec4& local = m_graph.uv[slot * 2u];
        const Vec4& moving = m_graph.uv[slot * 2u + 1u];
        const int uvLink = Link(node.y), scaleLink = Link(node.z), offsetLink = Link(node.z, 5), scrollLink = Link(node.z, 10);
        const auto linked = [&](int link, size_t axis, float fallback) {
            return link >= 0 ? Input(link, before).rgb[axis] : Number(fallback);
        };
        const auto axis = [&](size_t k) {
            const Channel uv = uvLink >= 0 ? Input(uvLink, before).rgb[k] : MeshCoordinate(k);
            const Channel scale = linked(scaleLink, k, k == 0u ? local.x : local.y);
            const Channel offset = linked(offsetLink, k, k == 0u ? local.z : local.w);
            const Channel scroll = linked(scrollLink, k, k == 0u ? moving.x : moving.y);
            const bool moves = scrollLink >= 0 || scroll.c0 != 0.f;
            return Sum(Sum(Product(uv, scale), offset),
                       Scaled(scroll, m_time, 0.f, moves ? static_cast<uint32_t>(kTimed) : 0u));
        };
        return Coordinates{axis(0u), axis(1u)};
    }

    [[nodiscard]] Value Instruction(int i) noexcept
    {
        const Vec4& node = m_graph.nodes[static_cast<size_t>(i)];
        Value out{};
        switch (Op(node))
        {
        case 0:
            out.rgb = {Number(node.x), Number(node.y), Number(node.z)};
            return out;
        case 1: case 17:
        {
            const bool normal = Op(node) == 17;
            const Coordinates uv = TextureUV(node, i);
            coordinates[static_cast<size_t>(i)] = uv;
            const uint32_t traits = uv.Traits() | (normal ? static_cast<uint32_t>(kNormal) : 0u);
            out.rgb.fill(Curved(traits, (traits & kNoRepeat) == 0u));
            if (!normal)
                out.alpha = Alpha{i, 1.f, 0.f, false, false, traits};
            return out;
        }
        case 12:
            out.rgb.fill(Channel{0.f, 0.f, m_time * node.y, kTimed});
            return out;
        case 13:
            out.rgb = {Scaled(MeshCoordinate(0u), node.x), Scaled(MeshCoordinate(1u), node.y), Number(0.f)};
            return out;
        case 14:
            out.rgb = {Curved(kWorld, false), Curved(kWorld, false), Number(0.f)};
            return out;
        case 15:
        {
            const Coordinates uv = TextureUV(node, i);
            out.rgb = {uv.x, uv.y, Number(0.f)};
            return out;
        }
        case 4:
            return Mix(node, i);
        default:
            return Math(node, i);
        }
    }

    [[nodiscard]] Value Math(const Vec4& node, int i) const noexcept
    {
        const Value a = Input(Link(node.x), i), b = Input(Link(node.x, 5), i);
        Value out{};
        const auto each = [&](auto&& f) {
            for (size_t k = 0u; k < 3u; ++k)
                out.rgb[k] = f(Scaled(a.rgb[k], node.y), Scaled(b.rgb[k], node.z));
        };
        // A function of one or two values that is neither their sum nor a multiple.
        const auto general = [](const Channel& x, const Channel& y, auto&& f) {
            if (!x.Uniform() || !y.Uniform())
                return Curved(x.traits | y.traits, Repeats(x) && Repeats(y));
            Channel c = Number(f(x.c0, y.c0));
            c.traits = (x.traits | y.traits) & kOrigin;
            return c;
        };
        switch (Op(node))
        {
        case 2:
            each([](const Channel& x, const Channel& y) { return Sum(x, y); });
            out.alpha = MultiplyAlpha(a.alpha, b.alpha);
            break;
        case 3:
            each([](const Channel& x, const Channel& y) { return Product(x, y); });
            out.alpha = MultiplyAlpha(a.alpha, b.alpha);
            break;
        case 5:
        {
            const int channel = std::clamp(static_cast<int>(node.y), 0, 3);
            if (channel < 3)
                out.rgb.fill(a.rgb[static_cast<size_t>(channel)]);
            else
                out.rgb.fill(a.alpha.One() ? Number(1.f) : Curved(a.alpha.traits, (a.alpha.traits & kNoRepeat) == 0u));
            break;
        }
        case 6:
            each([](const Channel& x, const Channel& y) { return Sum(x, Scaled(y, -1.f)); });
            out.alpha = MultiplyAlpha(a.alpha, b.alpha);
            break;
        case 7:
            each([&](const Channel& x, const Channel& y) {
                return general(x, y, [](float p, float q) { return std::pow(std::max(p, 0.f), q); });
            });
            out.alpha = MultiplyAlpha(a.alpha, b.alpha);
            break;
        case 8:
            each([](const Channel& x, const Channel&) { return Scaled(x, -1.f, 1.f); });
            out.alpha = a.alpha;
            break;
        case 9:
            each([&](const Channel& x, const Channel&) {
                return general(x, Channel{}, [](float p, float) { return Saturate(p); });
            });
            out.alpha = a.alpha;
            break;
        case 10:
            for (size_t k = 0u; k < 3u; ++k)
                out.rgb[k] = Scaled(a.rgb[k], node.z - node.y, node.y);
            out.alpha = a.alpha;
            break;
        case 16:
        {
            uint32_t traits = kNormal;
            for (size_t k = 0u; k < 3u; ++k)
                traits |= a.rgb[k].traits | b.rgb[k].traits;
            out.rgb.fill(Curved(traits, false));
            break;
        }
        default:   // 11, Sine
            each([&](const Channel& x, const Channel&) {
                if (!x.Uniform())
                    return Curved(x.traits, RepeatsAsCoordinate(x));
                return general(x, Channel{}, [](float p, float) { return 0.5f + 0.5f * std::sin(p * 6.2831853f); });
            });
            out.alpha = a.alpha;
            break;
        }
        return out;
    }

    [[nodiscard]] Value Mix(const Vec4& node, int i) const noexcept
    {
        const Value a = Input(Link(node.x), i), b = Input(Link(node.x, 5), i);
        const int maskLink = Link(node.x, 10);
        const float strength = MixFactor(node);
        Channel factor = Number(Saturate(strength));
        if (maskLink >= 0 && strength > 0.f)
        {
            const Value mask = Input(maskLink, i);
            const Channel& red = mask.rgb[0];
            if (red.Uniform() && mask.alpha.One())
            {
                factor = Number(Saturate(strength * red.c0));
                factor.traits = red.traits & kOrigin;
            }
            else
                factor = Curved(red.traits | mask.alpha.traits,
                                Repeats(red) && (mask.alpha.traits & kNoRepeat) == 0u);
        }
        const bool uniform = factor.Uniform();
        const bool timed = (factor.traits & kTimed) != 0u;
        const float f = factor.c0;

        Value out{};
        for (size_t k = 0u; k < 3u; ++k)
        {
            const Channel x = Scaled(a.rgb[k], node.y), y = Scaled(b.rgb[k], node.z);
            out.rgb[k] = uniform
                ? Sum(Scaled(x, 1.f - f, 0.f, factor.traits), Scaled(y, f, 0.f, factor.traits))
                : Curved(x.traits | y.traits | factor.traits, Repeats(x) && Repeats(y) && Repeats(factor));
        }

        if (a.alpha.One() && b.alpha.One())
            return out;
        if (uniform && !timed && f <= 0.f)
            out.alpha = a.alpha;
        else if (uniform && !timed && f >= 1.f)
            out.alpha = b.alpha;
        else if (uniform && !a.alpha.curved && !b.alpha.curved &&
                 (a.alpha.sample < 0 || b.alpha.sample < 0 || a.alpha.sample == b.alpha.sample))
        {
            out.alpha.sample = std::max(a.alpha.sample, b.alpha.sample);
            out.alpha.gain = a.alpha.gain * (1.f - f) + b.alpha.gain * f;
            out.alpha.bias = a.alpha.bias * (1.f - f) + b.alpha.bias * f;
            out.alpha.timedLevel = timed || a.alpha.timedLevel || b.alpha.timedLevel;
            out.alpha.traits = a.alpha.traits | b.alpha.traits | (factor.traits & kOrigin);
        }
        else
            out.alpha = CurvedAlpha(a.alpha.traits | b.alpha.traits | (factor.traits & kOrigin) |
                                    (Repeats(factor) ? 0u : static_cast<uint32_t>(kNoRepeat)));
        return out;
    }

    const MaterialGraphValues& m_graph;
    float m_time = 0.f;
};

// -----------------------------------------------------------------------------
// Numeric evaluation for the bake
// -----------------------------------------------------------------------------

struct Shape
{
    const MaterialGraphValues& graph;
    const MaterialGraphImages& images;
    uint32_t needed = 0u;

    [[nodiscard]] float Alpha(float u, float v) const noexcept
    {
        std::array<Vec4, assets::kMaterialGraphMaxNodes> values{};
        const auto uvValue = [&](int link, const Vec2& fallback) {
            if (link < 0 || link >= static_cast<int>(values.size()))
                return fallback;
            return Vec2{values[static_cast<size_t>(link)].x, values[static_cast<size_t>(link)].y};
        };
        // Without the scroll: what depends on the time is not baked.
        const auto textureUV = [&](const Vec4& node) {
            const Vec4& local = graph.uv[static_cast<size_t>(Slot(node)) * 2u];
            const Vec2 uv = uvValue(Link(node.y), {u, v});
            const Vec2 scale = uvValue(Link(node.z), {local.x, local.y});
            const Vec2 offset = uvValue(Link(node.z, 5), {local.z, local.w});
            return Vec2{uv.x * scale.x + offset.x, uv.y * scale.y + offset.y};
        };
        const int count = graph.NodeCount();
        for (int i = 0; i < count; ++i)
        {
            if (((needed >> i) & 1u) == 0u)
                continue;
            const Vec4& node = graph.nodes[static_cast<size_t>(i)];
            Vec4& out = values[static_cast<size_t>(i)];
            switch (Op(node))
            {
            case 0:
                out = {node.x, node.y, node.z, 1.f};
                break;
            case 1:
            {
                const Vec2 uv = textureUV(node);
                out = images[static_cast<size_t>(Slot(node))].Sample(uv.x, uv.y);
                break;
            }
            case 13:
                out = {u * node.x, v * node.y, 0.f, 1.f};
                break;
            case 15:
            {
                const Vec2 uv = textureUV(node);
                out = {uv.x, uv.y, 0.f, 1.f};
                break;
            }
            case 12: case 14: case 16: case 17:
                out = {0.f, 0.f, 0.f, 1.f};   // only their alpha can matter here
                break;
            default:
                out = Math(node, i, values);
                break;
            }
        }
        if (const int base = graph.BaseColor(); base >= 0)
            return values[static_cast<size_t>(base)].w;
        const Vec2 scale = uvValue(Link(graph.uv[1].z), graph.directScale);
        const Vec2 offset = uvValue(Link(graph.uv[1].w), graph.directOffset);
        return images[static_cast<size_t>(kGraphOpacityAlbedo)].Sample(u * scale.x + offset.x, v * scale.y + offset.y).w;
    }

private:
    [[nodiscard]] static Vec4 Math(const Vec4& node, int i,
                                   const std::array<Vec4, assets::kMaterialGraphMaxNodes>& values) noexcept
    {
        const auto input = [&](int link) {
            return link >= 0 && link < i ? values[static_cast<size_t>(link)] : Vec4{1.f, 1.f, 1.f, 1.f};
        };
        const Vec4 a = input(Link(node.x)), b = input(Link(node.x, 5));
        const Vec4 l{a.x * node.y, a.y * node.y, a.z * node.y, a.w};
        const Vec4 r{b.x * node.z, b.y * node.z, b.z * node.z, b.w};
        const auto map = [&](float alpha, auto&& f) { return Vec4{f(l.x, r.x), f(l.y, r.y), f(l.z, r.z), alpha}; };
        switch (Op(node))
        {
        case 2: return map(l.w * r.w, [](float x, float y) { return x + y; });
        case 3: return map(l.w * r.w, [](float x, float y) { return x * y; });
        case 4:
        {
            const Vec4 mask = input(Link(node.x, 10));
            const float f = Saturate(MixFactor(node) * mask.x * mask.w);
            return map(l.w + (r.w - l.w) * f, [f](float x, float y) { return x + (y - x) * f; });
        }
        case 5:
        {
            const int channel = std::clamp(static_cast<int>(node.y), 0, 3);
            const float value = channel == 0 ? a.x : channel == 1 ? a.y : channel == 2 ? a.z : a.w;
            return {value, value, value, 1.f};
        }
        case 6: return map(l.w * r.w, [](float x, float y) { return x - y; });
        case 7: return map(l.w * r.w, [](float x, float y) { return std::pow(std::max(x, 0.f), y); });
        case 8: return map(l.w, [](float x, float) { return 1.f - x; });
        case 9: return map(l.w, [](float x, float) { return Saturate(x); });
        case 10:
        {
            const float range = node.z - node.y;
            return {node.y + range * a.x, node.y + range * a.y, node.y + range * a.z, a.w};
        }
        default: return map(l.w, [](float x, float) { return 0.5f + 0.5f * std::sin(x * 6.2831853f); });
        }
    }
};

} // namespace

int MaterialGraphValues::NodeCount() const noexcept
{
    return std::clamp(static_cast<int>(outputs.z), 0, static_cast<int>(nodes.size()));
}

int MaterialGraphValues::BaseColor() const noexcept
{
    const int base = outputs.x >= 0.f ? static_cast<int>(outputs.x) : -1;
    return base < NodeCount() ? base : -1;
}

MaterialGraphValues ReadMaterialGraphValues(const MaterialInstance& instance) noexcept
{
    MaterialGraphValues graph{};
    for (const MaterialParam& param : instance.parameterOverrides)
    {
        if (param.name == "graphOutputs")
            graph.outputs = {param.value.f[0], param.value.f[1], param.value.f[2], param.value.f[3]};
        else if (param.name == "albedo")
            graph.hasAlbedo = param.texture.IsValid();
        else if (param.name == "boxTileSize")
            graph.boxProjection = param.value.f[0] > 0.f;
        else if (!ReadIndexed(param, "graphNode", graph.nodes))
            (void)ReadIndexed(param, "graphUV", graph.uv);
    }
    graph.directScale = {graph.uv[3].z, graph.uv[3].w};
    graph.directOffset = {graph.uv[5].z, graph.uv[5].w};
    return graph;
}

// Inputs come before the nodes that use them. An alpha other than 1 only comes
// from a texture sample and passes through the math nodes.
uint32_t MaterialGraphOpaqueNodes(const MaterialGraphValues& graph) noexcept
{
    uint32_t opaque = 0u;
    const auto isOpaque = [&](int i) { return i < 0 || ((opaque >> i) & 1u) != 0u; };
    const int count = graph.NodeCount();
    for (int i = 0; i < count; ++i)
    {
        const Vec4& node = graph.nodes[static_cast<size_t>(i)];
        bool one = true;
        switch (Op(node))
        {
        case 1: // Texture
            one = false;
            break;
        case 2: case 3: case 4: case 6: case 7:     // two inputs
        case 8: case 9: case 10: case 11:           // one input, b is not linked
            one = isOpaque(Link(node.x)) && isOpaque(Link(node.x, 5));
            break;
        default: // constants, coordinates, time, normals and Separate
            break;
        }
        opaque |= one ? 1u << i : 0u;
    }
    return opaque;
}

bool MaterialGraphLightAnimated(const MaterialGraphValues& graph) noexcept
{
    const int count = graph.NodeCount();
    uint32_t needed = 0u;
    const auto add = [&](int i) { if (i >= 0 && i < count) needed |= 1u << i; };
    add(static_cast<int>(graph.outputs.x));
    add(static_cast<int>(graph.outputs.y));
    add(Link(graph.outputs.w));   // metallic
    add(Link(graph.uv[7].w));     // specular
    for (int i = count - 1; i >= 0; --i)
    {
        if (((needed >> i) & 1u) == 0u)
            continue;
        const Vec4& node = graph.nodes[static_cast<size_t>(i)];
        switch (Op(node))
        {
        case 12: // Time
            return true;
        case 0: case 1: case 13: case 14: case 15: case 17: // constants, samples, coordinates
            break;
        default:
            add(Link(node.x));
            add(Link(node.x, 5));
            add(Link(node.x, 10));
            break;
        }
    }
    return false;
}

MaterialGraphShapeNeeds MaterialGraphShape(const MaterialGraphValues& graph, uint32_t opaque) noexcept
{
    MaterialGraphShapeNeeds needs{};
    const auto add = [](uint32_t& mask, int i) { if (i >= 0) mask |= 1u << i; };
    if (const int base = graph.BaseColor(); base >= 0)
        add(needs.alpha, base);
    else
    {
        // Links of the material's own UV transform (KromGraphDirectUV).
        add(needs.values, Link(graph.uv[1].z));
        add(needs.values, Link(graph.uv[1].w));
    }
    for (int i = graph.NodeCount() - 1; i >= 0; --i)
    {
        const bool needsValue = ((needs.values >> i) & 1u) != 0u;
        const bool needsAlpha = ((needs.alpha >> i) & 1u) != 0u && ((opaque >> i) & 1u) == 0u;
        if (!needsValue && !needsAlpha)
            continue;
        const Vec4& node = graph.nodes[static_cast<size_t>(i)];
        switch (Op(node))
        {
        case 0: case 13: case 14: // constant, mesh UV, world position
            break;
        case 12: // Time
            needs.animated = true;
            break;
        case 1: case 15: case 17: // texture samples and their coordinates
        {
            for (const int shift : {0, 5, 10})
                add(needs.values, Link(node.z, shift));
            add(needs.values, Link(node.y));
            const Vec4& scroll = graph.uv[static_cast<size_t>(Slot(node)) * 2u + 1u];
            needs.animated |= Link(node.z, 10) >= 0 || scroll.x != 0.f || scroll.y != 0.f;
            break;
        }
        case 5: // Separate: a color, or the alpha as one
            add(node.y >= 3.f ? needs.alpha : needs.values, Link(node.x));
            break;
        case 4: // Mix: the mask (its red times its alpha) blends the alphas too
            add(needs.values, Link(node.x, 10));
            add(needs.alpha, Link(node.x, 10));
            [[fallthrough]];
        default:
            for (const int shift : {0, 5})
            {
                if (needsValue)
                    add(needs.values, Link(node.x, shift));
                if (needsAlpha)
                    add(needs.alpha, Link(node.x, shift));
            }
            break;
        }
    }
    return needs;
}

MaterialGraphOpacity EvaluateMaterialGraphOpacity(const MaterialGraphValues& graph, float time) noexcept
{
    Evaluation evaluation(graph, time);
    evaluation.Run();

    MaterialGraphOpacity out{};
    const auto unsupported = [](const char* reason) {
        MaterialGraphOpacity result{};
        result.source = MaterialGraphOpacity::Source::Unsupported;
        result.reason = reason;
        return result;
    };
    Coordinates uv{};
    uint32_t traits = 0u;
    bool curved = false;
    if (const int base = graph.BaseColor(); base >= 0)
    {
        const Alpha& alpha = evaluation.values[static_cast<size_t>(base)].alpha;
        if (alpha.One())
            return out;
        traits = alpha.traits;
        curved = alpha.curved;
        if (!curved)
        {
            uv = evaluation.coordinates[static_cast<size_t>(alpha.sample)];
            out.slot = Slot(graph.nodes[static_cast<size_t>(alpha.sample)]);
            out.gain = alpha.gain;
            out.bias = alpha.bias;
            out.animatedLevel = alpha.timedLevel;
        }
    }
    else
    {
        // KromGraphDirectUV
        const int scaleLink = Link(graph.uv[1].z), offsetLink = Link(graph.uv[1].w), count = graph.NodeCount();
        const Value scale = evaluation.Input(scaleLink, count), offset = evaluation.Input(offsetLink, count);
        const auto axis = [&](size_t k, float ownScale, float ownOffset) {
            return Sum(Product(MeshCoordinate(k), scaleLink >= 0 ? scale.rgb[k] : Number(ownScale)),
                       offsetLink >= 0 ? offset.rgb[k] : Number(ownOffset));
        };
        uv = Coordinates{axis(0u, graph.directScale.x, graph.directOffset.x),
                         axis(1u, graph.directScale.y, graph.directOffset.y)};
        traits = uv.Traits();
        out.slot = kGraphOpacityAlbedo;
    }

    if ((traits & kWorld) != 0u)
        return unsupported("its material graph cuts it by the position in the world");
    if ((traits & kNormal) != 0u)
        return unsupported("its material graph cuts it by a normal map");
    const bool timed = (traits & kTimed) != 0u;
    // The box projection leaves no room for another transform: its instance values hold the tile size.
    const bool boxed = graph.boxProjection &&
        (((uv.x.traits | uv.y.traits) & kTimed) != 0u || uv.x.cu != 1.f || uv.y.cv != 1.f || uv.x.c0 != 0.f || uv.y.c0 != 0.f);
    if (!curved && uv.Simple() && !boxed)
    {
        out.source = MaterialGraphOpacity::Source::Texture;
        out.uvScale = {uv.x.cu, uv.y.cv};
        out.uvOffset = {uv.x.c0, uv.y.c0};
        out.animated = timed;
        // Texture coordinates repeat: the remainder keeps its precision in a long session.
        if (timed)
            out.uvOffset = {out.uvOffset.x - std::floor(out.uvOffset.x), out.uvOffset.y - std::floor(out.uvOffset.y)};
        for (float* value : {&out.uvScale.x, &out.uvScale.y, &out.uvOffset.x, &out.uvOffset.y, &out.gain, &out.bias})
            if (!std::isfinite(*value))
                *value = 0.f;
        return out;
    }
    if (timed)
        return unsupported(boxed && !curved && uv.Simple()
            ? "its material graph moves a box-projected texture"
            : "its material graph animates more than the place and size of one texture");
    out = {};
    out.source = MaterialGraphOpacity::Source::Baked;
    out.repeats = (traits & kNoRepeat) == 0u;
    return out;
}

MaterialGraphValues CanonicalGraphShape(const MaterialGraphValues& graph, uint32_t& usedTextures,
                                        GraphTextureSlots* originalSlots) noexcept
{
    const uint32_t opaque = MaterialGraphOpaqueNodes(graph);
    const MaterialGraphShapeNeeds needs = MaterialGraphShape(graph, opaque);
    MaterialGraphValues out{};
    usedTextures = 0u;
    const int count = graph.NodeCount(), base = graph.BaseColor();
    // Only the instructions the shape depends on, numbered anew. A link to
    // another one becomes none: both stand for alpha 1.
    std::array<int, assets::kMaterialGraphMaxNodes> number{};   // + 1, as in a link
    GraphTextureSlots slots{};
    slots.fill(kGraphOpacityTextures);
    size_t nextSlot = 0u;
    if (originalSlots)
        (*originalSlots)[kGraphOpacityAlbedo] = kGraphOpacityAlbedo;
    int kept = 0;
    const auto link = [&](float encoded, int shift) {
        const int i = Link(encoded, shift);
        return i >= 0 && i < count ? number[static_cast<size_t>(i)] << shift : 0;
    };
    for (int i = 0; i < count; ++i)
    {
        const size_t at = static_cast<size_t>(i);
        const bool value = ((needs.values >> i) & 1u) != 0u;
        const bool alpha = ((needs.alpha >> i) & 1u) != 0u && ((opaque >> i) & 1u) == 0u;
        if (!value && !alpha)
            continue;
        math::Vec4 node = graph.nodes[at];
        const int op = Op(node);
        if (op == 1 || op == 15 || op == 17)
        {
            const size_t original = static_cast<size_t>(Slot(node));
            size_t& slot = slots[original];
            if (slot == kGraphOpacityTextures)
            {
                slot = nextSlot++;
                if (originalSlots)
                    (*originalSlots)[slot] = original;
            }
            node.x = static_cast<float>(slot);
            // A linked transform overrides that part of the slot's defaults.
            const Vec4& local = graph.uv[original * 2u];
            Vec4& uv = out.uv[slot * 2u];
            if (Link(node.z) < 0)
            {
                uv.x = local.x;
                uv.y = local.y;
            }
            if (Link(node.z, 5) < 0)
            {
                uv.z = local.z;
                uv.w = local.w;
            }
            if (Link(node.z, 10) < 0)
            {
                out.uv[slot * 2u + 1u].x = graph.uv[original * 2u + 1u].x;
                out.uv[slot * 2u + 1u].y = graph.uv[original * 2u + 1u].y;
            }
            if (op != 15)
                usedTextures |= 1u << slot;
            node.y = static_cast<float>(link(node.y, 0));
            node.z = static_cast<float>(link(node.z, 0) | link(node.z, 5) | link(node.z, 10));
        }
        else if (op != 0 && op != 12 && op != 13 && op != 14)
        {
            node.x = static_cast<float>(link(node.x, 0) | link(node.x, 5) | link(node.x, 10));
            if (!value && op != 5)
                node.y = node.z = 0.f;   // factors of the color
        }
        number[at] = kept + 1;
        out.nodes[static_cast<size_t>(kept++)] = node;
    }
    if (base >= 0 && number[static_cast<size_t>(base)] == 0)
        number[static_cast<size_t>(base)] = ++kept;   // opaque: a constant, alpha 1
    out.outputs = {base >= 0 ? static_cast<float>(number[static_cast<size_t>(base)] - 1) : -1.f, -1.f,
                   static_cast<float>(kept), 0.f};
    out.boxProjection = graph.boxProjection;
    if (base < 0)
    {
        usedTextures |= 1u << kGraphOpacityAlbedo;
        out.uv[1].z = static_cast<float>(link(graph.uv[1].z, 0));
        out.uv[1].w = static_cast<float>(link(graph.uv[1].w, 0));
        if (out.uv[1].z == 0.f)
            out.directScale = graph.directScale;
        if (out.uv[1].w == 0.f)
            out.directOffset = graph.directOffset;
        out.hasAlbedo = graph.hasAlbedo;
    }
    return out;
}

bool SameGraphValues(const MaterialGraphValues& a, const MaterialGraphValues& b) noexcept
{
    return a.outputs == b.outputs && a.nodes == b.nodes && a.uv == b.uv &&
           a.directScale.x == b.directScale.x && a.directScale.y == b.directScale.y &&
           a.directOffset.x == b.directOffset.x && a.directOffset.y == b.directOffset.y &&
           a.hasAlbedo == b.hasAlbedo && a.boxProjection == b.boxProjection;
}

math::Vec4 MaterialGraphImage::Sample(float u, float v) const noexcept
{
    if (!texel)
        return {1.f, 1.f, 1.f, 1.f};
    if (!std::isfinite(u) || !std::isfinite(v))
        return {};
    const float x = (u - std::floor(u)) * static_cast<float>(width) - 0.5f;
    const float y = (v - std::floor(v)) * static_cast<float>(height) - 0.5f;
    const float fx = x - std::floor(x), fy = y - std::floor(y);
    const auto wrap = [](float cell, uint32_t n) {
        return static_cast<uint32_t>((static_cast<int64_t>(std::floor(cell)) + static_cast<int64_t>(n)) % static_cast<int64_t>(n));
    };
    const uint32_t x0 = wrap(x, width), y0 = wrap(y, height);
    const uint32_t x1 = (x0 + 1u) % width, y1 = (y0 + 1u) % height;
    const auto at = [&](uint32_t cx, uint32_t cy) {
        return texel(static_cast<size_t>(cy) * width + cx);
    };
    return (at(x0, y0) * (1.f - fx) + at(x1, y0) * fx) * (1.f - fy) +
           (at(x0, y1) * (1.f - fx) + at(x1, y1) * fx) * fy;
}

void BakeMaterialGraphOpacity(const MaterialGraphValues& graph, const MaterialGraphImages& images,
                              uint32_t size, uint8_t* out)
{
    const MaterialGraphShapeNeeds needs = MaterialGraphShape(graph, MaterialGraphOpaqueNodes(graph));
    const Shape shape{graph, images, needs.alpha | needs.values};
    // Four taps per texel: the graph may repeat its textures several times in the plane.
    const float step = 1.f / static_cast<float>(size);
    for (uint32_t y = 0u; y < size; ++y)
        for (uint32_t x = 0u; x < size; ++x)
        {
            float sum = 0.f;
            for (const float dy : {0.25f, 0.75f})
                for (const float dx : {0.25f, 0.75f})
                    sum += shape.Alpha((static_cast<float>(x) + dx) * step, (static_cast<float>(y) + dy) * step);
            const float alpha = std::isfinite(sum) ? Saturate(sum * 0.25f) : 0.f;
            out[static_cast<size_t>(y) * size + x] = static_cast<uint8_t>(alpha * 255.f + 0.5f);
        }
}

} // namespace engine::renderer
