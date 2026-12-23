// The render package's atmosphere tables, built by compute (atmosphere.cone drives
// them): the four tables atmosphere.slang describes. Compiled by
// tools/shaders/shaders.py and embedded in atmosphere.cone.
//
// Group 0, by entry point:
//   transmittanceMain:  0 the parameters, 8 the transmittance table (written)
//   multiScatterMain:   0, 1 the transmittance table, 5 the sampler, 8 the multiple-scattering table (written)
//   skyViewMain:        0, 1, 2 the multiple-scattering table, 5, 8 the sky-view table (written)
//   aerialMain:         0, 1, 2, 5, 9 the aerial-perspective table (written)

import atmosphere;

[[vk::binding(0, 0)]] ConstantBuffer<AtmosphereParams> atmosphere;
[[vk::binding(1, 0)]] Texture2D<float4> transmittanceTable;
[[vk::binding(2, 0)]] Texture2D<float4> multiScatterTable;
[[vk::binding(5, 0)]] SamplerState linearClamp;
[[vk::binding(8, 0)]] [format("rgba16f")] WTexture2D<float4> table2D;
[[vk::binding(9, 0)]] [format("rgba16f")] WTexture3D<float4> table3D;

[shader("compute")]
[numthreads(8, 8, 1)]
void transmittanceMain(uint3 id : SV_DispatchThreadID) {
    if (id.x >= uint(TRANSMITTANCE_W) || id.y >= uint(TRANSMITTANCE_H)) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(TRANSMITTANCE_W, TRANSMITTANCE_H);
    float viewHeight; float viewZenithCos;
    uvToTransmittanceParams(atmosphere, uv, viewHeight, viewZenithCos);
    table2D.Store(id.xy, float4(integrateTransmittance(atmosphere, viewHeight, viewZenithCos), 1.0));
}

groupshared float3 sharedMulti[64];
groupshared float3 sharedLight[64];

