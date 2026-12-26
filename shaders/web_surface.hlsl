// Shared mesh and alpha-test variants for the browser G-buffer and shadow atlas.
cbuffer Frame : register(b0) {
    float4x4 vp;
    float4x4 inverseVP;
    float4x4 lightVP[4];
};
cbuffer Object : register(b1) {
    float4x4 model;
    float4x4 inverseModel;
    float4 color;
    float4 params; // roughness, metallic, specular, alpha cutoff
    float4 emission; // rgb, signed normal strength
    float4 transformUV;
    float4 options; // occlusion, unlit, tangent orientation, box tile size
    float4 mixA;
    float4 mixB;
    float4 normalBlend; // base/detail strengths, mode (0 direct, 1 graph, 2 RNM)
    float4 normalUV;
    float4 detailUV;
};
struct Vertex {
    [[vk::location(0)]] float3 p : POSITION;
    [[vk::location(1)]] float3 n : NORMAL;
    [[vk::location(2)]] float4 t : TANGENT;
    [[vk::location(3)]] float2 uv : TEXCOORD0;
    [[vk::location(4)]] float4 tint : COLOR0;
};
struct Varying {
    float4 p : SV_Position;
    float2 uv : TEXCOORD0;
    float3 scaled : TEXCOORD3;
    float4 tint : COLOR0;
#ifndef SHADOW
    float3 n : TEXCOORD1;
    float4 t : TEXCOORD2;
#endif
};
#ifdef VERTEX
Varying main(Vertex v, uint instance: SV_InstanceID) {
    Varying o;
    float4 world = mul(model, float4(v.p,1));
#ifdef SHADOW
    o.p = mul(lightVP[min(instance,3u)],world);
#else
    o.p = mul(vp,world);
    o.n = mul(v.n,(float3x3)inverseModel);
    o.t = float4(mul((float3x3)model,v.t.xyz), v.t.w*options.z);
#endif
    o.uv = v.uv;
    o.scaled = v.p * float3(length(mul((float3x3)model,float3(1,0,0))),
                           length(mul((float3x3)model,float3(0,1,0))),
                           length(mul((float3x3)model,float3(0,0,1))));
    o.tint = color*v.tint;
    return o;
}
#else
Texture2D base : register(t0);
SamplerState linearRepeat : register(s0);
#include "pbr_box_projection.hlsl"
float2 surfaceUV(Varying i) {
    return KromPbrUV(i.uv,i.scaled,options.w)*transformUV.xy+transformUV.zw;
}
float4 baseSample(float2 uv) {
    float4 colorSample = base.Sample(linearRepeat,uv);
    if (mixA.w != 0 || mixB.w != 0) {
        float factor = saturate(colorSample.r * mixA.w + mixB.w) * colorSample.a;
        colorSample = float4(lerp(mixA.rgb,mixB.rgb,factor),1);
    }
    return colorSample;
}
#ifdef SHADOW
void main(Varying i) {
    clip(baseSample(surfaceUV(i)).a*i.tint.a-params.w);
}
#else
Texture2D normalMap : register(t1);
Texture2D orm : register(t2);
Texture2D ao : register(t3);
Texture2D emissive : register(t4);
Texture2D detailMap : register(t5);
float3 decodeMap(float2 encoded) {
    float2 xy=encoded*2-1;
    return normalize(float3(xy,sqrt(saturate(1-dot(xy,xy)))));
}
float3 scaleMap(float3 n,float strength) {
    return normalize(float3(n.xy*float2(abs(strength),strength),max(n.z,1e-5)));
}
struct Surface {
    float4 albedo : SV_Target0;
    float4 normal : SV_Target1;
    float4 radiance : SV_Target2;
    float4 factors : SV_Target3;
};
Surface main(Varying i) {
    float2 projected=KromPbrUV(i.uv,i.scaled,options.w);
    float2 uv=projected*transformUV.xy+transformUV.zw;
    float4 c = baseSample(uv)*i.tint;
    float2 normalCoords=normalBlend.z>0 ? projected*normalUV.xy+normalUV.zw : uv;
    float3 mapN=decodeMap(normalMap.Sample(linearRepeat,normalCoords).rg);
    if(normalBlend.z>1) {
        // Same reoriented normal mapping as KromGraphBlendNormals on desktop.
        float3 detail=decodeMap(detailMap.Sample(linearRepeat,projected*detailUV.xy+detailUV.zw).rg);
        float3 a=scaleMap(mapN,normalBlend.x)+float3(0,0,1);
        float3 b=scaleMap(detail,normalBlend.y)*float3(-1,-1,1);
        mapN=normalize(a*dot(a,b)/a.z-b);
    }
    float2 rm = orm.Sample(linearRepeat,uv).gb*params.xy;
    float occlusion = saturate(lerp(1,ao.Sample(linearRepeat,uv).r,options.x));
    float3 light = emission.rgb*emissive.Sample(linearRepeat,uv).rgb;
    float3 geomN = normalize(i.n);
    float3 n = geomN;
    float3 t = i.t.xyz - dot(i.t.xyz,n)*n;
    if (dot(t,t)>1e-8 && abs(emission.a)>0) {
        t = normalize(t);
        if(normalBlend.z>0) mapN=scaleMap(mapN,emission.a);
        else {
            mapN.xy *= float2(abs(emission.a),emission.a);
            mapN.z=sqrt(saturate(1-dot(mapN.xy,mapN.xy)));
        }
        n = normalize(t*mapN.x + cross(n,t)*i.t.w*mapN.y + n*mapN.z);
    }
    // Match ApplySpecularAARelief without blurring the silhouette of smooth meshes.
    float3 relief=n-geomN;
    float3 dx=ddx(relief), dy=ddy(relief);
    float variance=min(.31830988*(dot(dx,dx)+dot(dy,dy)),.18);
    float rough=clamp(rm.x,.06,1);
    if(variance>0) rough=sqrt(sqrt(saturate(rough*rough*rough*rough+variance)));
    clip(c.a-params.w);
    // Octahedral geometric normal for shadow receivers and GI.
    float2 oct=geomN.xy/dot(abs(geomN),float3(1,1,1));
    if(geomN.z<0) oct=(1-abs(oct.yx))*float2(oct.x>=0?1:-1,oct.y>=0?1:-1);
    Surface o;
    o.albedo = float4(c.rgb,saturate(rm.y));
    o.normal = float4(n,rough);
    o.radiance = float4(light,occlusion);
    o.factors = float4(params.z,options.y,(oct*127+128)/255);
    return o;
}
#endif
#endif
