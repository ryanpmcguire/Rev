#version 430 core

// Antialiased stroke.
//   body fragments : distance to this segment (round caps fall out of the math).
//   fan fragments  : corner-aware distance = the nearer of this segment and the
//                    previous segment. Their capsules' union is exactly the join
//                    coverage, so the corner rounds (around the shared point p0)
//                    and antialiases smoothly instead of filling a crunchy bevel.

// Per-line style arrives from the vertex shader (fetched from the lines TBO).
in vec2 v_pos;
flat in vec2 v_p0;
flat in vec2 v_p1;
flat in vec2 v_prev;
flat in float v_half;
flat in float v_aa;
flat in float v_round;
flat in float v_start;
flat in vec4 v_color;
flat in vec3 v_dash;    // dash, gap, opacity

out vec4 FragColor;

float sdSegment(vec2 p, vec2 a, vec2 b) {
    vec2 pa = p - a;
    vec2 ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
    return length(pa - ba * h);
}

void main() {

    float uDash = v_dash.x;
    float uGap = v_dash.y;
    float uOpacity = v_dash.z;
    vec4 uColor = v_color;

    float dist = (v_round > 0.5)
        ? min(sdSegment(v_pos, v_p0, v_p1), sdSegment(v_pos, v_prev, v_p0))
        : sdSegment(v_pos, v_p0, v_p1);

    // Center the antialiasing band on the true stroke edge (v_half) rather than
    // adding the whole feather outside it. Otherwise a thin stroke blooms by ~v_aa
    // on each side and a 1px line reads as 2-3px. Now strokeWidth is the real width.
    // When v_aa <= 0 (smoothing == 0), use a hard pixel-exact step with zero feather.
    float d = dist - v_half;
    float alpha = (v_aa <= 0.0)
        ? ((d <= 0.0) ? 1.0 : 0.0)
        : (1.0 - smoothstep(-0.5 * v_aa, 0.5 * v_aa, d));

    // Dashing (uniform branch; solid lines skip it). Position along the line is
    // v_start plus the projection onto this segment; fans hold the state at p0.
    // Coverage is the nearer of this dash and the next, antialiased at its ends.
    if (uDash > 0.0) {
        vec2 seg = v_p1 - v_p0;
        float along = (v_round > 0.5) ? 0.0 : dot(v_pos - v_p0, seg) / max(length(seg), 1e-6);
        float period = uDash + max(uGap, 0.0);
        float s = mod(v_start + along, period);
        float out0 = max(-s, s - uDash);
        float out1 = max(-(s - period), (s - period) - uDash);
        float dashD = min(out0, out1);
        alpha *= (v_aa <= 0.0)
            ? ((dashD <= 0.0) ? 1.0 : 0.0)
            : (1.0 - smoothstep(-0.5 * v_aa, 0.5 * v_aa, dashD));
    }

    if (alpha <= 0.0) { discard; }

    FragColor = vec4(uColor.rgb, uColor.a * alpha);

    FragColor.a *= uOpacity; // Opacity
}
