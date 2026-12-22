// The adaptive hemisphere of the radiance cascades (RcGuideUv, RC_ACCUMULATE and
// RcWriteRayGuide in shaders/radiance_cascades.hlsl) against even rays, on the CPU: the
// probes of a small floor in a box room, four cascades, rays, weights, merge and guide as
// in the shader, without its occlusion test and without the packing of the light.
// The light must stay the same on average; how much calmer it gets is printed.
#include "TestFramework.hpp"
#include "addons/radiance_cascades/RadianceCascadesFeature.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <vector>

using namespace engine;

namespace {

constexpr double kPi = 3.14159265358979;
constexpr double kSpacing = 0.25;
constexpr double kHemisphere = 1.0 / (2.0 * kPi);   // density of an even ray
constexpr int kCascades = 4;

struct Vec { double x, y, z; };
Vec operator+(Vec a, Vec b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
Vec operator*(Vec a, double s) { return { a.x * s, a.y * s, a.z * s }; }
double Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double At(Vec v, int k) { return k == 0 ? v.x : k == 1 ? v.y : v.z; }

// A rectangle on the plane axis = at; u and v are the two axes after it.
struct Patch { int axis; double at, u0, u1, v0, v1, light; };
struct Room
{
    std::vector<Patch> patches;
    int lamp = -1;             // the patch the aimed samples know
    double wall = 0.05;
    Vec size{ 9.7, 3.9, 9.3 };
};

double Trace(const Room& room, Vec o, Vec d, int& patch, double& t)
{
    t = 1e30;
    patch = -1;
    for (int k = 0; k < 3; ++k)
        if (std::abs(At(d, k)) > 1e-12)
            t = std::min(t, ((At(d, k) > 0.0 ? At(room.size, k) : 0.0) - At(o, k)) / At(d, k));
    double light = room.wall;
    for (size_t i = 0; i < room.patches.size(); ++i)
    {
        const Patch& p = room.patches[i];
        if (std::abs(At(d, p.axis)) < 1e-12)
            continue;
        const double q = (p.at - At(o, p.axis)) / At(d, p.axis);
        const Vec hit = o + d * q;
        const double u = At(hit, (p.axis + 1) % 3), v = At(hit, (p.axis + 2) % 3);
        if (q > 1e-6 && q < t + 1e-6 && u >= p.u0 && u <= p.u1 && v >= p.v0 && v <= p.v1)
        {
            t = std::min(q, t);
            light = p.light;
            patch = static_cast<int>(i);
        }
    }
    return light;
}

Vec Direction(double ux, double uy)   // RcDirection
{
    const double y = 2.0 * uy - 1.0, r = std::sqrt(std::max(1.0 - y * y, 0.0));
    return { r * std::cos(2.0 * kPi * ux), y, r * std::sin(2.0 * kPi * ux) };
}

enum class Weights { Shader, NoRayWeight, ActualMis };
struct Mode
{
    bool guided = false;
    Weights weights = Weights::Shader;
    double divisor = 1.0;   // rcRayDivisor
};

struct Guide   // RcRayGuide
{
    std::array<uint32_t, 64> bytes{};
    uint32_t total = 0u;
    double Ratio(double ux, double uy) const
    {
        int x = std::min(static_cast<int>(ux * 16.0), 15), y = std::min(static_cast<int>(uy * 8.0), 7);
        if (x >= 8) { x -= 8; y = 7 - y; }
        return total == 0u ? 1.0 : 64.0 * bytes[y * 8 + x] / total;
    }
    double Warp(double& ux, double& uy) const   // RcGuideUv
    {
        const bool fold = ux >= 0.5;
        double at = (fold ? 1.0 - uy : uy) * total;
        const double vx = fold ? ux * 2.0 - 1.0 : ux * 2.0;
        const auto rowSum = [&](int row)
        {
            uint32_t s = 0u;
            for (int i = 0; i < 8; ++i) s += bytes[row * 8 + i];
            return static_cast<double>(s);
        };
        int row = 0, column = 0;
        for (; row < 7 && at >= rowSum(row); ++row) at -= rowSum(row);
        const double y = std::min(at / rowSum(row), 0.9999);
        at = vx * rowSum(row);
        for (; column < 7 && at >= bytes[row * 8 + column]; ++column) at -= bytes[row * 8 + column];
        const double x = std::min(at / bytes[row * 8 + column], 0.9999);
        ux = (column + x) / 16.0;
        uy = (row + y) / 8.0;
        return 64.0 * bytes[row * 8 + column] / total;
    }
};

double Random(uint32_t& s) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s / 4294967296.0; }

class Cascades
{
public:
    Cascades(const Room& r, Mode m, int raysPerProbe, uint32_t start, bool corner) : room(&r), mode(m), frame(start), seed(start * 7919u + 1u)
    {
        // Around a border of the cells of every cascade, so probes share their parents.
        uint32_t s = 12345u;
        for (int z = 6; z < 10; ++z)
            for (int x = 0; x < 4; ++x)
                for (int i = 0; i < raysPerProbe; ++i)
                {
                    const double a = Random(s), b = Random(s);
                    Add({ (x + (corner ? 0 : 6) + a) * kSpacing, 0.001, (z + b) * kSpacing }, { 0.0, 1.0, 0.0 });
                    if (corner && x < 2)
                        Add({ 0.001, (x + a) * kSpacing, (z + b) * kSpacing }, { 1.0, 0.0, 0.0 });
                }
        for (int c = 0; c + 1 < kCascades; ++c)   // RC_GATHER
        {
            std::map<int, uint32_t> prefix;
            for (Probe& p : probes[c])
            {
                p.prefix = prefix[p.parent];
                prefix[p.parent] += p.rays;
            }
        }
    }
    void Set(const Room& r) { room = &r; }
    size_t Count() const { return probes[0].size(); }

