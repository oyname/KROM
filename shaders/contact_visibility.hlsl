// ContactShadowPass packs two exact 24-bit integers into RG32_FLOAT.
// Match each byte to its own light, including Forward+ indices outside lights[7].
uint2 KromLoadContacts(uint2 pixel)
{
#ifndef KROM_SHADOWS_NONE
    if ((asuint(featureParams[3].w) | asuint(featureParams[11].x)) != 0u &&
        !(debugFlags & DBG_DISABLE_CONTACT_SHADOW))
    {
        uint w, h;
        contactShadowTex.GetDimensions(w, h);
        if (all(pixel < uint2(w, h)))
            return uint2(contactShadowTex.Load(int3(pixel, 0)).rg);
    }
#endif
    return uint2(0xffffffu, 0xffffffu);
}

float KromContactVisibility(uint2 masks, uint lightIndex)
{
    const uint id = lightIndex + 1u;
    if (id == asuint(featureParams[3].w))  return float(masks.x & 255u) / 255.f;
    if (id == asuint(featureParams[11].x)) return float((masks.x >> 8u) & 255u) / 255.f;
    if (id == asuint(featureParams[14].x)) return float(masks.x >> 16u) / 255.f;
    if (id == asuint(featureParams[17].x)) return float(masks.y & 255u) / 255.f;
    if (id == asuint(featureParams[20].x)) return float((masks.y >> 8u) & 255u) / 255.f;
    if (id == asuint(featureParams[23].x)) return float(masks.y >> 16u) / 255.f;
    return 1.f;
}

float KromContactDebug(uint2 masks)
{
    uint2 v = min(masks & 255u, min((masks >> 8u) & 255u, masks >> 16u));
    return float(min(v.x, v.y)) / 255.f;
}
