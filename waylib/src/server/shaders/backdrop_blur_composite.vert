#version 440

layout(std140, binding = 0) uniform CompositeBuf {
    mat4 mvp;
    vec4 params; // item width, item height, inherited opacity, unused
};

layout(location = 0) out vec2 vUv;
layout(location = 1) flat out float vOpacity;

void main()
{
    vec2 p = vec2(float(gl_VertexIndex & 1), float((gl_VertexIndex >> 1) & 1));
    vUv = p;
    vOpacity = params.z;
    gl_Position = mvp * vec4(p * params.xy, 0.0, 1.0);
}
