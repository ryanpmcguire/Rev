struct RevVaryings {
    float4 position : SV_Position;
    float2 vUV : TEXCOORD0;
    float4 vTint : TEXCOORD1;
};

cbuffer Data : register(b1) {
    float4 uTint;
    float opacity;
    uint pixelFormat;
    float pad2, pad3;
};

cbuffer Camera : register(b2) {
    float4x4 uViewProj;
    float4 uLightDir;
    float4 uEyePos;
    float4 uLightDir2;
};

cbuffer Model : register(b3) {
    float4x4 uWorld;
    float4x4 uModel;
};

RevVaryings main(float3 aPos : ATTR0, float4 aColor : ATTR1, float3 aNormal : ATTR2, float a : ATTR3, float b : ATTR4) {
    RevVaryings result = (RevVaryings)0;
    result.vUV = float2(a, b);
    result.vTint = (aColor.a != 0.0) ? aColor : uTint;
    float4x4 world = mul(uWorld, uModel);
    result.position = mul(uViewProj, mul(world, float4(aPos, 1.0)));
    return result;
}
