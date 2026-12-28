#version 450

layout(push_constant) uniform LiquidGlassPC {
    vec2 uSize;
    vec2 uTouchPos;
    vec4 uRect;      // left, top, right, bottom (physical px)
    vec4 uTintColor; // rgb + tintOpacity
    vec4 uOpticsA;   // x=uRadius, y=uBend, z=uBand, w=uDispersion
    vec4 uOpticsB;   // x=uFrost, y=uDiffusion, z=uDiffusionSpread, w=uHighlight
    vec4 uOpticsC;   // x=uLightAngle, y=uSaturation, z=uDim, w=uGlassOpacity
    vec4 uOpticsD;   // x=uGlow, y=borderWidth, z=borderAlpha, w=borderIsLight
} pc;

layout(location = 0) out vec2 vFragPx;

void main() {
    // 6-vertex fullscreen-aligned quad covering uRect with 2px AA padding
    vec2 pad = vec2(2.0);
    vec2 p0 = pc.uRect.xy - pad;
    vec2 p1 = pc.uRect.zw + pad;

    vec2 positions[6] = vec2[](
        vec2(p0.x, p0.y),
        vec2(p1.x, p0.y),
        vec2(p1.x, p1.y),
        vec2(p0.x, p0.y),
        vec2(p1.x, p1.y),
        vec2(p0.x, p1.y)
    );

    vec2 px = positions[gl_VertexIndex];
    vFragPx = px;
    vec2 ndc = (px / max(pc.uSize, vec2(1.0))) * 2.0 - 1.0;
    gl_Position = vec4(ndc, 0.0, 1.0);
}
