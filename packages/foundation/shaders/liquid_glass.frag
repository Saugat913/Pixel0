#version 450

layout(set = 0, binding = 0) uniform sampler2D uTexture;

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

layout(location = 0) in vec2 vFragPx;
layout(location = 0) out vec4 fragColor;

float sdRoundedRect(vec2 p, vec2 halfSize, float r) {
    float radius = min(r, min(halfSize.x, halfSize.y));
    if (radius <= 0.01) {
        vec2 d = abs(p) - halfSize;
        return length(max(d, 0.0)) + min(max(d.x, d.y), 0.0);
    }
    vec2 q = abs(p) - halfSize + vec2(radius);
    vec2 m = max(q, 0.0);
    float isPill = step(min(halfSize.x, halfSize.y) * 0.96, radius);
    float l2 = length(m);
    float lSq = pow(pow(m.x, 3.2) + pow(m.y, 3.2) + 1e-6, 1.0 / 3.2);
    return mix(lSq, l2, isPill) + min(max(q.x, q.y), 0.0) - radius;
}

vec2 sdRoundedRectNormal(vec2 p, vec2 halfSize, float r) {
    vec2 q = abs(p) - halfSize + r;
    vec2 g = (q.x > 0.0 && q.y > 0.0)
        ? normalize(q)
        : (q.x > q.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0));
    return g * sign(p);
}

vec3 sampleBackdrop(vec2 px) {
    vec2 safeSize = max(pc.uSize, vec2(1.0));
    vec2 uv = clamp(px / safeSize, vec2(0.001), vec2(0.999));
    return texture(uTexture, uv).rgb;
}

vec3 applyDim(vec3 color) {
    float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
    return color * (1.0 - pc.uOpticsC.z * luma);
}

// 16-tap golden-angle Gaussian frost
vec3 sampleFrosted(vec2 px) {
    float frost = pc.uOpticsB.x;
    if (frost <= 0.01) {
        return applyDim(sampleBackdrop(px));
    }
    vec3 sum =
        sampleBackdrop(px + vec2(0.0645, 0.3323) * frost) +
        sampleBackdrop(px + vec2(-0.4516, -0.1226) * frost) +
        sampleBackdrop(px + vec2(0.4507, -0.1298) * frost) +
        sampleBackdrop(px + vec2(-0.3146, 0.7582) * frost) +
        sampleBackdrop(px + vec2(-0.3066, -0.7990) * frost) +
        sampleBackdrop(px + vec2(0.7135, 0.6439) * frost) +
        sampleBackdrop(px + vec2(-0.9895, 0.2453) * frost) +
        sampleBackdrop(px + vec2(0.5314, -0.8933) * frost) +
        sampleBackdrop(px + vec2(0.1351, 1.4381) * frost) +
        sampleBackdrop(px + vec2(-1.0506, -0.9558) * frost) +
        sampleBackdrop(px + vec2(1.3278, 0.1174) * frost) +
        sampleBackdrop(px + vec2(-1.0863, 1.2356) * frost) +
        sampleBackdrop(px + vec2(-0.0300, -1.8435) * frost) +
        sampleBackdrop(px + vec2(1.1619, 1.8034) * frost) +
        sampleBackdrop(px + vec2(-2.1024, -0.4035) * frost) +
        sampleBackdrop(px + vec2(1.9466, -1.4269) * frost);
    return applyDim(sum * (1.0 / 16.0));
}

// 24-tap interleaved-gradient-noise rotated scatter for wide iOS 26/27 diffusion
vec3 sampleDiffused(vec2 px, vec2 frag) {
    float spread = pc.uOpticsB.z;
    float angle = 6.2831853 *
        fract(52.9829189 * fract(dot(frag, vec2(0.06711056, 0.00583715))));
    vec2 basis = vec2(cos(angle), sin(angle)) * spread;
    mat2 rot = mat2(basis.x, basis.y, -basis.y, basis.x);

    vec3 sum =
        applyDim(sampleBackdrop(px + rot * vec2(0.1642, 0.0501))) +
        applyDim(sampleBackdrop(px + rot * vec2(-0.2443, 0.2607))) +
        applyDim(sampleBackdrop(px + rot * vec2(0.0211, -0.3542))) +
        applyDim(sampleBackdrop(px + rot * vec2(0.2803, 0.4344))) +
        applyDim(sampleBackdrop(px + rot * vec2(-0.5598, -0.0464))) +
        applyDim(sampleBackdrop(px + rot * vec2(0.5070, -0.2815))) +
        applyDim(sampleBackdrop(px + rot * vec2(-0.1904, 0.7049))) +
        applyDim(sampleBackdrop(px + rot * vec2(-0.3533, -0.6024))) +
        applyDim(sampleBackdrop(px + rot * vec2(0.7283, 0.3213))) +
        applyDim(sampleBackdrop(px + rot * vec2(-0.7949, 0.3723))) +
        applyDim(sampleBackdrop(px + rot * vec2(0.3659, -0.7626))) +
        applyDim(sampleBackdrop(px + rot * vec2(0.2698, 0.9561))) +
        applyDim(sampleBackdrop(px + rot * vec2(-0.8808, -0.4520))) +
        applyDim(sampleBackdrop(px + rot * vec2(1.0143, -0.1760))) +
        applyDim(sampleBackdrop(px + rot * vec2(-0.6501, 0.9544))) +
        applyDim(sampleBackdrop(px + rot * vec2(-0.1632, -1.0983))) +
        applyDim(sampleBackdrop(px + rot * vec2(0.9120, 0.8308))) +
        applyDim(sampleBackdrop(px + rot * vec2(-1.2792, 0.1024))) +
        applyDim(sampleBackdrop(px + rot * vec2(0.9226, -0.8823))) +
        applyDim(sampleBackdrop(px + rot * vec2(-0.0781, 1.4282))) +
        applyDim(sampleBackdrop(px + rot * vec2(-0.9366, -1.0550))) +
        applyDim(sampleBackdrop(px + rot * vec2(1.4742, 0.2504))) +
        applyDim(sampleBackdrop(px + rot * vec2(-1.3015, 0.9457))) +
        applyDim(sampleBackdrop(px + rot * vec2(1.5550, -1.3906)));
    return sum * (1.0 / 24.0);
}