    void Step()
    {
        constexpr double decay = 0.846;   // 60 Hz, 0.1 s
        for (auto& cascade : probes)
            for (Probe& p : cascade)
            {
                p.aimed *= decay;
                p.aimedCount *= decay;
                for (Bin& b : p.bins) { b.light *= decay; b.passed *= decay; b.rays *= decay; }
            }
        std::vector<uint32_t> index(Count());
        for (size_t i = 0; i < Count(); ++i)
            for (int c = 0, s = static_cast<int>(i); c + 1 < kCascades; ++c)
            {
                index[i] += probes[c][s].prefix;
                s = probes[c][s].parent;
            }
        for (size_t i = 0; i < texels.size(); ++i)
        {
            const Texel& t = texels[i];
            Probe& own = probes[0][t.probe];
            const double turn = i * 0.7548776662 + frame * 0.61803399;   // stands for the pattern over the image
            if (own.guide.total > 0u && (turn - std::floor(turn)) * own.rays >= std::max(own.rays / mode.divisor, 32.0))
            {
                Aim(own, t, t.p + t.n * 0.005);
                continue;
            }
            const uint32_t ray = index[t.probe]++ + 40000000u + frame * 482476385u;   // RcRayUv
            double ux = ((ray * 3242174889u) >> 8u) / 16777216.0, uy = ((ray * 2447445414u) >> 8u) / 16777216.0;
            const double ratio = own.guide.total > 0u ? own.guide.Warp(ux, uy) : 1.0;
            const double weight = mode.weights == Weights::NoRayWeight ? 1.0 : 1.0 / ratio;
            Vec d = Direction(ux, uy);
            if (Dot(d, t.n) < 0.0)   // RcFoldRay
            {
                d = d * -1.0;
                ux = ux < 0.5 ? ux + 0.5 : ux - 0.5;
                uy = 1.0 - uy;
            }
            const Vec o = t.p + t.n * 0.005;
            int patch;
            double distance;
            double light = Trace(*room, o, d, patch, distance);
            if (patch >= 0 && patch == room->lamp)
            {
                const double q = RayDensity(ratio);
                light *= q / (q + AimedDensity(d, distance));
            }
            int slot = t.probe;
            for (int c = 0; c < kCascades; ++c)
            {
                const int sx = 16 << c, sy = 8 << c;
                Bin& b = probes[c][slot].bins[std::min(static_cast<int>(uy * sy), sy - 1) * sx + std::min(static_cast<int>(ux * sx), sx - 1)];
                b.rays += weight;
                if (c == kCascades - 1 || distance / kSpacing <= 3.4641 * (1 << (2 * c)))
                {
                    b.light += weight * light;
                    break;
                }
                b.passed += weight;
                slot = probes[c][slot].parent;
            }
            Aim(own, t, o);
        }
        ++frame;
        Merge();
        if (mode.guided)
            for (size_t p = 0; p < Count(); ++p)
                Learn(p);
    }

