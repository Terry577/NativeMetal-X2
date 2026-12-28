// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;
struct Vertex { float4 position [[position]]; float2 uv; };
struct Geometry { float2 p[3]; };
vertex Vertex x2_vertex(uint index [[vertex_id]], constant Geometry &g [[buffer(0)]]) {
    float2 p = g.p[index];
    return {float4(p, 0, 1), p * float2(0.5, -0.5) + 0.5};
}
fragment float4 x2_color(constant float4 &color [[buffer(0)]]) { return color; }
fragment float4 x2_sample(Vertex v [[stage_in]], texture2d<float> src [[texture(0)]],
                          sampler point [[sampler(0)]]) {
    return src.sample(point, v.uv);
}
fragment float4 x2_swap(Vertex v [[stage_in]], texture2d<float> src [[texture(0)]],
                        sampler point [[sampler(0)]]) {
    return src.sample(point, v.uv).bgra;
}
struct Pair { float4 unused [[color(0)]]; float4 active [[color(1)]]; };
fragment Pair x2_hole(constant float4 &color [[buffer(0)]]) {
    return {float4(1, 0, 1, 1), color};
}
