#version 430 core

layout(location = 0) in float dummyVertexID;

layout(std140, binding = 0) uniform Transform {
    mat4 uProjection;
    float uScale;
};

layout(std140, binding = 1) uniform Data {
    float x, y, w, h;                                   // Rect
    vec4 fillColor;                                    // Fill color
    float tl, tr, bl, br;                               // Corner radii
    float l_width, r_width, t_width, b_width;           // Border widths
    vec4 l_color, r_color, t_color, b_color;            // Border colors
    float shadowX, shadowY, shadowSize, shadowBlur;
    vec4 shadowColor;
    float opacity;
};

out vec2 fragLocalPos;
out vec4 fragColor;
out vec4 cornerMask;
out vec4 sideMask;
flat out vec4 fragRect;
flat out vec4 fragBorders;

void main() {

    // Vertex lookup tables
    //--------------------------------------------------

    // Tl, tr, bl, br
    const vec2 offsets[4] = vec2[](
        vec2(0, 0), vec2(1, 0),
        vec2(1, 1), vec2(0, 1)
    );

    // L, r, t, b
    const vec4 sideMasks[4] = vec4[](
        vec4(1,0,1,0), vec4(0,1,1,0),
        vec4(0,1,0,1), vec4(1,0,0,1)
    );

    // Tl, tr, bl, br
    const vec4 cornerMasks[4] = vec4[](
        vec4(1,0,0,0), vec4(0,1,0,0),
        vec4(0,0,1,0), vec4(0,0,0,1) 
    );

    // Compute geometry
    //--------------------------------------------------

    int vid = gl_VertexID % 4;

    cornerMask = cornerMasks[vid];
    vec2 cornerOffset = offsets[vid];

    // Snap rect edges to physical pixels so straight edges land on exact
    // physical pixel boundaries and shared edges between adjacent boxes match.
    vec2 p0 = floor(vec2(x, y) * uScale + 0.5) / uScale;
    vec2 p1 = floor(vec2(x + w, y + h) * uScale + 0.5) / uScale;
    vec2 sSize = max(p1 - p0, vec2(0.0));
    fragRect = vec4(p0, sSize);

    // Snap non-zero border widths down to whole physical pixels (min 1 px) so
    // thin 1px borders stay crisp and thin at fractional scales like 150%.
    vec4 rawBorders = vec4(l_width, r_width, t_width, b_width);
    vec4 snappedBorders = max(vec4(1.0), floor(rawBorders * uScale + 1e-4)) / uScale;
    fragBorders = vec4(
        rawBorders.x > 0.0 ? snappedBorders.x : 0.0,
        rawBorders.y > 0.0 ? snappedBorders.y : 0.0,
        rawBorders.z > 0.0 ? snappedBorders.z : 0.0,
        rawBorders.w > 0.0 ? snappedBorders.w : 0.0
    );

    // Expand rect and attributes
    float shadowExtent = max(shadowSize + shadowBlur, 0.0);
    vec2 expandedOrigin = p0 - vec2(shadowExtent);
    vec2 expandedSize   = sSize + vec2(shadowExtent * 2.0);
    vec2 expandedPos    = vec2(shadowX, shadowY) + expandedOrigin + cornerOffset * expandedSize;

    // Side scores, based on actual distance to the original rect sides.
    // These are intentionally not 0/1 masks anymore.
    float minDim = max(min(sSize.x, sSize.y), 1.0);

    float dLeft   = expandedPos.x - p0.x;
    float dRight  = (p0.x + sSize.x) - expandedPos.x;
    float dTop    = expandedPos.y - p0.y;
    float dBottom = (p0.y + sSize.y) - expandedPos.y;

    sideMask = vec4(
        1.0 - dLeft   / minDim,
        1.0 - dRight  / minDim,
        1.0 - dTop    / minDim,
        1.0 - dBottom / minDim
    );

    // Final projection: expanded position, not original
    fragLocalPos = expandedPos;
    gl_Position = uProjection * vec4(expandedPos, 0.0, 1.0);
}
