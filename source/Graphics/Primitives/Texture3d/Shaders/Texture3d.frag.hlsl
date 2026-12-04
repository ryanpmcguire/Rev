struct RevVaryings {
    float4 position : SV_Position;
    float2 vUV : TEXCOORD0;
    float4 vTint : TEXCOORD1;
};

struct RevFragment {
    float4 color : SV_Target;
};

Texture2D tex0 : register(t0);
SamplerState tex0Sampler : register(s0);

cbuffer Data : register(b1) {
    float4 uTint;
    float opacity;
    uint pixelFormat;
    float pad2, pad3;
};

RevFragment main(RevVaryings input) {
    RevFragment result = (RevFragment)0;
    float4 c = tex0.Sample(tex0Sampler, input.vUV);
    if (pixelFormat == 1u) {
        c = float4(c.rrr, 1.0);
    }
    if (pixelFormat == 5u || pixelFormat == 7u) {
        c.rgb = c.bgr;
    }
    if (pixelFormat == 6u || pixelFormat == 7u) {
        c.a = 1.0;
    }
    result.color = float4(c.rgb * input.vTint.rgb, c.a * input.vTint.a * opacity);
    return result;
}
