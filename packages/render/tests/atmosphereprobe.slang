// The atmosphere test's probe (atmosphere.cone, the test, says what it checks): for
// each query it reads the sky, the aerial perspective, the sun's transmittance and
// the sun's illuminance from the tables, exactly as a shader that draws with the
// atmosphere does, and writes them to a storage buffer for the test to read.
// Compiled ahead of time to atmosphereprobe.spv by tools/shaders/shaders.py.
//
// A query is two float4s: (a direction y up, a distance in metres) and (a sun
// direction y up, unused). A result is four float4s: the sky's radiance, the
// aerial perspective, the sun's transmittance, the sun's illuminance.

import atmosphere;

[[vk::binding(0, 0)]] ConstantBuffer<AtmosphereParams> params;
[[vk::binding(1, 0)]] Texture2D<float4> transmittanceTable;
[[vk::binding(2, 0)]] Texture2D<float4> skyViewTable;
[[vk::binding(3, 0)]] Texture3D<float4> aerialTable;
[[vk::binding(5, 0)]] SamplerState linearClamp;
[[vk::binding(6, 0)]] StructuredBuffer<float4> queries;
[[vk::binding(7, 0)]] RWStructuredBuffer<float4> results;

[shader("compute")]
[numthreads(64, 1, 1)]
void probeMain(uint3 id : SV_DispatchThreadID) {
    uint n; uint stride;
    queries.GetDimensions(n, stride);
    uint i = id.x;
    if (i * 2 + 1 >= n) return;
    float4 q = queries[i * 2];
    float4 s = queries[i * 2 + 1];
    AtmosphereParams p = params;
    results[i * 4] = float4(atmosphereSkyRadiance(p, skyViewTable, linearClamp, q.xyz), 0.0);
    results[i * 4 + 1] = atmosphereAerial(p, aerialTable, linearClamp, q.xyz, q.w);
    p.sun = float4(normalize(s.xyz), 0.0);
    results[i * 4 + 2] = float4(atmosphereSunTransmittance(p, transmittanceTable, linearClamp), 0.0);
    results[i * 4 + 3] = float4(atmosphereSunIlluminance(p, transmittanceTable, linearClamp), 0.0);
}
