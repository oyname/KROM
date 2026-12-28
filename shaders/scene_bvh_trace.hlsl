// =============================================================================
// KROM Engine - shaders/scene_bvh_trace.hlsl
// Ray traversal of the scene BVH.
//
// HLSL port of collision::WideBvhTraceClosest / WideBvhTraceAny / WideBvhTraceReaches
// (src/collision/WideBvh.cpp); keep both in step. Data layout:
// include/collision/WideBvh.hpp, MeshBvh.hpp, SceneBvh.hpp (WideTlasNodes(),
// WideBlasNodes(), WideInstances()).
//
//   t0 / binding 64  gTlasNodes      wide TLAS, leaf slots hold one instance
//   t1 / binding 65  gBlasNodes      all wide BLAS nodes, packed; child index local
//   t2 / binding 66  gBlasTriangles  all BLAS triangles, packed; leaf index local
//   t3 / binding 67  gInstances      instance table
//   (with KROM_SCENE_BVH_HIGH_SLOTS: t24..t27 / bindings 88..91, for shaders
//   of material passes, whose t0..t23 are textures)
//   t28 / binding 44  gBvhOpacity    opacity layers of the alpha-tested materials
//   t29 / binding 93  gBvhAlphaUvs   texture coordinates of their triangles
//
// Hits an alpha-tested material cuts away do not count (BvhAlphaHit; the same
// in collision::BvhAlphaHit). KROM_SCENE_BVH_NO_ALPHA_TEST leaves the test and
// its two resources out: every hit counts.
//
// One fixed stack and one traversal loop for both levels. A BLAS uses the
// entries above the TLAS entries. Nearest child first; leaf slots go on the
// stack as references so they keep that order. The build bounds the tree depth
// so the stack cannot overflow (collision/WideBvh.hpp, depth bound); the
// overflow rule (skip the farthest, count it in TraceStats.overflows) is only a
// guard.
// =============================================================================
#ifndef KROM_SCENE_BVH_TRACE_HLSL
#define KROM_SCENE_BVH_TRACE_HLSL

#include "krom_platform.hlsl"

#ifdef KROM_EXPERIMENT_RAY_OFFSET
// Project an FP32 rounding allowance onto the oriented geometric normal.
// A large tangential world coordinate alone must not lift a ray through a
// thin floor. Near zero use a fixed floor (about 15 micrometres at 1 m/unit).
float KromRayLift(float3 p, float3 n)
{
    const float relativeError = 4.0f / 8388608.0f;
    return max(1.0f / 65536.0f, relativeError * dot(abs(p), abs(n)));
}

float3 KromOffsetRayOrigin(float3 p, float3 n)
{
    return p + n * KromRayLift(p, n);
}
#endif

// collision::kBvh4TraversalStackSize.
#ifndef KROM_BVH4_STACK_SIZE
#define KROM_BVH4_STACK_SIZE 64
#endif

// collision::Bvh4Node: the boxes of four children as structure of arrays.
// count 0 = inner (child = node index, local to its tree), count > 0 = leaf
// (child = first triangle, or the instance in the TLAS), child
// BVH4_EMPTY_CHILD = unused slot.
struct Bvh4Node
{
    float4 minX;
    float4 minY;
    float4 minZ;
    float4 maxX;
    float4 maxY;
    float4 maxZ;
    uint4  child;
    uint4  count;
};

static const uint BVH4_EMPTY_CHILD = 0xFFFFFFFFu;
static const uint BVH4_LEAF_REF = 0x80000000u;

// Union of the used child boxes (the bounds of the node's subtree).
void Bvh4NodeBounds(Bvh4Node n, out float3 bmin, out float3 bmax)
{
    bmin = float3(1e30f, 1e30f, 1e30f);
    bmax = float3(-1e30f, -1e30f, -1e30f);
    [unroll] for (uint i = 0u; i < 4u; ++i)
        if (n.child[i] != BVH4_EMPTY_CHILD)
        {
            bmin = min(bmin, float3(n.minX[i], n.minY[i], n.minZ[i]));
            bmax = max(bmax, float3(n.maxX[i], n.maxY[i], n.maxZ[i]));
        }
}

