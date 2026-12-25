#version 430 core

layout(location = 0) in vec4 iPosition;  // xy = position, z = glyph index (float), w = unused

layout(std140, binding = 0) uniform Transform {
    mat4 uProjection;
    float uScale;
};

// Per-instance color data bound at UBO binding 1
layout(std140, binding = 1) uniform Data {
    vec4 color;
    vec2 pos;
    float depth, opacity;
};

struct CharVertex {
    vec2 pos;
    vec2 uv;
};

layout(std140, binding = 2) uniform GlyphData {
    CharVertex glyphs[144 * 6];
};

// The group transform (see Group.ixx). Identity outside any group.
layout(std140, binding = 4) uniform Group { vec4 r0; vec4 r1; };
vec2 place(vec2 p) {
    return vec2(dot(r0.xy, p) + r0.w, dot(r1.xy, p) + r1.w);
}

out vec2 fragUV;

void main() {

    int glyphIndex = int(iPosition.z);
    int corner = gl_VertexID % 6;

    int index = glyphIndex * 6 + corner;

    CharVertex v = glyphs[index];
    fragUV = v.uv;

    vec2 worldPos;
    if (r0.x == 1.0 && r0.y == 0.0 && r1.x == 0.0 && r1.y == 1.0) {
        vec2 origin = floor(place(iPosition.xy) * uScale + 0.5) / uScale;
        worldPos = origin + v.pos;
    } else {
        worldPos = place(iPosition.xy + v.pos);
    }
    gl_Position = uProjection * vec4(worldPos, 0.0, 1.0);
}