    double Irradiance(size_t p) const   // of the mean normal of the probe
    {
        const Probe& probe = probes[0][p];
        const Vec n = probe.normal * (1.0 / std::sqrt(Dot(probe.normal, probe.normal)));
        double sum = 0.0, known = 0.0;
        for (int i = 0; i < 128; ++i)
        {
            const double c = std::max(Dot(n, Direction((i % 16 + 0.5) / 16.0, (i / 16 + 0.5) / 8.0)), 0.0);
            if (probe.merged[i] >= 0.0) { sum += probe.merged[i] * c; known += c; }
        }
        return kPi * sum / std::max(known, 1e-9) + probe.aimed / std::max(probe.aimedCount, 1e-9);
    }

private:
    struct Bin { double light = 0.0, passed = 0.0, rays = 0.0; };
    struct Probe
    {
        std::array<int, 3> cell{};
        std::vector<Bin> bins;
        std::vector<double> merged;   // < 0: RC_NONE
        Vec normal{ 0.0, 0.0, 0.0 };
        uint32_t rays = 0u, prefix = 0u;
        int parent = -1;
        double aimed = 0.0, aimedCount = 0.0;
        Guide guide;
    };
    struct Texel { Vec p, n; int probe; };

    void Add(Vec p, Vec n)
    {
        const int g[3] = { static_cast<int>(p.x / kSpacing), static_cast<int>(p.y / kSpacing), static_cast<int>(p.z / kSpacing) };
        int child = -1, leaf = -1;
        for (int c = 0; c < kCascades; ++c)
        {
            const std::array<int, 3> cell{ g[0] >> c, g[1] >> c, g[2] >> c };
            const auto [it, added] = slots[c].try_emplace(cell, static_cast<int>(probes[c].size()));
            if (added)
            {
                Probe probe;
                probe.cell = cell;
                probe.bins.resize(size_t(128) << (2 * c));
                probe.merged.assign(probe.bins.size(), -1.0);
                probes[c].push_back(std::move(probe));
            }
            Probe& probe = probes[c][it->second];
            probe.normal = probe.normal + n;
            ++probe.rays;
            if (c == 0) leaf = it->second;
            else probes[c - 1][child].parent = it->second;
            child = it->second;
        }
        texels.push_back({ p, n, leaf });
    }

    // The density in the weights between rays and aimed samples. The shader takes that of
    // an even ray; ActualMis what the ray had.
    double RayDensity(double ratio) const { return mode.weights == Weights::ActualMis ? kHemisphere * ratio : kHemisphere; }
    double AimedDensity(Vec d, double distance) const
    {
        const Patch& l = room->patches[room->lamp];
        return distance * distance / ((l.u1 - l.u0) * (l.v1 - l.v0) * std::max(std::abs(At(d, l.axis)), 1e-6));
    }
    void Aim(Probe& own, const Texel& t, Vec o)
    {
        own.aimedCount += 1.0;
        if (room->lamp < 0)
            return;
        const Patch& l = room->patches[room->lamp];
        double p[3];
        p[l.axis] = l.at;
        p[(l.axis + 1) % 3] = l.u0 + (l.u1 - l.u0) * Random(seed);
        p[(l.axis + 2) % 3] = l.v0 + (l.v1 - l.v0) * Random(seed);
        Vec d = Vec{ p[0], p[1], p[2] } + o * -1.0;
        const double length = std::sqrt(Dot(d, d));
        d = d * (1.0 / length);
        int patch;
        double distance;
        if (Dot(d, t.n) <= 0.0)
            return;
        const double light = Trace(*room, o, d, patch, distance);
        if (patch != room->lamp)
            return;
        const double turn = std::atan2(d.z, d.x) / (2.0 * kPi) + 1.0;
        const double ratio = own.guide.Ratio(turn - std::floor(turn), std::clamp(d.y * 0.5 + 0.5, 0.0, 1.0));
        own.aimed += light * Dot(d, t.n) / (AimedDensity(d, distance) + RayDensity(ratio));
    }