// Swaps entries A and B of KEY / VAL when KEY.A < KEY.B (descending order).
#define BVH4_SWAP_DESC(KEY, VAL, A, B)                                                \
    if (KEY.A < KEY.B)                                                                \
    {                                                                                 \
        const float bvhKey = KEY.A; KEY.A = KEY.B; KEY.B = bvhKey;                     \
        const uint bvhVal = VAL.A; VAL.A = VAL.B; VAL.B = bvhVal;                      \
    }

struct BvhTriangle
{
    float3 v0;
    uint   primitive;   // triangle index in the source index buffer
    float3 v1;
    uint   pad1;
    float3 v2;
    uint   pad2;
};

struct BvhInstance
{
    float4 worldToObject[3];   // rows of the 3x4 affine matrix
    float4 objectToWorld[3];
    uint   blasNodeOffset;
    uint   blasTriangleOffset;
    uint   materialId;
    uint   flags;           // BVH_*, alpha mode (bits 4..5), shadow only (6), opacity layer (bits 8..23)
    uint   alphaUvBase;     // + triangle index within the BLAS = entry of gBvhAlphaUvs
    float  alphaThreshold;
    float  alphaUvOffsetU;
    uint   entity;
    float2 alphaUvScale;
    float  alphaUvOffsetV;
    uint   submesh;
};

struct BvhTriangleUv
{
    float2 uv0;
    float2 uv1;
    float2 uv2;
};

#ifdef KROM_SCENE_BVH_HIGH_SLOTS
// Material passes (t0..t23 hold textures): BufSRVSlots::SceneBvhTlasNodes..
KROM_BUFFER_SRV(StructuredBuffer<Bvh4Node>,    gTlasNodes,     24);
KROM_BUFFER_SRV(StructuredBuffer<Bvh4Node>,    gBlasNodes,     25);
KROM_BUFFER_SRV(StructuredBuffer<BvhTriangle>, gBlasTriangles, 26);
KROM_BUFFER_SRV(StructuredBuffer<BvhInstance>, gInstances,     27);
#else
KROM_BUFFER_SRV(StructuredBuffer<Bvh4Node>,    gTlasNodes,     0);
KROM_BUFFER_SRV(StructuredBuffer<Bvh4Node>,    gBlasNodes,     1);
KROM_BUFFER_SRV(StructuredBuffer<BvhTriangle>, gBlasTriangles, 2);
KROM_BUFFER_SRV(StructuredBuffer<BvhInstance>, gInstances,     3);
#endif
#ifndef KROM_SCENE_BVH_NO_ALPHA_TEST
KROM_TEXTURE_SRV(Texture2DArray<float>,          gBvhOpacity,  28);
KROM_BUFFER_SRV(StructuredBuffer<BvhTriangleUv>, gBvhAlphaUvs, 29);
#endif

struct TraceHit
{
    float  t;
    float  u;          // barycentric weight of v1
    float  v;          // barycentric weight of v2
    uint   instance;   // index into gInstances
    uint   triangleIndex;   // packed index into gBlasTriangles
    float3 normalWS;   // geometric normal, world, along the winding
};

struct TraceStats
{
    uint nodesVisited;
    uint maxStack;
    uint overflows;
};

TraceStats TraceStatsZero()
{
    TraceStats s;
    s.nodesVisited = 0u;
    s.maxStack = 0u;
    s.overflows = 0u;
    return s;
}

// Matches BvhSafeInverse: 1e30 instead of inf, so 0 * inv never gives NaN.
float3 BvhSafeInverse(float3 d)
{
    return float3(d.x != 0.0f ? 1.0f / d.x : 1e30f,
                  d.y != 0.0f ? 1.0f / d.y : 1e30f,
                  d.z != 0.0f ? 1.0f / d.z : 1e30f);
}

