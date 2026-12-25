#include "assets/BuiltinMeshes.hpp"

#include "assets/MeshTangents.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace engine::assets {
namespace {

constexpr uint32_t kSlices = 48u;
constexpr float kRadius = 0.5f;

uint32_t AddVertex(SubMeshData& mesh, const math::Vec3& position, const math::Vec3& normal, float u, float v)
{
    const uint32_t index = static_cast<uint32_t>(mesh.positions.size() / 3u);
    const math::Vec3 n = normal.Normalized();
    mesh.positions.insert(mesh.positions.end(), {position.x, position.y, position.z});
    mesh.normals.insert(mesh.normals.end(), {n.x, n.y, n.z});
    mesh.uvs.insert(mesh.uvs.end(), {u, v});
    return index;
}

// Flat grid; u runs along 'right' and v against 'up', as an image seen from the front.
void AddRectangle(SubMeshData& mesh, const math::Vec3& middle, const math::Vec3& right, const math::Vec3& up, uint32_t cells)
{
    const uint32_t first = static_cast<uint32_t>(mesh.positions.size() / 3u);
    const math::Vec3 normal = math::Vec3::Cross(right, up);
    for (uint32_t y = 0u; y <= cells; ++y)
        for (uint32_t x = 0u; x <= cells; ++x)
        {
            const float u = float(x) / float(cells), v = float(y) / float(cells);
            AddVertex(mesh, middle + right * (u - 0.5f) + up * (0.5f - v), normal, u, v);
        }
    for (uint32_t y = 0u; y < cells; ++y)
        for (uint32_t x = 0u; x < cells; ++x)
        {
            const uint32_t a = first + y * (cells + 1u) + x, b = a + cells + 1u;
            mesh.indices.insert(mesh.indices.end(), {a, b, b + 1u, a, b + 1u, a + 1u});
        }
}

// Points of an outline from top to bottom, turned around the Y axis.
struct OutlinePoint { float radius, y, normalOut, normalY, v; };

void AddTurned(SubMeshData& mesh, const std::vector<OutlinePoint>& outline)
{
    const uint32_t first = static_cast<uint32_t>(mesh.positions.size() / 3u);
    for (const OutlinePoint& point : outline)
        for (uint32_t x = 0u; x <= kSlices; ++x)
        {
            // The last column lies exactly on the first one: no gap at the seam.
            // At a tip each triangle has a point of its own, in the middle of its side.
            const float shift = point.radius == 0.f ? 0.5f : 0.f;
            const float u = std::min((float(x) + shift) / float(kSlices), 1.f);
            const float angle = (x == kSlices && shift == 0.f ? 0.f : u) * math::TWO_PI;
            const float s = std::sin(angle), c = std::cos(angle);
            AddVertex(mesh, {s * point.radius, point.y, c * point.radius}, {s * point.normalOut, point.normalY, c * point.normalOut}, u, point.v);
        }
    for (size_t row = 0u; row + 1u < outline.size(); ++row)
        for (uint32_t x = 0u; x < kSlices; ++x)
        {
            const uint32_t a = first + static_cast<uint32_t>(row) * (kSlices + 1u) + x, b = a + kSlices + 1u;
            if (outline[row + 1u].radius > 0.f)
                mesh.indices.insert(mesh.indices.end(), {a, b, b + 1u});
            else if (outline[row].radius > 0.f)
                mesh.indices.insert(mesh.indices.end(), {a, b, a + 1u});
            if (outline[row].radius > 0.f && outline[row + 1u].radius > 0.f)
                mesh.indices.insert(mesh.indices.end(), {a, b + 1u, a + 1u});
        }
}

void AddDisc(SubMeshData& mesh, float y, bool up)
{
    const math::Vec3 normal{0.f, up ? 1.f : -1.f, 0.f};
    const float side = up ? 1.f : -1.f;
    const uint32_t middle = AddVertex(mesh, {0.f, y, 0.f}, normal, 0.5f, 0.5f);
    for (uint32_t x = 0u; x < kSlices; ++x)
    {
        const float angle = float(x) / float(kSlices) * math::TWO_PI;
        const float s = std::sin(angle), c = std::cos(angle);
        AddVertex(mesh, {s * kRadius, y, c * kRadius}, normal, 0.5f + 0.5f * s, 0.5f + 0.5f * side * c);
    }
    for (uint32_t x = 0u; x < kSlices; ++x)
    {
        const uint32_t a = middle + 1u + x, b = middle + 1u + (x + 1u) % kSlices;
        if (up)
            mesh.indices.insert(mesh.indices.end(), {middle, a, b});
        else
            mesh.indices.insert(mesh.indices.end(), {middle, b, a});
    }
}

// Ball whose halves are moved apart; straight 0 = sphere.
std::vector<OutlinePoint> RoundOutline(uint32_t stacksPerHalf, float straight)
{
    const float length = math::PI * kRadius + straight;
    std::vector<OutlinePoint> outline;
    for (uint32_t half = 0u; half < 2u; ++half)
        for (uint32_t i = 0u; i <= stacksPerHalf; ++i)
        {
            if (half == 1u && i == 0u && straight == 0.f)
                continue;   // the same ring
            const float quarter = float(i) / float(stacksPerHalf) * 0.5f;
            const float turn = half == 0u ? quarter : 0.5f + quarter;   // 0 = top, 1 = bottom
            const bool tip = turn == 0.f || turn == 1.f;
            const float out = tip ? 0.f : std::sin(turn * math::PI), y = std::cos(turn * math::PI);
            outline.push_back({out * kRadius, y * kRadius + (half == 0u ? 0.5f : -0.5f) * straight, out, y,
                               (turn * math::PI * kRadius + (half == 0u ? 0.f : straight)) / length});
        }
    return outline;
}

} // namespace

