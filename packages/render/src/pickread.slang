// The render package's pick pass (pick.cone), read back: the depths of its
// one row of pixels, one a thing, copied into a storage buffer. Compiled
// ahead of time to pickread.spv by tools/shaders/shaders.py and embedded in
// pick.cone.

[[vk::binding(0, 0)]] Texture2D<float> depth;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> depths;

[shader("compute")]
[numthreads(16, 1, 1)]
void readDepths(uint3 id : SV_DispatchThreadID) {
    depths[id.x] = depth.Load(int3(int(id.x), 0, 0));
}