bool BvhRayBox(float3 bmin, float3 bmax, float3 origin, float3 invDir, float tMin, float tMax, out float tNear)
{
    const float3 tA = (bmin - origin) * invDir;
    const float3 tB = (bmax - origin) * invDir;
    const float3 lo = min(tA, tB);
    const float3 hi = max(tA, tB);
    const float t0 = max(max(lo.x, lo.y), max(lo.z, tMin));
    const float t1 = min(min(hi.x, hi.y), min(hi.z, tMax));
    tNear = t0;
    return t0 <= t1;
}

/// Set around an occlusion ray towards a local light: triangles whose front
// faces the ray origin do not count. A closed mesh between the surface and the
// light still occludes with the face the ray leaves through; a closed mesh
// around the light (a lamp inside its housing) does not, as in the shadow maps,
// which the light renders without the faces turned away from it.
static bool gBvhIgnoreFrontFaces = false;

// Set around a ray that asks for the geometry alone (is there a wall between
// two points?): holes of alpha-tested materials do not count as open.
static bool gBvhIgnoreAlpha = false;

// Möller-Trumbore, both faces (see gBvhIgnoreFrontFaces).
bool BvhRayTriangle(BvhTriangle tri, float3 origin, float3 direction, float tMin, float tMax,
                    bool ignoreFront, out float t, out float u, out float v)
{
    t = 0.0f; u = 0.0f; v = 0.0f;
    const float3 e1 = tri.v1 - tri.v0;
    const float3 e2 = tri.v2 - tri.v0;
    const float3 p = cross(direction, e2);
    const float det = dot(e1, p);
    if (det > -1e-12f && det < 1e-12f)
        return false;
    if (ignoreFront && det > 0.0f)
        return false;
    const float invDet = 1.0f / det;
    const float3 s = origin - tri.v0;
    u = dot(s, p) * invDet;
    if (u < 0.0f || u > 1.0f)
        return false;
    const float3 q = cross(s, e1);
    v = dot(direction, q) * invDet;
    if (v < 0.0f || u + v > 1.0f)
        return false;
    t = dot(e2, q) * invDet;
    return t >= tMin && t <= tMax;
}

// collision::SceneBvhAlphaMode, GpuBvhInstance::flags >> 4.
static const uint BVH_ALPHA_OPAQUE = 0u;
static const uint BVH_ALPHA_MESH_UV = 1u;
static const uint BVH_ALPHA_BOX_UV = 2u;
static const uint BVH_ALPHA_INVISIBLE = 3u;

uint BvhAlphaMode(uint flags)
{
#ifdef KROM_SCENE_BVH_NO_ALPHA_TEST
    return BVH_ALPHA_OPAQUE;
#else
    return (flags >> 4u) & 3u;
#endif
}

#ifndef KROM_SCENE_BVH_NO_ALPHA_TEST
// Does the hit (u, v) on triangle localTriangle of an alpha-tested instance
// count? Bilinear and repeated, like the material's sampler; read with Load, so
// no pass has to bind a sampler for it.
bool BvhAlphaHit(BvhInstance inst, BvhTriangle tri, uint localTriangle, float3 localPosition, float u, float v)
{
    float2 uv;
    if (BvhAlphaMode(inst.flags) == BVH_ALPHA_MESH_UV)
    {
        const BvhTriangleUv t = gBvhAlphaUvs[inst.alphaUvBase + localTriangle];
        uv = (t.uv0 * (1.0f - u - v) + t.uv1 * u + t.uv2 * v) * inst.alphaUvScale +
             float2(inst.alphaUvOffsetU, inst.alphaUvOffsetV);
    }
    else
    {
        // Box projection (pbr_box_projection.hlsl): the axis from the plane of the triangle.
        const float3 k = float3(inst.alphaUvScale, inst.alphaUvOffsetU);   // object scale / tile size
        const float3 axis = abs(cross((tri.v1 - tri.v0) * k, (tri.v2 - tri.v0) * k));
        const float3 p = localPosition * k;
        uv = axis.y >= max(axis.x, axis.z) ? p.xz : (axis.x >= axis.z ? p.zy : p.xy);
    }
    uint width, height, layers;
    gBvhOpacity.GetDimensions(width, height, layers);
    const float2 texel = frac(uv) * float2(width, height) - 0.5f;
    const float2 f = frac(texel);
    const uint2 size = uint2(width, height);
    const uint2 p0 = uint2(int2(floor(texel)) + int2(size)) % size;
    const uint2 p1 = (p0 + 1u) % size;
    const int layer = int((inst.flags >> 8u) & 0xFFFFu);
    const float a00 = gBvhOpacity.Load(int4(p0.x, p0.y, layer, 0));
    const float a10 = gBvhOpacity.Load(int4(p1.x, p0.y, layer, 0));
    const float a01 = gBvhOpacity.Load(int4(p0.x, p1.y, layer, 0));
    const float a11 = gBvhOpacity.Load(int4(p1.x, p1.y, layer, 0));
    return lerp(lerp(a00, a10, f.x), lerp(a01, a11, f.x), f.y) >= inst.alphaThreshold;
}
#define BVH_ALPHA_TEST(INST, TRI, LOCAL, POSITION, U, V) BvhAlphaHit(INST, TRI, LOCAL, POSITION, U, V)
#else
#define BVH_ALPHA_TEST(INST, TRI, LOCAL, POSITION, U, V) true
#endif

