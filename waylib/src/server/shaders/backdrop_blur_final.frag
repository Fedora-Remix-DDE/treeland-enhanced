#version 440

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform FinalBuf {
    vec4 blurWeight1;   // source, level 1, level 2, level 3
    vec4 blurWeight2;   // level 4, level 5, unused, unused
    vec4 sourceRect;
    vec4 maskFrame;
    vec4 maskParams;    // radius, region rect count, item width, item height
    vec4 colorParams;   // saturation, level count, rounded enabled, region enabled
    vec4 maskRects[64];
};

layout(binding = 1) uniform sampler2D source;
layout(binding = 2) uniform sampler2D level1;
layout(binding = 3) uniform sampler2D level2;
layout(binding = 4) uniform sampler2D level3;
layout(binding = 5) uniform sampler2D level4;
layout(binding = 6) uniform sampler2D level5;

float roundedCoverage(vec2 local, vec4 frame, float radius, float aa)
{
    vec2 p = local - (frame.xy + frame.zw * 0.5);
    vec2 halfSize = frame.zw * 0.5;
    float r = clamp(radius, 0.0, min(halfSize.x, halfSize.y));
    vec2 q = abs(p) - (halfSize - vec2(r));
    float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
    return clamp(0.5 - d / max(aa, 1e-5), 0.0, 1.0);
}

float rectCoverage(vec2 local, vec4 r, float aa)
{
    vec2 lo = local - r.xy;
    vec2 hi = r.xy + r.zw - local;
    float d = min(min(lo.x, hi.x), min(lo.y, hi.y));
    return clamp(0.5 + d / max(aa, 1e-5), 0.0, 1.0);
}

void main()
{
    vec2 srcUv = sourceRect.xy + vUv * sourceRect.zw;
    int levels = int(colorParams.y + 0.5);
    vec4 color = texture(source, srcUv) * blurWeight1.x;
    if (levels >= 1)
        color += texture(level1, vUv) * blurWeight1.y;
    if (levels >= 2)
        color += texture(level2, vUv) * blurWeight1.z;
    if (levels >= 3)
        color += texture(level3, vUv) * blurWeight1.w;
    if (levels >= 4)
        color += texture(level4, vUv) * blurWeight2.x;
    if (levels >= 5)
        color += texture(level5, vUv) * blurWeight2.y;

    float saturation = colorParams.x;
    float gray = dot(color.rgb, vec3(0.299, 0.587, 0.114));
    color.rgb = mix(vec3(gray), color.rgb, 1.0 + saturation);

    vec2 local = vUv * vec2(maskParams.z, maskParams.w);
    float aa = max(max(fwidth(local.x), fwidth(local.y)), 1e-5);
    float coverage = 1.0;
    if (colorParams.z > 0.5)
        coverage *= roundedCoverage(local, maskFrame, maskParams.x, aa);
    if (colorParams.w > 0.5) {
        int count = int(maskParams.y + 0.5);
        float region = 0.0;
        for (int i = 0; i < 64; ++i) {
            if (i >= count)
                break;
            region = max(region, rectCoverage(local, maskRects[i], aa));
        }
        coverage *= region;
    }

    color *= coverage;
    fragColor = color;
}
