// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

struct Raster {
    float4 position [[position]];
    float2 uv;
};
struct Positions { float2 xy[3]; };
constant bool flip_x [[function_constant(7)]];

vertex Raster x285_vs(uint vid [[vertex_id]], constant Positions &vertices [[buffer(0)]]) {
    float2 pos = vertices.xy[vid];
    float2 uv = pos * 0.5f + 0.5f;
    if (flip_x) uv.x = 1.0f - uv.x;
    return {float4(pos, 0.0f, 1.0f), uv};
}

fragment float4 x285_fs(Raster in [[stage_in]], texture2d<float> source [[texture(0)]],
                        sampler nearest [[sampler(0)]]) {
    float4 color = source.sample(nearest, in.uv);
    return flip_x ? color.bgra : color;
}