    void Merge()   // RC_MERGE and RC_REDUCE
    {
        for (int c = kCascades; c-- > 0;)
            for (Probe& p : probes[c])
            {
                const Probe* parents[8] = {};
                double share[8] = {};
                for (int k = 0; k < 8 && c + 1 < kCascades; ++k)
                {
                    std::array<int, 3> cell{};
                    share[k] = 1.0;
                    for (int a = 0; a < 3; ++a)
                    {
                        const int base = (p.cell[a] - 1) >> 1, corner = (k >> a) & 1;
                        const double f = (p.cell[a] - base * 2) * 0.5 - 0.25;
                        cell[a] = base + corner;
                        share[k] *= corner ? f : 1.0 - f;
                    }
                    const auto it = slots[c + 1].find(cell);
                    parents[k] = it != slots[c + 1].end() ? &probes[c + 1][it->second] : nullptr;
                }
                const int sx = 16 << c;
                for (size_t i = 0; i < p.bins.size(); ++i)
                {
                    const Bin& b = p.bins[i];
                    p.merged[i] = -1.0;
                    if (b.rays < 1e-3)
                        continue;
                    const double light = b.light / b.rays, passed = b.passed / b.rays;
                    double sum = 0.0, known = 0.0;
                    if (passed > 1e-3)
                        for (int k = 0; k < 8; ++k)
                            for (int j = 0; j < 4 && parents[k]; ++j)
                            {
                                const size_t at = (i / sx * 2 + (j >> 1)) * sx * 2 + i % sx * 2 + (j & 1);
                                if (parents[k]->merged[at] < 0.0) continue;
                                sum += parents[k]->merged[at] * share[k];
                                known += share[k];
                            }
                    if (known > 1e-4) p.merged[i] = light + passed * sum / known;
                    else if (passed < 0.95) p.merged[i] = light / (1.0 - passed);
                }
            }
    }

    void Learn(size_t slot)   // RcPairLight, RcWriteRayGuide
    {
        Probe& p = probes[0][slot];
        const Vec n = p.normal * (1.0 / p.rays);
        std::array<double, 64> light;
        double sum = 0.0, known = 0.0;
        for (int i = 0; i < 64; ++i)
        {
            light[i] = -1.0;
            for (int side = 0; side < 2; ++side)
            {
                const int x = i % 8 + side * 8, y = side ? 7 - i / 8 : i / 8;
                if (p.merged[y * 16 + x] >= 0.0)
                    light[i] = std::max(light[i], 0.0) + p.merged[y * 16 + x] *
                               (std::clamp(Dot(n, Direction((x + 0.5) / 16.0, (y + 0.5) / 8.0)), 0.0, 1.0) + 0.1);
            }
            if (light[i] >= 0.0) { sum += light[i]; known += 1.0; }
        }
        p.guide.total = 0u;
        const double mean = known > 0.0 ? sum / known : 0.0;
        const double largest = *std::max_element(light.begin(), light.end());
        const auto rays = [&](double l) { return std::min(0.5 + 0.5 * l / mean, 16.0); };
        for (int i = 0; i < 64; ++i)
        {
            p.guide.bytes[i] = sum > 1e-8 ? static_cast<uint32_t>(std::max(std::round(255.0 * rays(light[i] >= 0.0 ? light[i] : mean) / rays(largest)), 1.0)) : 1u;
            p.guide.total += p.guide.bytes[i];
        }
    }

