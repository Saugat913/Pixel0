#version 450

layout(set = 0, binding = 0) uniform sampler2D uTexture;

layout(location = 0) in vec2 vLocalPos;
layout(location = 1) in vec2 vHalfSize;
layout(location = 2) in vec2 vUV;
layout(location = 3) in vec4 vColor;
layout(location = 4) in vec4 vBorderColor;
layout(location = 5) in vec4 vParams; // x=cornerRadius, y=borderWidth, z=softness, w=mode

layout(location = 0) out vec4 outColor;

float sdRoundedBox(vec2 p, vec2 b, float r) {
    float radius = min(r, min(b.x, b.y));
    if (radius <= 0.01) {
        vec2 d = abs(p) - b;
        return length(max(d, 0.0)) + min(max(d.x, d.y), 0.0);
    }
    vec2 q = abs(p) - b + vec2(radius);
    vec2 m = max(q, 0.0);
    // Pill capsules & circular avatars stay 100% geometric circles; cards/sheets use continuous Apple squircle curvature
    float isPill = step(min(b.x, b.y) * 0.88, radius);
    float l2 = length(m);
    float lSq = pow(pow(m.x, 3.2) + pow(m.y, 3.2) + 1e-6, 1.0 / 3.2);
    return mix(lSq, l2, isPill) + min(max(q.x, q.y), 0.0) - radius;
}

void main() {
    float mode = vParams.w;

    // Mode 1.0: RGBA texture tinted by vColor (+ optional rounded-corner/circular SDF clip!)
    if (mode > 0.5 && mode < 1.5) {
        vec4 tex = texture(uTexture, vUV) * vColor;
        float r = vParams.x;
        if (r > 0.01) {
            float dist = sdRoundedBox(vLocalPos, vHalfSize, r);
            float aa = max(fwidth(dist), 0.75);
            float mask = 1.0 - smoothstep(-aa, aa, dist);
            if (mask <= 0.001) discard;
            tex.a *= mask;
        }
        outColor = tex;
        return;
    }

    // Mode 2.0: Alpha8 glyph mask (stored in R channel) tinted by vColor
    if (mode >= 1.5) {
        float alpha = texture(uTexture, vUV).r;
        outColor = vec4(vColor.rgb, vColor.a * alpha);
        return;
    }

    // Mode 0.0: Analytical SDF Rounded Rectangle (+ optional Gaussian shadow / border)
    float cornerRadius = vParams.x;
    float borderWidth = vParams.y;
    float softness = vParams.z;

    if (softness > 0.01) {
        // Shrink inner box by 1.5*softness so Gaussian shadow decays smoothly to 0.0 inside quad bounds.
        // Cut out the interior (sDist < 0) so drop shadows render STRICTLY OUTSIDE glass bounds
        // and never darken the sampled backdrop inside Light Mode Liquid Glass!
        float pad = softness * 1.5;
        vec2 innerHalf = max(vHalfSize - vec2(pad), vec2(1.0));
        float innerRadius = min(cornerRadius, min(innerHalf.x, innerHalf.y));
        float sDist = sdRoundedBox(vLocalPos, innerHalf, innerRadius);
        if (sDist <= -1.5) {
            discard;
        }
        float outerMask = smoothstep(-1.5, 1.5, sDist);
        float t = clamp(sDist / max(pad, 1.0), 0.0, 1.0);
        float falloff = (1.0 - t) * (1.0 - t) * (1.0 - t);
        float edgeFade = 1.0 - smoothstep(pad * 0.85, pad, sDist);
        float shadowAlpha = falloff * edgeFade * outerMask;
        if (shadowAlpha <= 0.001) {
            discard;
        }
        outColor = vec4(vColor.rgb, vColor.a * shadowAlpha);
        return;
    }

    float dist = sdRoundedBox(vLocalPos, vHalfSize, cornerRadius);
    float aa = max(fwidth(dist), 0.75);
    float fillMask = 1.0 - smoothstep(-aa, aa, dist);
    if (fillMask <= 0.001) {
        discard;
    }

    vec4 color = vColor;
    if (borderWidth > 0.01) {
        float innerDist = dist + borderWidth;
        float borderMix = smoothstep(-aa, aa, innerDist);
        color = mix(vColor, vBorderColor, borderMix * vBorderColor.a);
    }

    // Interleaved gradient noise dithering (eliminates 8-bit dark gradient banding on sheets/popups!)
    float ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec3 dithered = clamp(color.rgb + vec3((ign - 0.5) / 255.0), 0.0, 1.0);
    outColor = vec4(dithered, color.a * fillMask);
}
