cbuffer Camera : register(b0) {
    float4x4 viewProjection;
    float4 cameraPosition;
    float4 lightDirection;
    float4 lightColor;
    float4 ambientColor;
};
struct Input {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float3 normal : NORMAL;
    [[vk::location(2)]] float4 border : TANGENT;
    [[vk::location(4)]] float2 uv : TEXCOORD0;
    [[vk::location(5)]] float2 material : TEXCOORD1;
    [[vk::location(6)]] float4 color : COLOR0;
};
struct Output {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    float3 world : TEXCOORD1;
    float3 normal : TEXCOORD2;
    float2 material : TEXCOORD3;
    float4 border : TEXCOORD4;
};
Output main(Input v) {
    Output o;
    o.position = mul(viewProjection,float4(v.position,1));
    o.uv=v.uv;
    o.color=v.color;
    o.world=v.position;
    o.normal=v.normal;
    o.material=v.material;
    o.border=v.border;
    if(v.material.x < -1.5) {
        o.position = float4(v.position,1);
        o.world = float3(abs(v.normal.xy),0);
    }
    return o;
}
