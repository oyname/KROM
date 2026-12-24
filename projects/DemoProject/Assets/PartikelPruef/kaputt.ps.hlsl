#include "krom_particle.hlsl"
cbuffer PerMaterial : register(b2) { float4 baseColorFactor; };
float4 main(KromParticleInput IN) : SV_TARGET
{
    const float r = length(IN.texCoord - 0.5) * 2.0;
    const float ring = saturate(1.0 - abs(r - 0.7) * 6.0);
    const float3 rgb = lerp(float3(0, 1, 1), float3(1, 0, 1), IN.particle.y) * baseColorFactor.rgb;
    return KromParticleOutput(IN, rgb, IN.color.a * gibtsnicht * KromParticleSoftEdge(IN));
}
