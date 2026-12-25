#version 430 core

layout(location = 0) in float dummyVertexID;

layout(std140, binding = 0) uniform Transform {
    mat4 uProjection;
    float uScale;
};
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

// The group transform (see Group.ixx). Identity outside any group.
layout(std140, binding = 4) uniform Group { vec4 r0; vec4 r1; };
vec2 place(vec2 p) {
    return vec2(dot(r0.xy, p) + r0.w, dot(r1.xy, p) + r1.w);
}

out vec2 fragUV;

void main() {
    const vec2 offsets[4] = vec2[](
        vec2(0, 0), vec2(1, 0), vec2(1, 1), vec2(0, 1)
    );
    vec2 corner = offsets[gl_VertexID % 4];
    fragUV = vec2(u, v) + corner * vec2(uw, vh);
    vec2 pos;
    if (useHomography == 0u && r0.x == 1.0 && r0.y == 0.0 && r1.x == 0.0 && r1.y == 1.0) {
        vec2 p0 = floor(place(vec2(x, y)) * uScale + 0.5) / uScale;
        vec2 p1 = floor(place(vec2(x + w, y + h)) * uScale + 0.5) / uScale;
        pos = p0 + corner * max(p1 - p0, vec2(0.0));
    } else {
        pos = place(vec2(x, y) + corner * vec2(w, h));
    }
    gl_Position = uProjection * vec4(pos, 0.0, 1.0);
}
