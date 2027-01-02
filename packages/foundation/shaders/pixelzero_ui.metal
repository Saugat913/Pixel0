#include <metal_stdlib>
using namespace metal;

struct UiVertexIn {
    float2 pos;
    float2 localPos;
    float2 halfSize;
    float2 uv;
    float4 color;
    float4 borderCol;
    float4 params;
};

struct UiVertexOut {
    float4 position [[position]];
    float2 vLocalPos;
    float2 vHalfSize;
    float2 vUV;
    float4 vColor;
    float4 vBorderColor;
    float4 vParams;
};

static inline float sdRoundedBox(float2 p, float2 b, float r) {
    float radius = min(r, min(b.x, b.y));
    if (radius <= 0.01f) {
        float2 d = abs(p) - b;
        return length(max(d, float2(0.0f))) + min(max(d.x, d.y), 0.0f);
    }
    float2 q = abs(p) - b + float2(radius);
    float2 m = max(q, float2(0.0f));
    float isPill = step(min(b.x, b.y) * 0.88f, radius);
    float l2 = length(m);
    float lSq = pow(pow(m.x, 3.2f) + pow(m.y, 3.2f) + 1e-6f, 1.0f / 3.2f);
    return mix(lSq, l2, isPill) + min(max(q.x, q.y), 0.0f) - radius;
}

vertex UiVertexOut uiQuadVertex(
    uint vid [[vertex_id]],
    const device UiVertexIn* verts [[buffer(0)]],
    constant float2& viewportSize [[buffer(1)]]
) {
    UiVertexIn in = verts[vid];
    UiVertexOut out;
    float2 safeVp = max(viewportSize, float2(1.0f));
    float2 ndc = (in.pos / safeVp) * 2.0f - 1.0f;
    out.position = float4(ndc.x, -ndc.y, 0.0f, 1.0f);
    out.vLocalPos = in.localPos;
    out.vHalfSize = in.halfSize;
    out.vUV = in.uv;
    out.vColor = in.color;
    out.vBorderColor = in.borderCol;
    out.vParams = in.params;
    return out;
}

fragment float4 uiQuadFragment(
    UiVertexOut in [[stage_in]],
    texture2d<float> uTexture [[texture(0)]]
) {
    constexpr sampler uSampler(mag_filter::linear, min_filter::linear, address::clamp_to_edge);
    float mode = in.vParams.w;

    if (mode > 0.5f && mode < 1.5f) {
        float4 tex = uTexture.sample(uSampler, in.vUV) * in.vColor;
        float r = in.vParams.x;
        if (r > 0.01f) {
            float dist = sdRoundedBox(in.vLocalPos, in.vHalfSize, r);
            float aa = max(fwidth(dist), 0.75f);
            float mask = 1.0f - smoothstep(-aa, aa, dist);
            if (mask <= 0.001f) discard_fragment();
            tex.a *= mask;
            float bw = in.vParams.y;
            if (bw > 0.01f && in.vBorderColor.a > 0.001f) {
                float bMix = smoothstep(-aa, aa, dist + bw);
                tex.rgb = mix(tex.rgb, in.vBorderColor.rgb, bMix * in.vBorderColor.a);
            }
        }
        return tex;
    }

    if (mode >= 1.5f) {
        float alpha = uTexture.sample(uSampler, in.vUV).r;
        return float4(in.vColor.rgb, in.vColor.a * alpha);
    }

    float cornerRadius = in.vParams.x;
    float borderWidth = in.vParams.y;
    float dist = sdRoundedBox(in.vLocalPos, in.vHalfSize, cornerRadius);
    float aa = max(fwidth(dist), 0.75f);
    float fillMask = 1.0f - smoothstep(-aa, aa, dist);
    if (fillMask <= 0.001f) discard_fragment();

    float4 color = in.vColor;
    float ign = fract(52.9829189f * fract(dot(in.position.xy, float2(0.06711056f, 0.00583715f))));
    color.rgb += (ign - 0.5f) / 255.0f;
    if (borderWidth > 0.01f && in.vBorderColor.a > 0.001f) {
        float innerDist = dist + borderWidth;
        float borderMix = smoothstep(-aa, aa, innerDist);
        color = mix(color, in.vBorderColor, borderMix * in.vBorderColor.a);
    }
    return float4(color.rgb, color.a * fillMask);
}