    const Room* room;
    Mode mode;
    uint32_t frame, seed;
    std::vector<Probe> probes[kCascades];
    std::map<std::array<int, 3>, int> slots[kCascades];
    std::vector<Texel> texels;
};

struct Result
{
    std::vector<double> mean;
    double average = 0.0, noise = 0.0;   // noise: over the frames, relative to the average
};
Result Summarize(const std::vector<double>& sum, const std::vector<double>& squares, double count)
{
    Result r;
    double variance = 0.0;
    for (size_t p = 0; p < sum.size(); ++p)
    {
        r.mean.push_back(sum[p] / count);
        r.average += r.mean[p] / static_cast<double>(sum.size());
        variance += std::max(squares[p] / count - r.mean[p] * r.mean[p], 0.0) / static_cast<double>(sum.size());
    }
    r.noise = std::sqrt(variance) / r.average;
    return r;
}
// One resting scene, frame by frame.
Result Rest(const Room& room, Mode mode, bool corner = false, int rays = 48, int frames = 500)
{
    Cascades c(room, mode, rays, 1u, corner);
    std::vector<double> sum(c.Count()), squares(c.Count());
    for (int f = -40; f < frames; ++f)
    {
        c.Step();
        for (size_t p = 0; p < c.Count() && f >= 0; ++p)
        {
            const double e = c.Irradiance(p);
            sum[p] += e;
            squares[p] += e * e;
        }
    }
    return Summarize(sum, squares, frames);
}
// `after` frames after the light changed, over many runs.
std::vector<Result> Change(const Room& before, const Room& room, Mode mode, const std::vector<int>& after)
{
    constexpr int kRuns = 40;
    std::vector<std::vector<double>> sum(after.size()), squares(after.size());
    for (int run = 0; run < kRuns; ++run)
    {
        Cascades c(before, mode, 48, 1u + 977u * run, false);
        for (int f = 0; f < 20; ++f) c.Step();
        c.Set(room);
        int frame = 0;
        for (size_t k = 0; k < after.size(); ++k)
        {
            for (; frame < after[k]; ++frame) c.Step();
            sum[k].resize(c.Count());
            squares[k].resize(c.Count());
            for (size_t p = 0; p < c.Count(); ++p)
            {
                const double e = c.Irradiance(p);
                sum[k][p] += e;
                squares[k][p] += e * e;
            }
        }
    }
    std::vector<Result> r;
    for (size_t k = 0; k < after.size(); ++k) r.push_back(Summarize(sum[k], squares[k], kRuns));
    return r;
}
// The largest difference of a probe, relative.
double Largest(const Result& a, const Result& b)
{
    double most = 0.0;
    for (size_t p = 0; p < a.mean.size(); ++p) most = std::max(most, std::abs(a.mean[p] / b.mean[p] - 1.0));
    return most;
}

const Patch kWindow{ 0, 9.7, 1.0, 2.5, 3.0, 5.0, 20.0 };
const Patch kSun{ 2, 9.3, 1.0, 1.6, 0.2, 0.8, 40.0 };
const Patch kCeiling{ 1, 3.9, 0.0, 9.3, 0.0, 9.7, 4.0 };

} // namespace

void TestAdaptiveHemisphereRest(test::TestContext& ctx)
{
    struct Case { const char* name; Room room; bool corner; double most; };
    const Case cases[] = {
        { "window", { { kWindow } }, false, 0.8 },
        { "sun spot", { { kSun } }, false, 0.8 },
        { "window, floor and wall", { { kWindow } }, true, 0.8 },
        { "even light", { {}, -1, 1.0 }, false, 1.15 },
        { "bright even ceiling, sun spot", { { kCeiling, kSun } }, false, 1.25 },
    };
    for (const Case& c : cases)
    {
        const Result even = Rest(c.room, {}, c.corner), guided = Rest(c.room, { true }, c.corner);
        std::printf("  # %s: light %+.2f %%, noise %.2f %% -> %.2f %%\n", c.name,
                    100.0 * (guided.average / even.average - 1.0), 100.0 * even.noise, 100.0 * guided.noise);
        CHECK(ctx, std::abs(guided.average / even.average - 1.0) < 0.015);
        CHECK(ctx, guided.noise < c.most * even.noise + 1e-4);   // even light has no noise at all
    }
}

