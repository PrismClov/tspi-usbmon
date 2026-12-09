// SPDX-License-Identifier: MIT
Texture2D<float4> current : register(t0);
Texture2D<float4> previous : register(t1);
RWByteAddressBuffer changed : register(u0);

// One thread compares a tile. Moving video usually differs at its first pixel.
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint width, height;
    current.GetDimensions(width, height);
    uint2 first = id.xy * 16;
    uint2 end = min(first + 16, uint2(width, height));
    for (uint y = first.y; y < end.y; ++y) {
        for (uint x = first.x; x < end.x; ++x) {
            int3 p = int3(x, y, 0);
            if (any(current.Load(p) != previous.Load(p))) {
                uint ignored;
                changed.InterlockedOr(0, 1, ignored);
                return;
            }
        }
    }
}