// One texel per workgroup of 64 invocations, each a direction over the sphere: the light isotropically
// scattered once more from the sun's first scattering (L) and the transfer of a scattering event into
// the next (f), summed over the sphere; the table holds L / (1 - f), the geometric series of all the orders
[shader("compute")]
[numthreads(1, 1, 64)]
void multiScatterMain(uint3 id : SV_DispatchThreadID, uint3 tid : SV_GroupThreadID) {
    float2 uv = (float2(id.xy) + 0.5) / float(MULTISCATTER_N);
    uv = float2(fromSubUvsToUnit(uv.x, MULTISCATTER_N), fromSubUvsToUnit(uv.y, MULTISCATTER_N));
    float sunCos = uv.x * 2.0 - 1.0;
    float3 sunDir = float3(safeSqrt(1.0 - sunCos * sunCos), sunCos, 0.0);
    float viewHeight = atmosphere.planet.x + saturate(uv.y) * (atmosphere.planet.y - atmosphere.planet.x - 0.01) + 0.005;
    float3 pos = float3(0.0, viewHeight, 0.0);

    // 64 directions, evenly over the sphere
    float i = 0.5 + float(tid.z / 8);
    float j = 0.5 + float(tid.z % 8);
    float2 sv = float2(i, j) / 8.0;
    float theta = acos(1.0 - 2.0 * sv.x);
    float phi = 2.0 * ATM_PI * sv.y;
    float3 dir = float3(cos(phi) * sin(theta), cos(theta), sin(phi) * sin(theta));

    float bottom = atmosphere.planet.x;
    float tTop = raySphereNearest(pos, dir, atmosphere.planet.y);
    float tGround = raySphereNearest(pos, dir, bottom);
    bool hitsGround = tGround > 0.0 && tGround < tTop;
    float tMax = hitsGround ? tGround : tTop;
    const int N = 20;
    float3 throughput = float3(1.0, 1.0, 1.0);
    float3 L = float3(0.0, 0.0, 0.0);
    float3 f = float3(0.0, 0.0, 0.0);
    float uniformPhase = 1.0 / (4.0 * ATM_PI);
    for (int s = 0; s < N; s++) {
        float t0 = float(s) / float(N);
        float t1 = float(s + 1) / float(N);
        t0 = t0 * t0 * tMax;
        t1 = (s + 1 >= N) ? tMax : t1 * t1 * tMax;
        float dt = t1 - t0;
        float t = t0 + dt * 0.3;
        float3 P = pos + dir * t;
        float r = length(P);
        float3 rs; float ms; float3 ext;
        sampleMedium(atmosphere, max(r - bottom, 0.0), rs, ms, ext);
        float3 scat = rs + float3(ms, ms, ms);
        float3 stepT = exp(-ext * dt);
        float sc = dot(P / r, sunDir);
        float3 tSun = transmittanceLookup(atmosphere, transmittanceTable, linearClamp, r, sc);
        float vis = sunVisible(atmosphere, r, sc);
        float3 S = vis * tSun * scat * uniformPhase;
        float3 Sint = (S - S * stepT) / max(ext, float3(1.0e-9, 1.0e-9, 1.0e-9));
        L += throughput * Sint;
        f += throughput * (scat - scat * stepT) / max(ext, float3(1.0e-9, 1.0e-9, 1.0e-9));
        throughput *= stepT;
    }
    if (hitsGround) {
        float3 P = pos + dir * tMax;
        float r = length(P);
        float sc = dot(P / r, sunDir);
        float3 tSun = transmittanceLookup(atmosphere, transmittanceTable, linearClamp, r, sc);
        // The light the ground reflects in is scattered on by the isotropic phase, as the air's is
        L += throughput * tSun * (sunVisible(atmosphere, r, sc) * saturate(sc) / ATM_PI) * atmosphere.ground.rgb * uniformPhase;
    }
    sharedMulti[tid.z] = f;
    sharedLight[tid.z] = L;
    GroupMemoryBarrierWithGroupSync();
    // The reduction, 64 to 1, in a fixed order
    for (uint stride = 32; stride > 0; stride >>= 1) {
        if (tid.z < stride) {
            sharedMulti[tid.z] += sharedMulti[tid.z + stride];
            sharedLight[tid.z] += sharedLight[tid.z + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (tid.z == 0) {
        // The mean over the sphere of the transfer; the light is the sphere's integral (4 pi times its mean)
        float3 transfer = sharedMulti[0] / 64.0;
        float3 light = sharedLight[0] * (4.0 * ATM_PI / 64.0);
        table2D.Store(id.xy, float4(light / (1.0 - transfer), 1.0));
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void skyViewMain(uint3 id : SV_DispatchThreadID) {
    if (id.x >= uint(SKYVIEW_W) || id.y >= uint(SKYVIEW_H)) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(SKYVIEW_W, SKYVIEW_H);
    float viewHeight = atmosphereViewerRadius(atmosphere);
    float viewZenithCos; float lightViewCos;
    skyViewUvToParams(atmosphere, viewHeight, uv, viewZenithCos, lightViewCos);
    float sunCos = atmosphere.sun.y;
    float3 sunDir = float3(safeSqrt(1.0 - sunCos * sunCos), sunCos, 0.0);
    float sinZ = safeSqrt(1.0 - viewZenithCos * viewZenithCos);
    float3 dir = float3(sinZ * lightViewCos, viewZenithCos, sinZ * safeSqrt(1.0 - lightViewCos * lightViewCos));
    float3 throughput;
    float3 L = integrateScattering(atmosphere, transmittanceTable, multiScatterTable, linearClamp, float3(0.0, viewHeight, 0.0),
        dir, sunDir, 1.0e9, 32, true, throughput);
    table2D.Store(id.xy, float4(L, 1.0));
}

[shader("compute")]
[numthreads(4, 4, 4)]
void aerialMain(uint3 id : SV_DispatchThreadID) {
    if (id.x >= uint(AERIAL_N) || id.y >= uint(AERIAL_N) || id.z >= uint(AERIAL_N)) return;
    float3 uvw = (float3(id) + 0.5) / float(AERIAL_N);
    float ux = fromSubUvsToUnit(uvw.x, AERIAL_N);
    float uy = fromSubUvsToUnit(uvw.y, AERIAL_N);
    float lightViewCos = 1.0 - 2.0 * ux * ux;
    float sy = uy * 2.0 - 1.0;
    float viewZenithCos = sign(sy) * sy * sy;
    float k = float(id.z + 1) / float(AERIAL_N);
    float distanceKm = AERIAL_FAR_KM * k * k;
    float viewHeight = atmosphereViewerRadius(atmosphere);
    float sunCos = atmosphere.sun.y;
    float3 sunDir = float3(safeSqrt(1.0 - sunCos * sunCos), sunCos, 0.0);
    float sinZ = safeSqrt(1.0 - viewZenithCos * viewZenithCos);
    float3 dir = float3(sinZ * lightViewCos, viewZenithCos, sinZ * safeSqrt(1.0 - lightViewCos * lightViewCos));
    float3 throughput;
    float3 L = integrateScattering(atmosphere, transmittanceTable, multiScatterTable, linearClamp, float3(0.0, viewHeight, 0.0),
        dir, sunDir, distanceKm, 8 + int(id.z) / 2, false, throughput);
    table3D.Store(id, float4(L, (throughput.r + throughput.g + throughput.b) / 3.0));
}