float3 BvhRowsPoint(float4 r[3], float3 p)
{
    return float3(dot(r[0].xyz, p) + r[0].w, dot(r[1].xyz, p) + r[1].w, dot(r[2].xyz, p) + r[2].w);
}

float3 BvhRowsDirection(float4 r[3], float3 d)
{
    return float3(dot(r[0].xyz, d), dot(r[1].xyz, d), dot(r[2].xyz, d));
}

#ifdef KROM_OPT_BVH_ACCESS
// A BLAS of at most 11 wide levels has at most (4^11 - 1) / 3 nodes.
// Its node << 2 | slot fits in 23 bits, leaving bits 26..30 zero.
// Store small ranges directly in a stack entry. A zero count selects
// the original node/slot reference for large leaves or triangle offsets.
static const uint BVH4_FIRST_BITS = 26u;
static const uint BVH4_FIRST_MASK = (1u << BVH4_FIRST_BITS) - 1u;
static const uint BVH4_COUNT_MASK = (BVH4_LEAF_REF - 1u) >> BVH4_FIRST_BITS;

uint2 Bvh4BlasRange(uint entry, uint nodeOffset)
{
    const uint count = (entry >> BVH4_FIRST_BITS) & BVH4_COUNT_MASK;
    [branch] if (count != 0u)
        return uint2(entry & BVH4_FIRST_MASK, count);
    const Bvh4Node leaf = gBlasNodes[nodeOffset + ((entry & ~BVH4_LEAF_REF) >> 2u)];
    const uint slot = entry & 3u;
    return uint2(leaf.child[slot], leaf.count[slot]);
}

#define BVH4_READ_RANGE                                                                \
    const uint2 range = Bvh4BlasRange(entry, inst.blasNodeOffset);                      \
    const uint first = inst.blasTriangleOffset + range.x;                               \
    const uint count = range.y;
#define BVH4_LOCAL_FIRST range.x
#else
#define BVH4_READ_RANGE                                                                \
    const uint nodeOffset = inst.blasNodeOffset;                                        \
    const Bvh4Node leaf = gBlasNodes[nodeOffset + ((entry & ~BVH4_LEAF_REF) >> 2u)];     \
    const uint slot = entry & 3u;                                                       \
    const uint first = inst.blasTriangleOffset + leaf.child[slot];                      \
    const uint count = leaf.count[slot];
#define BVH4_LOCAL_FIRST leaf.child[slot]
#endif