vec3 applySaturation(vec3 color) {
    float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
    return mix(vec3(luma), color, pc.uOpticsC.y);
}

void main() {
    vec2 frag = vFragPx;
    vec2 center = (pc.uRect.xy + pc.uRect.zw) * 0.5;
    vec2 halfSize = max((pc.uRect.zw - pc.uRect.xy) * 0.5, vec2(1.0));
    float r = min(pc.uOpticsA.x, min(halfSize.x, halfSize.y));
    vec2 p = frag - center;

    float d = sdRoundedRect(p, halfSize, r);
    float aa = max(fwidth(d), 0.85);
    float edgeMask = 1.0 - smoothstep(-aa, aa, d);
    if (edgeMask <= 0.001) {
        discard;
    }

    float uBend = pc.uOpticsA.y;
    float uBand = pc.uOpticsA.z;
    float uDispersion = pc.uOpticsA.w;
    float uDiffusion = pc.uOpticsB.y;
    float uHighlight = pc.uOpticsB.w;
    float uLightAngle = pc.uOpticsC.x;
    float uGlassOpacity = pc.uOpticsC.w;
    float uGlow = pc.uOpticsD.x;
    float borderWidth = pc.uOpticsD.y;
    float borderAlpha = pc.uOpticsD.z;
    float borderIsLight = pc.uOpticsD.w;

    vec3 rawBackdrop = sampleBackdrop(frag);
    float rim = clamp(1.0 + d / max(uBand, 1.0), 0.0, 1.0);
    vec3 color;

    if (rim <= 0.0) {
        color = sampleFrosted(frag);
        if (uDiffusion > 0.001) {
            color = mix(color, sampleDiffused(frag, frag), uDiffusion);
        }
        color = applySaturation(color);
    } else {
        vec2 normal = sdRoundedRectNormal(p, halfSize, r);

        // Convex lens slope steepening toward the outer rim
        float slope = rim * rim * sqrt(rim);
        vec2 bendOffset = -normal * uBend * slope;

        color = sampleFrosted(frag + bendOffset);

        // Subtle RGB chromatic dispersion near steepest glass bevel
        float split = uDispersion * smoothstep(0.55, 1.0, rim);
        if (split > 0.001) {
            color.r = sampleFrosted(frag + bendOffset * (1.0 + split * 0.35)).r;
            color.b = sampleFrosted(frag + bendOffset * (1.0 - split * 0.35)).b;
        }

        if (uDiffusion > 0.001) {
            color = mix(color, sampleDiffused(frag + bendOffset, frag), uDiffusion);
        }

        color = applySaturation(color);

        // Directional + vertical Fresnel specular rim highlight
        vec2 lightDir = vec2(cos(uLightAngle), sin(uLightAngle));
        float directional = max(dot(normal, lightDir), 0.0);
        float opposite = max(dot(normal, -lightDir), 0.0) * 0.45;
        float verticalCatch = abs(normal.y);
        float rimCatch = max(directional + opposite, verticalCatch * verticalCatch);
        float edgeBand =
            0.72 * smoothstep(0.90, 1.0, rim) + 0.28 * smoothstep(0.65, 1.0, rim);
        color += vec3(uHighlight * rimCatch * edgeBand);
    }

    // Composite glass tint
    color = mix(color, pc.uTintColor.rgb, clamp(pc.uTintColor.a, 0.0, 1.0));

    // Interactive press liquid bloom
    if (uGlow > 0.001) {
        float radiusSpan = max(length(halfSize), 1.0);
        float distToTouch = length(frag - pc.uTouchPos) / radiusSpan;
        float radialBloom = exp(-distToTouch * distToTouch * 2.2);
        float edgeBoost = smoothstep(0.55, 1.0, rim) * 0.24;
        float lift = uGlow * (0.14 + 0.24 * radialBloom + edgeBoost);
        color = mix(color, vec3(1.0), clamp(lift, 0.0, 0.55));
    }

    // Crisp hairline specular glass border
    if (borderWidth > 0.05 && borderAlpha > 0.001) {
        float borderMix = smoothstep(-aa, aa, d + borderWidth);
        vec3 borderRgb = borderIsLight > 0.5 ? vec3(1.0) : vec3(0.0);
        color = mix(color, borderRgb, borderMix * borderAlpha);
    }

    vec3 finalColor = mix(rawBackdrop, clamp(color, 0.0, 1.0), clamp(uGlassOpacity, 0.0, 1.0));
    fragColor = vec4(finalColor, edgeMask);
}
