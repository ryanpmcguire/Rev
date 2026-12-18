#version 430 core

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
layout(location = 2) in vec3 aNormal;
layout(location = 3) in float a;
layout(location = 4) in float b;

layout(std140, binding = 1) uniform Data {
    vec4 uTint;
    float opacity;
    uint pixelFormat;
    float pad2, pad3;
};

layout(std140, binding = 2) uniform Camera {
    mat4 uViewProj;
    vec4 uLightDir;
    vec4 uEyePos;
    vec4 uLightDir2;
};

layout(std140, binding = 3) uniform Model {
    mat4 uWorld;
    mat4 uModel;
};

out vec2 vUV;
out vec4 vTint;

void main()
{
    vUV = vec2(a, b);
    vTint = (aColor.a != 0.0) ? aColor : uTint;
    mat4 world = uWorld * uModel;
    gl_Position = uViewProj * (world * vec4(aPos, 1.0));
}