// The hit slots of a wide node, farthest first (the nearest is pushed last and
// popped first). Inner slots give their node index, leaves set BVH4_LEAF_REF. In the TLAS
// the payload is the instance itself (at most 4^10 instances). A BLAS
// leaf carries either its range or a reference to the parent slot.
// Returns the number of hit slots.
uint Bvh4HitOrder(Bvh4Node n, uint nodeIndex, bool tlas, float3 o, float3 inv, float tMin, float tMax, out uint4 refs)
{
    const float4 ax = (n.minX - o.x) * inv.x, bx = (n.maxX - o.x) * inv.x;
    const float4 ay = (n.minY - o.y) * inv.y, by = (n.maxY - o.y) * inv.y;
    const float4 az = (n.minZ - o.z) * inv.z, bz = (n.maxZ - o.z) * inv.z;
    const float4 t0 = max(max(min(ax, bx), min(ay, by)), max(min(az, bz), tMin));
    const float4 t1 = min(min(max(ax, bx), max(ay, by)), min(max(az, bz), tMax));
    // Component-wise without vector ?: or && (not in HLSL 2021, no select() in FXC).
    const uint4 hit = (uint4)(t0 <= t1) & (uint4)(n.child != BVH4_EMPTY_CHILD);
    const uint leafBase = BVH4_LEAF_REF | (nodeIndex << 2u);
    float4 key;
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        key[i] = hit[i] != 0u ? t0[i] : -3.0e38f;
#ifdef KROM_OPT_BVH_ACCESS
        uint leaf = tlas ? (BVH4_LEAF_REF | n.child[i]) : (leafBase | i);
        if (!tlas && n.count[i] <= BVH4_COUNT_MASK && n.child[i] <= BVH4_FIRST_MASK)
            leaf = BVH4_LEAF_REF | (n.count[i] << BVH4_FIRST_BITS) | n.child[i];
#else
        const uint leaf = tlas ? (BVH4_LEAF_REF | n.child[i]) : (leafBase | i);
#endif
        refs[i] = n.count[i] > 0u ? leaf : n.child[i];
    }
    // Sorting network, keys descending.
    BVH4_SWAP_DESC(key, refs, x, y)
    BVH4_SWAP_DESC(key, refs, z, w)
    BVH4_SWAP_DESC(key, refs, x, z)
    BVH4_SWAP_DESC(key, refs, y, w)
    BVH4_SWAP_DESC(key, refs, y, z)
    return hit.x + hit.y + hit.z + hit.w;
}

// Pushes the first HITS entries of REFS; a full stack drops the farthest. A
// macro, not a function: an array passed inout may be copied by the compiler.
#define BVH4_PUSH(REFS, HITS)                                                         \
    {                                                                                 \
        uint bvhSkip = 0u;                                                            \
        if (sp + (HITS) > (uint)KROM_BVH4_STACK_SIZE)                                 \
        {                                                                             \
            bvhSkip = sp + (HITS) - (uint)KROM_BVH4_STACK_SIZE;                       \
            stats.overflows += bvhSkip;                                               \
        }                                                                             \
        [unroll] for (uint bvhK = 0u; bvhK < 4u; ++bvhK)                              \
            if (bvhK >= bvhSkip && bvhK < (HITS))                                     \
                stack[sp++] = (REFS)[bvhK];                                           \
        stats.maxStack = max(stats.maxStack, sp);                                     \
    }

// Two-level traversal of the wide BVH. With CLOSEST, keeps the nearest hit in
// hit/closest/found; without, returns true at the first hit (TraceAny).
// GpuBvhInstance::flags, include/collision/SceneBvh.hpp.
static const uint BVH_NO_SHADOW = 1u << 1u;
static const uint BVH_DOUBLE_SIDED = 1u << 2u;
static const uint BVH_SHADOW_ONLY = 1u << 6u;   // skinned meshes: not for GI

// Query kinds of BVH4_TRAVERSE (collision::Trace in WideBvh.cpp):
//   BVH_QUERY_VISIBILITY  every instance but the shadow-only ones (skinned
//                         meshes); faces as gBvhIgnoreFrontFaces says
//   BVH_QUERY_SHADOW      casters only; single-sided ones are hit on the side
//                         the ray leaves through (as the shadow maps see them)
//   BVH_QUERY_CONTACT     casters only, both faces: the point where the ray
//                         enters the occluder (contact shadow falloff)
//   BVH_QUERY_REFLECTION  all instances, including skinned and non-casters
#define BVH_QUERY_VISIBILITY 0
#define BVH_QUERY_SHADOW     1
#define BVH_QUERY_CONTACT    2
#define BVH_QUERY_REFLECTION 3