struct LiquidGlassUniforms {
    float2 uSize;
    float2 uTouchPos;
    float4 uRect;
    float4 uTintColor;
    float4 uOpticsA;
    float4 uOpticsB;
    float4 uOpticsC;
    float4 uOpticsD;
};

struct LiquidGlassVertexOut {
    float4 position [[position]];
    float2 vFragPx;
};

static inline float2 sdRoundedRectNormal(float2 p, float2 halfSize, float r) {
    float2 q = abs(p) - halfSize + r;
    float2 g = (q.x > 0.0f && q.y > 0.0f)
        ? normalize(q)
        : (q.x > q.y ? float2(1.0f, 0.0f) : float2(0.0f, 1.0f));
    return g * sign(p);
}

static inline float3 sampleBackdrop(texture2d<float> tex, sampler smp, float2 px, float2 uSize) {
    float2 safeSize = max(uSize, float2(1.0f));
    float2 uv = clamp(px / safeSize, float2(0.001f), float2(0.999f));
    return tex.sample(smp, uv).rgb;
}

static inline float3 applyDim(float3 color, float dimAmount) {
    float luma = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
    return color * (1.0f - dimAmount * luma);
}

static inline float3 sampleFrosted(texture2d<float> tex, sampler smp, float2 px, constant LiquidGlassUniforms& pc) {
    float frost = pc.uOpticsB.x;
    float dimAmount = pc.uOpticsC.z;
    if (frost <= 0.01f) return applyDim(sampleBackdrop(tex, smp, px, pc.uSize), dimAmount);
    const float2 taps[12] = {
        float2( 0.0645f,  0.3323f), float2(-0.4516f, -0.1226f),
        float2( 0.4507f, -0.1298f), float2(-0.3146f,  0.7582f),
        float2(-0.3066f, -0.7990f), float2( 0.7135f,  0.6439f),
        float2(-0.9895f,  0.2453f), float2( 0.5314f, -0.8933f),
        float2( 0.1351f,  1.4381f), float2(-1.0506f, -0.9558f),
        float2( 1.3278f,  0.1174f), float2(-1.0863f,  1.2356f)
    };
    float3 sum = float3(0.0f);
    for (int i = 0; i < 12; ++i) sum += sampleBackdrop(tex, smp, px + taps[i] * frost, pc.uSize);
    return applyDim(sum * (1.0f / 12.0f), dimAmount);
}

static inline float3 applySaturation(float3 color, float sat) {
    float luma = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
    return mix(float3(luma), color, sat);
}

vertex LiquidGlassVertexOut liquidGlassVertex(
    uint vertexId [[vertex_id]],
    constant LiquidGlassUniforms& pc [[buffer(0)]]
) {
    const float2 corners[6] = {
        float2(0.0f, 0.0f), float2(1.0f, 0.0f), float2(1.0f, 1.0f),
        float2(0.0f, 0.0f), float2(1.0f, 1.0f), float2(0.0f, 1.0f)
    };
    float2 c = corners[vertexId % 6];
    float2 px = mix(pc.uRect.xy, pc.uRect.zw, c);
    float2 safeSize = max(pc.uSize, float2(1.0f));
    float2 ndc = (px / safeSize) * 2.0f - 1.0f;

    LiquidGlassVertexOut out;
    out.position = float4(ndc.x, -ndc.y, 0.0f, 1.0f);
    out.vFragPx = px;
    return out;
}

