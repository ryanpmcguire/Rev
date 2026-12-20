#version 430 core

in vec2 fragUV;
out vec4 outColor;

layout(binding = 0) uniform sampler2D videoTexture;
layout(binding = 1) uniform sampler2D videoTexture1;
layout(std140, binding = 1) uniform Data {
    float x, y, w, h;
    float u, v, uw, vh;
    float opacity, exposure, contrast, saturation;
    vec4 gamma;
    vec4 inputBlack;
    vec4 inputWhite;
    vec4 outputBlack;
    vec4 outputWhite;
    uint pixelFormat;
    uint useHomography;
    uint textureSlot;
    float padding2;
    vec4 uvH0;
    vec4 uvH1;
    vec4 uvH2;
};

void main() {
    vec2 sampleUV = fragUV;
    if (useHomography != 0u) {
        vec3 q = vec3(fragUV, 1.0);
        float pw = dot(uvH2.xyz, q);
        if (abs(pw) <= 1e-6) {
            outColor = vec4(0.0, 0.0, 0.0, opacity);
            return;
        }
        sampleUV = vec2(dot(uvH0.xyz, q), dot(uvH1.xyz, q)) / pw;
        if (sampleUV.x < 0.0 || sampleUV.x > 1.0 || sampleUV.y < 0.0 || sampleUV.y > 1.0) {
            outColor = vec4(0.0, 0.0, 0.0, opacity);
            return;
        }
    }

    outColor = (textureSlot == 0u)
        ? texture(videoTexture, sampleUV)
        : texture(videoTexture1, sampleUV);
    if (pixelFormat == 1u) {
        outColor = vec4(outColor.rrr, 1.0);
    }
    if (pixelFormat == 5u || pixelFormat == 7u) {
        outColor.rgb = outColor.bgr;
    }
    if (pixelFormat == 6u || pixelFormat == 7u) {
        outColor.a = 1.0;
    }

    vec3 color = outColor.rgb;
    color = clamp((color - inputBlack.rgb) / max(inputWhite.rgb - inputBlack.rgb, vec3(0.00001)), 0.0, 1.0);
    color = pow(color, 1.0 / max(gamma.rgb, vec3(0.00001)));
    color = (color - vec3(0.5)) * contrast + vec3(0.5);
    color *= exp2(exposure);
    float luminance = dot(color, vec3(0.2126, 0.7152, 0.0722));
    color = mix(vec3(luminance), color, saturation);
    outColor.rgb = clamp(outputBlack.rgb + color * (outputWhite.rgb - outputBlack.rgb), 0.0, 1.0);
    outColor.a *= opacity;
}