// Keep lanes tracing the scene and lanes tracing a mesh in the same loop.
// Stack indices below blasBase belong to the TLAS. After the last mesh
// entry is consumed, restore the sentinel before the TLAS can push children.
// Entering a BLAS replaces a popped leaf with its root, so it always fits.
// This preserves the near-first order, including equal-distance hits.
// Keep the three cases mutually exclusive. FXC can drop the leaf paths
// when the inner-node path ends with an early continue.
#define BVH4_TRAVERSE(SHADOW, CLOSEST)                                                  \
    uint stack[KROM_BVH4_STACK_SIZE];                                                   \
    uint sp = 0u;                                                                       \
    stack[sp++] = 0u;                                                                   \
    uint blasBase = KROM_BVH4_STACK_SIZE;                                               \
    uint instanceIndex = 0u;                                                            \
    BvhInstance inst = (BvhInstance)0;                                                  \
    float3 lo = 0.0f, ld = 0.0f, linv = 0.0f;                                           \
    uint alphaMode = BVH_ALPHA_OPAQUE;                                                  \
    bool ignoreFront = false;                                                           \
    [loop] while (sp > 0u)                                                              \
    {                                                                                   \
        --sp;                                                                           \
        const uint entry = stack[sp];                                                   \
        const bool tlas = sp < blasBase;                                                \
        if (tlas) blasBase = KROM_BVH4_STACK_SIZE;                                      \
        if ((entry & BVH4_LEAF_REF) == 0u)                                              \
        {                                                                               \
            stats.nodesVisited++;                                                       \
            uint4 refs;                                                                 \
            Bvh4Node node;                                                              \
            [branch] if (tlas)                                                          \
                node = gTlasNodes[entry];                                               \
            else                                                                        \
                node = gBlasNodes[inst.blasNodeOffset + entry];                         \
            const uint hits = Bvh4HitOrder(node, entry, tlas, tlas ? origin : lo,       \
                                           tlas ? invDir : linv, tMin, closest, refs);  \
            BVH4_PUSH(refs, hits)                                                       \
        }                                                                               \
        else if (tlas)                                                                  \
        {                                                                               \
            instanceIndex = entry & ~BVH4_LEAF_REF;                                     \
            inst = gInstances[instanceIndex];                                           \
            if ((SHADOW == BVH_QUERY_SHADOW || SHADOW == BVH_QUERY_CONTACT) &&       \
                (inst.flags & BVH_NO_SHADOW) != 0u) continue;\
            if (SHADOW == BVH_QUERY_VISIBILITY && (inst.flags & BVH_SHADOW_ONLY) != 0u) continue;\
            alphaMode = gBvhIgnoreAlpha ? BVH_ALPHA_OPAQUE : BvhAlphaMode(inst.flags);  \
            if (alphaMode == BVH_ALPHA_INVISIBLE) continue;                             \
            ignoreFront = SHADOW == BVH_QUERY_SHADOW ? (inst.flags & BVH_DOUBLE_SIDED) == 0u\
                        : (SHADOW == BVH_QUERY_CONTACT ? false : gBvhIgnoreFrontFaces); \
            lo = BvhRowsPoint(inst.worldToObject, origin);                              \
            ld = BvhRowsDirection(inst.worldToObject, direction);                       \
            linv = BvhSafeInverse(ld);                                                  \
            blasBase = sp;                                                              \
            stack[sp++] = 0u;                                                           \
        }                                                                               \
        else                                                                            \
        {                                                                               \
            BVH4_READ_RANGE                                                             \
            for (uint i = 0u; i < count; ++i)                                           \
            {                                                                           \
                float t, u, v;                                                          \
                const BvhTriangle bvhTri = gBlasTriangles[first + i];                   \
                if (BvhRayTriangle(bvhTri, lo, ld, tMin, closest, ignoreFront, t, u, v))\
                {                                                                       \
                    bool bvhCounts = true;                                              \
                    [branch] if (alphaMode != BVH_ALPHA_OPAQUE)                         \
                        bvhCounts = BVH_ALPHA_TEST(inst, bvhTri, BVH4_LOCAL_FIRST + i, lo + ld * t, u, v);\
                    if (bvhCounts)                                                      \
                    {                                                                   \
                        CLOSEST                                                         \
                    }                                                                   \
                }                                                                       \
            }                                                                           \
        }                                                                               \
    }