// A half and a quarter of the rays against all of them, even.
void TestAdaptiveHemisphereFewerRays(test::TestContext& ctx)
{
    struct Case { const char* name; Room room; bool corner; };
    const Case cases[] = {
        { "window", { { kWindow } }, false }, { "sun spot", { { kSun } }, false },
        { "window, floor and wall", { { kWindow } }, true },
        { "bright spot close to the floor", { { { 1, 0.5, 1.9, 2.3, 1.9, 2.3, 10.0 } } }, false },
        { "window as a listed lamp", { { kWindow }, 0 }, false },
    };
    for (const Case& c : cases)
    {
        const Result even = Rest(c.room, {}, c.corner, 192, 250);
        const Result half = Rest(c.room, { true, Weights::Shader, 2.0 }, c.corner, 192, 250);
        const Result quarter = Rest(c.room, { true, Weights::Shader, 4.0 }, c.corner, 192, 250);
        std::printf("  # %s: noise %.2f %%, half %.2f %% (light %+.2f %%), a quarter %.2f %% (light %+.2f %%)\n", c.name, 100.0 * even.noise,
                    100.0 * half.noise, 100.0 * (half.average / even.average - 1.0),
                    100.0 * quarter.noise, 100.0 * (quarter.average / even.average - 1.0));
        CHECK(ctx, std::abs(half.average / even.average - 1.0) < 0.02);
        CHECK(ctx, std::abs(quarter.average / even.average - 1.0) < 0.02);
    }
}

void TestAdaptiveHemisphereWeights(test::TestContext& ctx)
{
    // A screen hides the light from half of the probes, so their guides differ and
    // they share the bins of the coarser cascades.
    const Patch screen{ 0, 2.55, 0.0, 3.9, 0.0, 2.0, 0.0 };
    Room sun{ { { 0, 3.4, 0.3, 1.0, 1.7, 2.3, 20.0 }, screen } };
    const Result even = Rest(sun, {}), guided = Rest(sun, { true }), bare = Rest(sun, { true, Weights::NoRayWeight });
    std::printf("  # weights: light %+.2f %%, without them %+.2f %% (worst probe %.1f %% / %.1f %%)\n",
                100.0 * (guided.average / even.average - 1.0), 100.0 * (bare.average / even.average - 1.0),
                100.0 * Largest(guided, even), 100.0 * Largest(bare, even));
    CHECK(ctx, std::abs(guided.average / even.average - 1.0) < 0.015);
    CHECK(ctx, 2.0 * Largest(guided, even) < Largest(bare, even));

    // The same light as a listed lamp: rays and aimed samples share it. Their weights take
    // the density of an even ray. With the actual one they no longer add up to one where
    // probes with different guides share a bin.
    sun.lamp = 0;
    const Result lamp = Rest(sun, {}), lampGuided = Rest(sun, { true }), actual = Rest(sun, { true, Weights::ActualMis });
    std::printf("  # lamp: even rays %+.2f %%, guided %+.2f %%, guided with the actual density in the weights %+.2f %%; noise %.2f %% -> %.2f %% / %.2f %%\n",
                100.0 * (lamp.average / even.average - 1.0), 100.0 * (lampGuided.average / even.average - 1.0),
                100.0 * (actual.average / even.average - 1.0), 100.0 * lamp.noise, 100.0 * lampGuided.noise, 100.0 * actual.noise);
    std::printf("  # lamp: worst probe against even rays %.1f %%, with the actual density %.1f %%\n",
                100.0 * Largest(lampGuided, lamp), 100.0 * Largest(actual, lamp));
    CHECK(ctx, std::abs(lampGuided.average / lamp.average - 1.0) < 0.015);
    CHECK(ctx, 2.0 * Largest(lampGuided, lamp) < Largest(actual, lamp));
    CHECK(ctx, lampGuided.noise < 1.1 * lamp.noise);
}

void TestAdaptiveHemisphereNewLight(test::TestContext& ctx)
{
    const std::vector<int> frames{ 1, 2, 3, 4, 8, 20 };
    const Room window{ { kWindow } }, both{ { kWindow, kSun } };
    for (const bool on : { true, false })
    {
        const Room& before = on ? window : both;
        const Room& now = on ? both : window;
        const auto even = Change(before, now, {}, frames), guided = Change(before, now, { true }, frames);
        for (size_t k = 0; k < frames.size(); ++k)
        {
            std::printf("  # sun spot %s, frame %d: light %.3f / %.3f, noise %.2f %% -> %.2f %%\n", on ? "on" : "off", frames[k],
                        even[k].average, guided[k].average, 100.0 * even[k].noise, 100.0 * guided[k].noise);
            CHECK(ctx, std::abs(guided[k].average / even[k].average - 1.0) < 0.03);
            CHECK(ctx, guided[k].noise < 1.4 * even[k].noise);
        }
    }
}
