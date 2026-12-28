// Dispatch ID -> logical ray (random seed) -> active cell.
// The look-around pass has its own budget and never uses these indices.
#ifndef KROM_SURFACE_CACHE_RAYS_HLSL
#define KROM_SURFACE_CACHE_RAYS_HLSL

// Visible cells normally take priority. Once they fill the budget a hit
// can keep a cell alive indefinitely without ever updating its lighting.
// Reserve at most 1/128 of the cell rays for progress, not extra rays.
// Spare capacity still goes to hits, up to their usual quarter rate.
uint2 ScRaySplit(uint budget, uint visible, uint hits, uint perCell)
{
    const uint demand = hits * max(perCell / 4u, 1u);
    const uint reserve = min(demand, budget / 128u);
    const uint screen = min(visible * perCell, budget - reserve);
    return uint2(screen, min(budget - screen, demand));
}

// The rotating window keeps at least seven eighths of the visible list.
uint ScWindowWidth(uint count, uint visible, uint perCell)
{
    return max((count + perCell - 1u) / perCell, visible - visible / 8u);
}

#ifdef SC_GROUP_CELL_RAYS
uint ScVisibleWidth(uint count, uint visible, uint hits, uint perCell)
{
    if (hits != 0u && count < visible * perCell && count > visible)
        return ScWindowWidth(count, visible, perCell);
    return visible;
}

// Transpose only complete rows. The last, short row stays in its original
// place. Logical ray IDs (including the seed and rotation phase) are unchanged.
uint ScGroupCellRay(uint thread, uint count, uint width)
{
    const uint rows = count / max(width, 1u);
    if (rows < 2u || thread >= rows * width)
        return thread;
    return (thread % rows) * width + thread / rows;
}

// Keep hit-only cells in their original order. Their reads can overlap
// registration of newly discovered surfaces during a camera turn.
uint ScDispatchRay(uint id, uint screenRays, uint visible, uint hits, uint perCell)
{
    if (id >= screenRays)
        return id;
    return ScGroupCellRay(id, screenRays, ScVisibleWidth(screenRays, visible, hits, perCell));
}
#else
// The original permutation requires a complete rectangle of visible rays.
uint ScDispatchRay(uint id, uint screenRays, uint visible, uint hits, uint perCell)
{
    if (id < screenRays && screenRays == visible * perCell)
        id = (id % perCell) * visible + id / perCell;
    return id;
}
#endif

// A single sample also triggers a full resolve (including direct lighting).
// Pack partial hit allocations into whole cells and rotate the window.
// A pending cell may recur only every other frame, so advance after both
// parities have had a turn. List positions can change between frames.
uint ScRayListIndex(uint ray, uint frame, uint visible, uint hits, uint perCell, uint2 split)
{
    [branch] if (ray < split.x)
    {
        // With spare capacity preserve the original assignment. Under
        // pressure, rotate a gap in the visible list as well. Limit it
        // to one eighth and never exceed the per-cell sample cap. The
        // skipped cells keep their history until their next turn.
        [branch] if (hits != 0u && split.x < visible * perCell && split.x > visible)
        {
#ifdef SC_GROUP_CELL_RAYS
            const uint width = ScVisibleWidth(split.x, visible, hits, perCell);
#else
            const uint width = ScWindowWidth(split.x, visible, perCell);
#endif
            const uint start = (frame * (visible - width)) % visible;
            const uint index = start + ray % width;
            return index < visible ? index : index - visible;
        }
        return (ray + frame * split.x) % visible;
    }
    const uint localRay = ray - split.x;
    const uint perHit = max(perCell / 4u, 1u);
    if (split.y == hits * perHit)
        return visible + (localRay + frame * split.y) % hits;
    const uint width = (split.y + perHit - 1u) / perHit;
    return visible + ((frame / 2u) * width + localRay / perHit) % hits;
}

#endif // KROM_SURFACE_CACHE_RAYS_HLSL