// Closest hit with t in [tMin, tMax]. tlasNodeCount 0 = empty scene.
bool TraceClosest(float3 origin, float3 direction, float tMin, float tMax, uint tlasNodeCount,
                  out TraceHit hit, inout TraceStats stats)
{
    hit.t = 0.0f; hit.u = 0.0f; hit.v = 0.0f; hit.instance = 0u; hit.triangleIndex = 0u;
    hit.normalWS = float3(0.0f, 0.0f, 0.0f);
    if (tlasNodeCount == 0u)
        return false;
    const float3 invDir = BvhSafeInverse(direction);
    float closest = tMax;
    bool found = false;

    // Reflections can see the posed triangles too. GI keeps ignoring them.
#ifdef KROM_BVH_REFLECTION
    const uint query = BVH_QUERY_REFLECTION;
#else
    const uint query = BVH_QUERY_VISIBILITY;
#endif
#if defined(KROM_OPT_BVH_TRIANGLE) && (defined(SC_KERNEL_TRACE) || defined(RC_TRACE))
    // Preserve the exact winning vertices, including the last equal-t hit.
    // Avoid reloading the triangle when computing the world-space normal.
    BvhTriangle winner = (BvhTriangle)0;
    BVH4_TRAVERSE(query, closest = t; hit.t = t; hit.u = u; hit.v = v; hit.instance = instanceIndex; hit.triangleIndex = first + i; winner = bvhTri; found = true;)
#else
    BVH4_TRAVERSE(query, closest = t; hit.t = t; hit.u = u; hit.v = v; hit.instance = instanceIndex; hit.triangleIndex = first + i; found = true;)
#endif

    if (found)
    {
        const BvhInstance inst = gInstances[hit.instance];
#if defined(KROM_OPT_BVH_TRIANGLE) && (defined(SC_KERNEL_TRACE) || defined(RC_TRACE))
        const BvhTriangle tri = winner;
#else
        const BvhTriangle tri = gBlasTriangles[hit.triangleIndex];
#endif
        const float3 w0 = BvhRowsPoint(inst.objectToWorld, tri.v0);
        const float3 w1 = BvhRowsPoint(inst.objectToWorld, tri.v1);
        const float3 w2 = BvhRowsPoint(inst.objectToWorld, tri.v2);
        const float3 n = cross(w1 - w0, w2 - w0);
        const float len = length(n);
        hit.normalWS = len > 0.0f ? n / len : float3(0.0f, 1.0f, 0.0f);
    }
    return found;
}

// Any hit with t in [tMin, tMax] (occlusion).
bool TraceAny(float3 origin, float3 direction, float tMin, float tMax, uint tlasNodeCount, inout TraceStats stats)
{
    if (tlasNodeCount == 0u)
        return false;
    const float3 invDir = BvhSafeInverse(direction);
    const float closest = tMax;

    BVH4_TRAVERSE(BVH_QUERY_VISIBILITY, return true;)

    return false;
}

