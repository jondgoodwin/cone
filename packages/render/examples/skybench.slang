// skybench.cone's shaders: a sky drawn into a storage image, two ways, for timing and
// for pictures. 'preethamMain' draws the island's sky (analyticdaylight's
// daySkyRadiance, per pixel); 'atmosphereMain' draws render's atmosphere from its
// sky-view table; 'sceneMain' draws a plain ground, a far hill and the sky behind them
// with the atmosphere's aerial perspective, or with none ('cam2.y' is 0). Each pixel
// is exposed ('cam.w') and tone-mapped (a plain filmic curve, then the sRGB curve) to
// an 8-bit image, so the same pass is what is timed and what is shown.
//
// Compiled ahead of time to skybench.spv by tools/shaders/shaders.py.

import atmosphere;
import analyticdaylight;

struct BenchParams {
    DaySkyParams day;
    float4 cam;     // x width, y height, z tan(half the vertical field of view), w exposure
    float4 cam2;    // x the view's pitch up, radians; y 1 for the aerial perspective; z the hill's distance, m; w the view's yaw, radians
};

[[vk::binding(0, 0)]] ConstantBuffer<AtmosphereParams> atm;
[[vk::binding(1, 0)]] Texture2D<float4> transmittanceTable;
[[vk::binding(2, 0)]] Texture2D<float4> skyViewTable;
[[vk::binding(3, 0)]] Texture3D<float4> aerialTable;
[[vk::binding(4, 0)]] ConstantBuffer<BenchParams> bench;
[[vk::binding(5, 0)]] SamplerState linearClamp;
[[vk::binding(8, 0)]] [format("rgba8")] WTexture2D<float4> image;

// The view's direction at a pixel: looking along +z, pitched up by cam2.x, then turned about y by cam2.w (so
// that yaw = atan2(x, z) of a direction looks at it)
float3 viewDirection(uint2 id) {
    float2 uv = (float2(id) + 0.5) / bench.cam.xy;
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float aspect = bench.cam.x / bench.cam.y;
    float3 v = normalize(float3(ndc.x * aspect * bench.cam.z, ndc.y * bench.cam.z, 1.0));
    float c = cos(bench.cam2.x);
    float s = sin(bench.cam2.x);
    float3 w = float3(v.x, v.y * c + v.z * s, v.z * c - v.y * s);
    float cy = cos(bench.cam2.w);
    float sy = sin(bench.cam2.w);
    return float3(w.x * cy + w.z * sy, w.y, w.z * cy - w.x * sy);
}

float3 srgb(float3 x) {
    float3 lo = x * 12.92;
    float3 hi = 1.055 * pow(max(x, float3(0.0, 0.0, 0.0)), float3(1.0 / 2.4)) - 0.055;
    return float3(x.r <= 0.0031308 ? lo.r : hi.r, x.g <= 0.0031308 ? lo.g : hi.g, x.b <= 0.0031308 ? lo.b : hi.b);
}

// Hable's filmic curve, exposed
float3 filmic(float3 x) {
    float3 y = max(x, float3(0.0, 0.0, 0.0));
    float3 t = (y * (y * 0.15 + 0.05) + 0.004) / (y * (y * 0.15 + 0.5) + 0.06) - 0.0667;
    return saturate(t * 1.3);
}

void put(uint2 id, float3 radiance) {
    float3 c = srgb(filmic(radiance * bench.cam.w));
    image.Store(id, float4(c, 1.0));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void preethamMain(uint3 id : SV_DispatchThreadID) {
    if (float(id.x) >= bench.cam.x || float(id.y) >= bench.cam.y) return;
    float3 dir = viewDirection(id.xy);
    put(id.xy, daySkyRadiance(dir, bench.day));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void atmosphereMain(uint3 id : SV_DispatchThreadID) {
    if (float(id.x) >= bench.cam.x || float(id.y) >= bench.cam.y) return;
    float3 dir = viewDirection(id.xy);
    put(id.xy, atmosphereSkyRadiance(atm, skyViewTable, linearClamp, dir));
}

// A ground plane at the viewer's feet and a hill (a half ellipsoid) 'cam2.z' metres ahead, grey, lit by the sun
// through the air and by the sky's ambient, then dimmed and tinted by the air between if 'cam2.y' is 1
[shader("compute")]
[numthreads(8, 8, 1)]
void sceneMain(uint3 id : SV_DispatchThreadID) {
    if (float(id.x) >= bench.cam.x || float(id.y) >= bench.cam.y) return;
    float3 dir = viewDirection(id.xy);
    float3 color = atmosphereSkyRadiance(atm, skyViewTable, linearClamp, dir);
    float3 sun = atm.sun.xyz;
    float3 sunLux = atmosphereSunIlluminance(atm, transmittanceTable, linearClamp);
    float3 ambient = atmosphereSkyRadiance(atm, skyViewTable, linearClamp, float3(0.0, 1.0, 0.0)) * 3.14159;
    float eye = 1.7;
    float hitT = -1.0;
    float3 normal = float3(0.0, 1.0, 0.0);
    float3 albedo = float3(0.25, 0.28, 0.2);
    // the ground
    if (dir.y < -0.0001) { hitT = -eye / dir.y; }
    // the hill: an ellipsoid of radii (4000, 900, 3000) m, centre 'cam2.z' ahead on the ground
    float3 centre = bench.cam2.z * float3(sin(bench.cam2.w), 0.0, cos(bench.cam2.w));
    float3 radii = float3(4000.0, 900.0, 3000.0);
    float3 o = (float3(0.0, eye, 0.0) - centre) / radii;
    float3 d = dir / radii;
    float a = dot(d, d);
    float b = dot(o, d);
    float c2 = dot(o, o) - 1.0;
    float disc = b * b - a * c2;
    if (disc > 0.0) {
        float t = (-b - sqrt(disc)) / a;
        if (t > 0.0 && (hitT < 0.0 || t < hitT)) {
            float3 p = (float3(0.0, eye, 0.0) + dir * t - centre) / radii;
            if (p.y >= 0.0) {
                hitT = t;
                normal = normalize(p / radii);
                albedo = float3(0.16, 0.2, 0.14);
            }
        }
    }
    if (hitT > 0.0) {
        float3 surface = albedo / 3.14159 * (sunLux * max(dot(normal, sun), 0.0) + ambient * (0.5 + 0.5 * normal.y));
        color = surface;
        if (bench.cam2.y > 0.5) {
            float4 ap = atmosphereAerial(atm, aerialTable, linearClamp, dir, hitT);
            color = surface * ap.a + ap.rgb;
        }
    }
    put(id.xy, color);
}