const char* BuiltinMeshName(BuiltinMesh mesh) noexcept
{
    switch (mesh)
    {
    case BuiltinMesh::Sphere:   return "Sphere";
    case BuiltinMesh::Cylinder: return "Cylinder";
    case BuiltinMesh::Capsule:  return "Capsule";
    case BuiltinMesh::Cone:     return "Cone";
    case BuiltinMesh::Plane:    return "Plane";
    case BuiltinMesh::Quad:     return "Quad";
    default:                    return "Cube";
    }
}

std::string BuiltinMeshPath(BuiltinMesh mesh)
{
    std::string path(kBuiltinMeshPrefix);
    for (const char* c = BuiltinMeshName(mesh); *c; ++c)
        path.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*c))));
    return path;
}

SubMeshData MakeBuiltinMesh(BuiltinMesh shape)
{
    SubMeshData mesh;
    switch (shape)
    {
    case BuiltinMesh::Cube:
        for (const auto& [right, up] : {std::pair{math::Vec3{1.f, 0.f, 0.f}, math::Vec3{0.f, 1.f, 0.f}},     // front (+Z)
                                        std::pair{math::Vec3{-1.f, 0.f, 0.f}, math::Vec3{0.f, 1.f, 0.f}},    // back
                                        std::pair{math::Vec3{0.f, 0.f, -1.f}, math::Vec3{0.f, 1.f, 0.f}},    // right (+X)
                                        std::pair{math::Vec3{0.f, 0.f, 1.f}, math::Vec3{0.f, 1.f, 0.f}},     // left
                                        std::pair{math::Vec3{1.f, 0.f, 0.f}, math::Vec3{0.f, 0.f, -1.f}},    // top
                                        std::pair{math::Vec3{1.f, 0.f, 0.f}, math::Vec3{0.f, 0.f, 1.f}}})    // bottom
            AddRectangle(mesh, math::Vec3::Cross(right, up) * 0.5f, right, up, 1u);
        break;
    case BuiltinMesh::Sphere:
        AddTurned(mesh, RoundOutline(16u, 0.f));
        break;
    case BuiltinMesh::Capsule:
        AddTurned(mesh, RoundOutline(12u, 1.f));
        break;
    case BuiltinMesh::Cylinder:
        AddTurned(mesh, {{kRadius, 1.f, 1.f, 0.f, 0.f}, {kRadius, -1.f, 1.f, 0.f, 1.f}});
        AddDisc(mesh, 1.f, true);
        AddDisc(mesh, -1.f, false);
        break;
    case BuiltinMesh::Cone:
        AddTurned(mesh, {{0.f, 1.f, 2.f, kRadius, 0.f}, {kRadius, -1.f, 2.f, kRadius, 1.f}});
        AddDisc(mesh, -1.f, false);
        break;
    case BuiltinMesh::Plane:
        AddRectangle(mesh, {}, {10.f, 0.f, 0.f}, {0.f, 0.f, -10.f}, 10u);
        break;
    case BuiltinMesh::Quad:
        AddRectangle(mesh, {}, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, 1u);
        break;
    }
    EnsureTangents(mesh);
    return mesh;
}

bool MakeBuiltinMesh(std::string_view path, MeshAsset& out)
{
    const auto shape = std::find_if(kBuiltinMeshes.begin(), kBuiltinMeshes.end(),
                                    [&](BuiltinMesh mesh) { return BuiltinMeshPath(mesh) == path; });
    if (shape == kBuiltinMeshes.end())
        return false;
    out.debugName = BuiltinMeshName(*shape);
    out.submeshes.clear();
    out.submeshes.push_back(MakeBuiltinMesh(*shape));
    out.state = AssetState::Loaded;
    out.gpuStatus.dirty = true;
    out.gpuStatus.uploaded = false;
    return true;
}

} // namespace engine::assets
