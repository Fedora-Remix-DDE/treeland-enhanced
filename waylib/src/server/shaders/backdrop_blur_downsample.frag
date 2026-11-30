#version 440

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform DownBuf {
    vec4 sourceRect;
    vec2 offset;
    vec2 pad;
};

layout(binding = 1) uniform sampler2D source;

void main()
{
    const float dither = 0.33;
    vec2 base = sourceRect.xy + vUv * sourceRect.zw;
    vec2 d = offset * sourceRect.zw;
    // Clamp to the edge texel centers of the sampled region. A direct canvas
    // source represents the item subrect without an intermediate texture, so
    // hardware ClampToEdge at the whole canvas would read neighboring canvas
    // pixels outside the item instead of clamping at the item boundary.
    vec2 lo = sourceRect.xy + 0.5 * pad;
    vec2 hi = sourceRect.xy + sourceRect.zw - 0.5 * pad;
    vec4 color = texture(source, clamp(base + vec2(d.x, d.y * dither), lo, hi));
    color += texture(source, clamp(base + vec2(d.x * dither, -d.y), lo, hi));
    color += texture(source, clamp(base + vec2(-d.x * dither, d.y), lo, hi));
    color += texture(source, clamp(base + vec2(-d.x, -d.y * dither), lo, hi));
    fragColor = color * 0.25;
}
