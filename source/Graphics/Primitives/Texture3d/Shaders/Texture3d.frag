#version 430 core

layout(binding = 0) uniform sampler2D tex0;

layout(std140, binding = 1) uniform Data {
    vec4 uTint;
    float opacity;
    uint pixelFormat;
    float pad2, pad3;
};

in vec2 vUV;
in vec4 vTint;

out vec4 FragColor;

void main()
{
    vec4 c = texture(tex0, vUV);
    if (pixelFormat == 1u) {
        c = vec4(c.rrr, 1.0);
    }
    if (pixelFormat == 5u || pixelFormat == 7u) {
        c.rgb = c.bgr;
    }
    if (pixelFormat == 6u || pixelFormat == 7u) {
        c.a = 1.0;
    }
    FragColor = vec4(c.rgb * vTint.rgb, c.a * vTint.a * opacity);
}