fragment float4 liquidGlassFragment(
    LiquidGlassVertexOut in [[stage_in]],
    constant LiquidGlassUniforms& pc [[buffer(0)]],
    texture2d<float> uTexture [[texture(0)]]
) {
    constexpr sampler uSampler(mag_filter::linear, min_filter::linear, address::clamp_to_edge);
    float2 frag = in.vFragPx;
    float2 center = (pc.uRect.xy + pc.uRect.zw) * 0.5f;
    float2 halfSize = max((pc.uRect.zw - pc.uRect.xy) * 0.5f, float2(1.0f));
    float r = min(pc.uOpticsA.x, min(halfSize.x, halfSize.y));
    float2 p = frag - center;

    float d = sdRoundedBox(p, halfSize, r);
    float aa = max(fwidth(d), 0.85f);
    float edgeMask = 1.0f - smoothstep(-aa, aa, d);
    if (edgeMask <= 0.001f) discard_fragment();

    float uBend = pc.uOpticsA.y;
    float uBand = pc.uOpticsA.z;
    float uDispersion = pc.uOpticsA.w;
    float uHighlight = pc.uOpticsB.w;
    float uLightAngle = pc.uOpticsC.x;
    float uSaturation = pc.uOpticsC.y;
    float uGlassOpacity = pc.uOpticsC.w;
    float uGlow = pc.uOpticsD.x;
    float borderWidth = pc.uOpticsD.y;
    float borderAlpha = pc.uOpticsD.z;
    float borderIsLight = pc.uOpticsD.w;

    float3 rawBackdrop = sampleBackdrop(uTexture, uSampler, frag, pc.uSize);
    float rim = clamp(1.0f + d / max(uBand, 1.0f), 0.0f, 1.0f);
    float3 color;

    if (rim <= 0.0f) {
        color = applySaturation(sampleFrosted(uTexture, uSampler, frag, pc), uSaturation);
    } else {
        float2 normal = sdRoundedRectNormal(p, halfSize, r);
        float slope = rim * rim * sqrt(rim);
        float2 bendOffset = -normal * uBend * slope;
        color = sampleFrosted(uTexture, uSampler, frag + bendOffset, pc);
        float split = uDispersion * smoothstep(0.55f, 1.0f, rim);
        if (split > 0.001f) {
            color.r = sampleFrosted(uTexture, uSampler, frag + bendOffset * (1.0f + split * 0.35f), pc).r;
            color.b = sampleFrosted(uTexture, uSampler, frag + bendOffset * (1.0f - split * 0.35f), pc).b;
        }
        color = applySaturation(color, uSaturation);
        float2 lightDir = float2(cos(uLightAngle), sin(uLightAngle));
        float directional = max(dot(normal, lightDir), 0.0f);
        float opposite = max(dot(normal, -lightDir), 0.0f) * 0.45f;
        float verticalCatch = abs(normal.y);
        float rimCatch = max(directional + opposite, verticalCatch * verticalCatch);
        float edgeBand = 0.72f * smoothstep(0.90f, 1.0f, rim) + 0.28f * smoothstep(0.65f, 1.0f, rim);
        color += float3(uHighlight * rimCatch * edgeBand);
    }

    color = mix(color, pc.uTintColor.rgb, clamp(pc.uTintColor.a, 0.0f, 1.0f));
    if (uGlow > 0.001f) {
        float radiusSpan = max(length(halfSize), 1.0f);
        float distToTouch = length(frag - pc.uTouchPos) / radiusSpan;
        float radialBloom = exp(-distToTouch * distToTouch * 2.2f);
        float edgeBoost = smoothstep(0.55f, 1.0f, rim) * 0.24f;
        float lift = uGlow * (0.14f + 0.24f * radialBloom + edgeBoost);
        color = mix(color, float3(1.0f), clamp(lift, 0.0f, 0.55f));
    }
    if (borderWidth > 0.05f && borderAlpha > 0.001f) {
        float borderMix = smoothstep(-aa, aa, d + borderWidth);
        float3 borderRgb = borderIsLight > 0.5f ? float3(1.0f) : float3(0.0f);
        color = mix(color, borderRgb, borderMix * borderAlpha);
    }
    float3 finalColor = mix(rawBackdrop, clamp(color, 0.0f, 1.0f), clamp(uGlassOpacity, 0.0f, 1.0f));
    return float4(finalColor, edgeMask);
}
