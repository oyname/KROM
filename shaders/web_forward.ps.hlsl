cbuffer Camera : register(b0) {
    float4x4 viewProjection;
    float4 cameraPosition;
    float4 lightDirection;
    float4 lightColor;
    float4 ambientColor;
};
Texture2D image : register(t0);
SamplerState imageSampler : register(s0);

float3 safeNormalize(float3 v) {
    return v * rsqrt(max(dot(v,v), 1e-8));
}

// A single directional light and diffuse ambient. A negative roughness
// selects the unlit path for sprite batches and unlit mesh materials.
float4 main(float2 uv:TEXCOORD0, float4 color:COLOR0, float3 world:TEXCOORD1,
            float3 normal:TEXCOORD2, float2 material:TEXCOORD3, float4 border:TEXCOORD4) : SV_Target {
    float4 c = image.Sample(imageSampler,uv)*color;
    // UI colours and text come in display space, after scene tone mapping.
    if (material.x < -1.5) {
        if (material.x < -2.5) return c;
        float2 q = abs(normal.xy) - world.xy + normal.z;
        float edge = length(max(q,0.0)) + min(max(q.x,q.y),0.0) - normal.z;
        float t = material.y > 0 ? saturate(edge + material.y + 0.5) : 0;
        float alpha = lerp(c.a, border.a, t);
        c.rgb = lerp(c.rgb*c.a, border.rgb*border.a,t) / max(alpha,1e-5);
        c.a = alpha * saturate(0.5-edge);
        return c;
    }
    if (material.x >= 0) {
        float3 N = safeNormalize(normal);
        float3 V = safeNormalize(cameraPosition.xyz-world);
        float3 L = lightDirection.xyz;
        float3 H = safeNormalize(L+V);
        float nv = saturate(dot(N,V));
        float nl = saturate(dot(N,L));
        float nh = saturate(dot(N,H));
        float vh = saturate(dot(V,H));
        float roughness = clamp(material.x,0.08,1.0);
        float metal = saturate(material.y);
        float a = roughness*roughness;
        float a2 = a*a;
        float d = nh*nh*(a2-1)+1;
        float D = a2 / max(3.14159265*d*d,1e-8);
        float k = (roughness+1)*(roughness+1)*0.125;
        float vis = 0.25 / ((nv*(1-k)+k)*(nl*(1-k)+k));
        float3 F0 = lerp(float3(0.04,0.04,0.04),c.rgb,metal);
        float3 F = F0 + (1-F0)*pow(1-vh,5);
        float3 diffuse = (1-F)*(1-metal)*c.rgb/3.14159265;
        float3 lit = (diffuse + F*D*vis)*lightColor.rgb*nl + ambientColor.rgb*c.rgb;
        c.rgb = lit/(1+lit);
    }
    float3 encoded = lerp(12.92*c.rgb,1.055*pow(max(c.rgb,0),1.0/2.4)-0.055,step(0.0031308,c.rgb));
    return float4(saturate(encoded), c.a);
}
