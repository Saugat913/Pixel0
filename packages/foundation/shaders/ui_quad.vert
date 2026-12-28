#version 450

layout(push_constant) uniform PushConstants {
    vec2 viewportSize;
} pc;

layout(location = 0) in vec2 inPos;
layout(location = 1) in vec2 inLocalPos;
layout(location = 2) in vec2 inHalfSize;
layout(location = 3) in vec2 inUV;
layout(location = 4) in vec4 inColor;
layout(location = 5) in vec4 inBorderColor;
layout(location = 6) in vec4 inParams; // x=cornerRadius, y=borderWidth, z=softness, w=mode

layout(location = 0) out vec2 vLocalPos;
layout(location = 1) out vec2 vHalfSize;
layout(location = 2) out vec2 vUV;
layout(location = 3) out vec4 vColor;
layout(location = 4) out vec4 vBorderColor;
layout(location = 5) out vec4 vParams;

void main() {
    vec2 ndc = (inPos / pc.viewportSize) * 2.0 - 1.0;
    gl_Position = vec4(ndc, 0.0, 1.0);

    vLocalPos = inLocalPos;
    vHalfSize = inHalfSize;
    vUV = inUV;
    vColor = inColor;
    vBorderColor = inBorderColor;
    vParams = inParams;
}