// Is instance `target` the first thing a ray from origin meets? The answer of
// TraceClosest (hit.instance == target) for less work: nothing behind the box of the
// target is searched, and a hit in front of that box ends the search. The box is the
// one of the target's BLAS in object space, so it holds for every affine transform.
bool TraceReaches(float3 origin, float3 direction, uint target, uint tlasNodeCount, inout TraceStats stats)
{
    if (tlasNodeCount == 0u)
        return false;
    float tEnter, closest;
    {
        const BvhInstance goal = gInstances[target];
        float3 goalMin, goalMax;
        Bvh4NodeBounds(gBlasNodes[goal.blasNodeOffset], goalMin, goalMax);
        const float3 goalOrigin = BvhRowsPoint(goal.worldToObject, origin);
        const float3 goalInv = BvhSafeInverse(BvhRowsDirection(goal.worldToObject, direction));
        const float3 tA = (goalMin - goalOrigin) * goalInv;
        const float3 tB = (goalMax - goalOrigin) * goalInv;
        const float3 tLo = min(tA, tB);
        const float3 tHi = max(tA, tB);
        tEnter = max(tLo.x, max(tLo.y, tLo.z));
        closest = min(tHi.x, min(tHi.y, tHi.z));
        // The distance to a triangle rounds differently from that to its box.
        const float slack = 1e-3f + 1e-3f * abs(closest);
        tEnter -= slack;
        closest += slack;
    }
    if (closest < max(tEnter, 0.0f))
        return false;   // the ray misses the box
    const float3 invDir = BvhSafeInverse(direction);
    const float tMin = 0.0f;
    bool reached = false;
    BVH4_TRAVERSE(BVH_QUERY_VISIBILITY, if (t < tEnter && instanceIndex != target) return false; closest = t; reached = instanceIndex == target;)
    return reached;
}

// Direct shadows only. Ordinary visibility and GI still see non-casters.
bool TraceShadow(float3 origin, float3 direction, float tMin, float tMax, uint tlasNodeCount, inout TraceStats stats)
{
    if (tlasNodeCount == 0u)
        return false;
    const float3 invDir = BvhSafeInverse(direction);
    const float closest = tMax;
    BVH4_TRAVERSE(BVH_QUERY_SHADOW, return true;)
    return false;
}

// Any caster face, front or back, as the raster shadow pass sees it (it draws
// both faces, RenderPassRegistry). Point/spot ray shadows use it, so a
// single-sided or open mesh (a lamp housing, a wall plane) shadows as it does
// in the shadow map. The light's own lamp mesh is left to the caller's tMax.
// nearest: distanceToHit is the distance to the nearest hit (a penumbra width
// needs it); otherwise the search ends at the first hit found, which may lie
// far behind the nearest, and distanceToHit is that one's. A parameter instead
// of a second function, so fxc inlines one traversal for both.
bool TraceShadowBothFaces(float3 origin, float3 direction, float tMin, float tMax, uint tlasNodeCount,
                          bool nearest, out float distanceToHit, inout TraceStats stats)
{
    distanceToHit = tMax;
    if (tlasNodeCount == 0u)
        return false;
    const float3 invDir = BvhSafeInverse(direction);
    float closest = tMax;
    bool found = false;
    BVH4_TRAVERSE(BVH_QUERY_CONTACT, closest = t; distanceToHit = t; found = true; if (!nearest) return true;)
    return found;
}

// Distance for contact falloff, without a normal or barycentrics.
bool TraceShadowClosest(float3 origin, float3 direction, float tMin, float tMax, uint tlasNodeCount,
                        out float distanceToHit, inout TraceStats stats)
{
    distanceToHit = tMax;
    if (tlasNodeCount == 0u)
        return false;
    const float3 invDir = BvhSafeInverse(direction);
    float closest = tMax;
    bool found = false;
    BVH4_TRAVERSE(BVH_QUERY_SHADOW, closest = t; found = true;)
    distanceToHit = closest;
    return found;
}

// Distance to the nearest caster face, front or back (contact shadows). Unlike
// TraceShadowClosest a closed single-sided mesh counts where the ray enters it:
// a box standing on the ground shadows the ground at its foot even when it is
// thicker than the ray is long.
bool TraceContactClosest(float3 origin, float3 direction, float tMin, float tMax, uint tlasNodeCount,
                         out float distanceToHit, inout TraceStats stats)
{
    distanceToHit = tMax;
    if (tlasNodeCount == 0u)
        return false;
    const float3 invDir = BvhSafeInverse(direction);
    float closest = tMax;
    bool found = false;
    BVH4_TRAVERSE(BVH_QUERY_CONTACT, closest = t; found = true;)
    distanceToHit = closest;
    return found;
}

#endif // KROM_SCENE_BVH_TRACE_HLSL
