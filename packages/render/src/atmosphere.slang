// The render package's physical atmosphere, a Slang module ('import atmosphere;'):
// Hillaire's "A Scalable and Production Ready Sky and Atmosphere Rendering
// Technique" (EGSR 2020), which the industry uses (Unreal's SkyAtmosphere,
// Frostbite). It has no entry points: the compute shaders that build its four
// tables are atmospheretables.slang's, and atmosphere.cone drives them.
//
// THE FOUR TABLES (RGBA16F, all per unit of sun illuminance at the top of the
// atmosphere, because half floats cannot hold the aureole's 1e5 nits; the
// functions below multiply by the sun's illuminance 'sunTop'):
// - transmittance (256 x 64): the air's transmittance from a height towards
//   the top, by (height, cosine of the zenith angle), Bruneton's mapping;
// - multiple scattering (32 x 32): Hillaire's second and later orders,
//   isotropically, by (cosine of the sun's zenith angle, height);
// - sky view (192 x 108): the sky's radiance seen from the viewer's height,
//   by (view zenith, azimuth from the sun), the horizon at the middle row;
// - aerial perspective (32 x 32 x 32): for a ray from the viewer, the light
//   scattered in towards the viewer and the mean transmittance (alpha) over a
//   distance, by (azimuth from the sun, view elevation, distance). It does not
//   depend on a camera, so a fog or a far hill looks it up with
//   (direction, distance) alone.
// The first two change only when the air's constants change; the last two when
// the sun or the viewer's height does.
//
// UNITS. Inside, lengths are kilometres, the planet's centre is the origin and
// y is up (the viewer is at (0, bottom radius + height, 0)); the functions at
// the bottom take directions with y up as everywhere in render, and distances
// in metres. Radiance is nits and illuminance lux, linear Rec. 709 RGB (render's
// convention, renderframe.slang): multiply what you write by the frame's
// exposure.
//
// EARTH'S VALUES (atmosphere.cone's defaults, packed into AtmosphereParams):
// Hillaire's paper: planet 6360 km, top 6460 km; Rayleigh scattering
// (5.802, 13.558, 33.1) e-3 per km, scale height 8 km; Mie scale height 1.2 km,
// phase g 0.8 (Cornette-Shanks); ozone absorption (0.650, 1.881, 0.085) e-3
// per km in a layer that peaks at 25 km. Bruneton's: the Mie single-scattering
// albedo 0.9. The aerosol is given by its optical depth at 550 nm, so its
// extinction is that over the Mie scale height.

static const float ATM_PI = 3.14159265358979;

struct AtmosphereParams {
    float4 planet;         // x the planet's radius, km; y the top's radius, km; z the sun's angular radius, radians; w the night floor, nits
    float4 rayleigh;       // rgb scattering per km; w 1 / scale height, per km
    float4 mie;            // x scattering per km; y extinction per km; z the phase's g; w 1 / scale height, per km
    float4 ozone;          // rgb absorption per km where the density is 1 (already times the ozone amount)
    float4 ground;         // rgb the ground's albedo
    float4 sunTop;         // rgb the sun's illuminance above the atmosphere, lux
    float4 sun;            // xyz towards the sun (y up), unit
    float4 view;           // x the viewer's height above the ground, km
};

static const int TRANSMITTANCE_W = 256;
static const int TRANSMITTANCE_H = 64;
static const int MULTISCATTER_N = 32;
static const int SKYVIEW_W = 192;
static const int SKYVIEW_H = 108;
static const int AERIAL_N = 32;
static const float AERIAL_FAR_KM = 64.0;
// The lowest the viewer is taken to be: a metre or two above the ground, so the
// horizon is a little below the middle of the table, never degenerate
static const float VIEWER_MIN_KM = 0.002;

float fromUnitToSubUvs(float u, float resolution) { return (u + 0.5 / resolution) * (resolution / (resolution + 1.0)); }
float fromSubUvsToUnit(float u, float resolution) { return (u - 0.5 / resolution) * (resolution / (resolution - 1.0)); }

float safeSqrt(float x) { return sqrt(max(x, 0.0)); }

float rayleighPhase(float cosTheta) { return 3.0 / (16.0 * ATM_PI) * (1.0 + cosTheta * cosTheta); }

// Cornette-Shanks, normalised over the sphere
float miePhase(float g, float cosTheta) {
    float k = 3.0 / (8.0 * ATM_PI) * (1.0 - g * g) / (2.0 + g * g);
    return k * (1.0 + cosTheta * cosTheta) / pow(max(1.0 + g * g - 2.0 * g * cosTheta, 1.0e-4), 1.5);
}

// The nearest positive distance along a ray ('origin' to 'dir', unit) to the
// sphere of 'radius' at the origin; -1 for none
float raySphereNearest(float3 origin, float3 dir, float radius) {
    float b = dot(origin, dir);
    float c = dot(origin, origin) - radius * radius;
    float disc = b * b - c;
    if (disc < 0.0) return -1.0;
    float s = sqrt(disc);
    float t0 = -b - s;
    float t1 = -b + s;
    if (t0 > 0.0) return t0;
    if (t1 > 0.0) return t1;
    return -1.0;
}

// The air at height 'h' km: Rayleigh and Mie scattering and the whole extinction
void sampleMedium(AtmosphereParams p, float h, out float3 rayScat, out float mieScat, out float3 extinction) {
    float rd = exp(-h * p.rayleigh.w);
    float md = exp(-h * p.mie.w);
    float od = max(0.0, h < 25.0 ? h * 0.0666667 - 0.6666667 : -0.0666667 * h + 2.6666667);
    rayScat = p.rayleigh.rgb * rd;
    mieScat = p.mie.x * md;
    extinction = rayScat + p.mie.y * md + p.ozone.rgb * od;
}

// The share of the sun's disc above the planet's limb, seen from radius 'r' in
// the direction whose cosine to the local up is 'sunCos': 1 above, 0 below, and
// smooth across the sun's own width, so a setting sun goes dark smoothly
float sunVisible(AtmosphereParams p, float r, float sunCos) {
    float cosHorizon = -safeSqrt(1.0 - (p.planet.x * p.planet.x) / (r * r));
    float angle = acos(clamp(sunCos, -1.0, 1.0));
    float horizon = acos(clamp(cosHorizon, -1.0, 1.0));
    float x = saturate(0.5 + (horizon - angle) / (2.0 * max(p.planet.z, 1.0e-4)));
    return x * x * (3.0 - 2.0 * x);
}

// ---- the transmittance table ----

void uvToTransmittanceParams(AtmosphereParams p, float2 uv, out float viewHeight, out float viewZenithCos) {
    float bottom = p.planet.x;
    float top = p.planet.y;
    float H = safeSqrt(top * top - bottom * bottom);
    float rho = H * uv.y;
    viewHeight = sqrt(rho * rho + bottom * bottom);
    float dMin = top - viewHeight;
    float dMax = rho + H;
    float d = dMin + uv.x * (dMax - dMin);
    viewZenithCos = d <= 0.0 ? 1.0 : clamp((H * H - rho * rho - d * d) / (2.0 * viewHeight * d), -1.0, 1.0);
}

float2 transmittanceParamsToUv(AtmosphereParams p, float viewHeight, float viewZenithCos) {
    float bottom = p.planet.x;
    float top = p.planet.y;
    float H = safeSqrt(top * top - bottom * bottom);
    float rho = safeSqrt(viewHeight * viewHeight - bottom * bottom);
    float disc = viewHeight * viewHeight * (viewZenithCos * viewZenithCos - 1.0) + top * top;
    float d = max(0.0, -viewHeight * viewZenithCos + safeSqrt(disc));
    float dMin = top - viewHeight;
    float dMax = rho + H;
    return saturate(float2((d - dMin) / max(dMax - dMin, 1.0e-6), rho / H));
}

// The transmittance from radius 'r' towards the top at 'cosZenith' to the vertical
float3 transmittanceLookup(AtmosphereParams p, Texture2D<float4> table, SamplerState s, float r, float cosZenith) {
    float2 uv = transmittanceParamsToUv(p, max(r, p.planet.x), cosZenith);
    return table.SampleLevel(s, uv, 0).rgb;
}

// What a transmittance-table texel holds: the optical depth along the ray to the top, exponentiated
float3 integrateTransmittance(AtmosphereParams p, float viewHeight, float viewZenithCos) {
    float3 pos = float3(0.0, viewHeight, 0.0);
    float3 dir = float3(safeSqrt(1.0 - viewZenithCos * viewZenithCos), viewZenithCos, 0.0);
    float tMax = raySphereNearest(pos, dir, p.planet.y);
    float3 depth = float3(0.0, 0.0, 0.0);
    // Steps that begin small (the air is thick near the ground), sampled at their middles
    const int N = 64;
    for (int i = 0; i < N; i++) {
        float u0 = float(i) / float(N);
        float u1 = float(i + 1) / float(N);
        float t0 = u0 * u0 * tMax;
        float t1 = u1 * u1 * tMax;
        float h = length(pos + dir * (0.5 * (t0 + t1))) - p.planet.x;
        float3 rs; float ms; float3 ext;
        sampleMedium(p, max(h, 0.0), rs, ms, ext);
        depth += ext * (t1 - t0);
    }
    return exp(-depth);
}

// ---- the multiple-scattering table ----

float2 multiScatterUv(AtmosphereParams p, float sunCos, float r) {
    float2 uv = saturate(float2(sunCos * 0.5 + 0.5, (r - p.planet.x) / (p.planet.y - p.planet.x)));
    return float2(fromUnitToSubUvs(uv.x, MULTISCATTER_N), fromUnitToSubUvs(uv.y, MULTISCATTER_N));
}

// ---- the sky-view table ----

float2 skyViewParamsToUv(AtmosphereParams p, bool intersectGround, float viewZenithCos, float lightViewCos, float viewHeight) {
    float bottom = p.planet.x;
    float vHorizon = safeSqrt(viewHeight * viewHeight - bottom * bottom);
    float cosBeta = vHorizon / viewHeight;
    float beta = acos(clamp(cosBeta, -1.0, 1.0));
    float zenithHorizonAngle = ATM_PI - beta;
    float2 uv;
    float angle = acos(clamp(viewZenithCos, -1.0, 1.0));
    if (!intersectGround) {
        float coord = angle / zenithHorizonAngle;
        coord = 1.0 - coord;
        coord = sqrt(saturate(coord));
        coord = 1.0 - coord;
        uv.y = coord * 0.5;
    } else {
        float coord = (angle - zenithHorizonAngle) / beta;
        coord = sqrt(saturate(coord));
        uv.y = coord * 0.5 + 0.5;
    }
    uv.x = sqrt(saturate(-lightViewCos * 0.5 + 0.5));
    return float2(fromUnitToSubUvs(uv.x, SKYVIEW_W), fromUnitToSubUvs(uv.y, SKYVIEW_H));
}

void skyViewUvToParams(AtmosphereParams p, float viewHeight, float2 uvIn, out float viewZenithCos, out float lightViewCos) {
    float2 uv = float2(fromSubUvsToUnit(uvIn.x, SKYVIEW_W), fromSubUvsToUnit(uvIn.y, SKYVIEW_H));
    float bottom = p.planet.x;
    float vHorizon = safeSqrt(viewHeight * viewHeight - bottom * bottom);
    float cosBeta = vHorizon / viewHeight;
    float beta = acos(clamp(cosBeta, -1.0, 1.0));
    float zenithHorizonAngle = ATM_PI - beta;
    if (uv.y < 0.5) {
        float coord = 2.0 * uv.y;
        coord = 1.0 - coord;
        coord *= coord;
        coord = 1.0 - coord;
        viewZenithCos = cos(zenithHorizonAngle * coord);
    } else {
        float coord = uv.y * 2.0 - 1.0;
        coord *= coord;
        viewZenithCos = cos(zenithHorizonAngle + beta * coord);
    }
    float coordX = uv.x * uv.x;
    lightViewCos = -(coordX * 2.0 - 1.0);
}

// The cosine of the azimuth between the sun and 'dir' (both y up), from the horizontal parts
float azimuthCos(float3 dir, float3 sun) {
    float2 hv = dir.xz;
    float2 hs = sun.xz;
    float lv = length(hv);
    float ls = length(hs);
    if (lv < 1.0e-5 || ls < 1.0e-5) return 1.0;
    return dot(hv, hs) / (lv * ls);
}

// ---- the scattering integral, shared by the sky view, the aerial table and the multiple-scattering table ----

// The radiance (per unit sun illuminance) scattered in towards 'pos' along 'dir' as far as the top, the ground
// or 'tMaxCap', and the transmittance left. 'ms' adds the multiple-scattering table's light.
float3 integrateScattering(AtmosphereParams p, Texture2D<float4> tTable, Texture2D<float4> msTable, SamplerState s,
                           float3 pos, float3 dir, float3 sunDir, float tMaxCap, int samples, bool withGround,
                           out float3 throughput) {
    float bottom = p.planet.x;
    throughput = float3(1.0, 1.0, 1.0);
    float tTop = raySphereNearest(pos, dir, p.planet.y);
    if (tTop <= 0.0) return float3(0.0, 0.0, 0.0);
    float tGround = raySphereNearest(pos, dir, bottom);
    bool hitsGround = tGround > 0.0 && tGround < tTop;
    float tMax = hitsGround ? tGround : tTop;
    if (tMaxCap < tMax) { tMax = tMaxCap; hitsGround = false; }
    float cosTheta = dot(sunDir, dir);
    float phaseR = rayleighPhase(cosTheta);
    float phaseM = miePhase(p.mie.z, cosTheta);
    float3 L = float3(0.0, 0.0, 0.0);
    for (int i = 0; i < samples; i++) {
        float t0 = float(i) / float(samples);
        float t1 = float(i + 1) / float(samples);
        t0 = t0 * t0 * tMax;
        t1 = (i + 1 >= samples) ? tMax : t1 * t1 * tMax;
        float dt = t1 - t0;
        float t = t0 + dt * 0.3;
        float3 P = pos + dir * t;
        float r = length(P);
        float3 rs; float ms; float3 ext;
        sampleMedium(p, max(r - bottom, 0.0), rs, ms, ext);
        float3 stepT = exp(-ext * dt);
        float sunCos = dot(P / r, sunDir);
        float3 tSun = transmittanceLookup(p, tTable, s, r, sunCos);
        float vis = sunVisible(p, r, sunCos);
        float3 scat = rs + float3(ms, ms, ms);
        float3 multi = msTable.SampleLevel(s, multiScatterUv(p, sunCos, r), 0).rgb;
        float3 S = vis * tSun * (rs * phaseR + ms * phaseM) + multi * scat;
        float3 Sint = (S - S * stepT) / max(ext, float3(1.0e-9, 1.0e-9, 1.0e-9));
        L += throughput * Sint;
        throughput *= stepT;
    }
    if (hitsGround && withGround) {
        float3 P = pos + dir * tMax;
        float r = length(P);
        float sunCos = dot(P / r, sunDir);
        float3 tSun = transmittanceLookup(p, tTable, s, r, sunCos);
        float vis = sunVisible(p, r, sunCos);
        float nDotL = saturate(sunCos);
        L += throughput * tSun * (vis * nDotL / ATM_PI) * p.ground.rgb;
    }
    return L;
}

// ---- for a shader that draws with the tables (nits, lux; y up; metres) ----

// The viewer's radius, km
float atmosphereViewerRadius(AtmosphereParams p) { return p.planet.x + max(p.view.x, VIEWER_MIN_KM); }

// The sky's radiance in nits looking along 'dir' from the viewer: the sky view table (built for the sun and the
// height the parameters hold), the ground below the horizon as the sun lights it through the air, and the night floor
float3 atmosphereSkyRadiance(AtmosphereParams p, Texture2D<float4> skyView, SamplerState s, float3 dir) {
    float3 d = normalize(dir);
    float r = atmosphereViewerRadius(p);
    float lightViewCos = azimuthCos(d, p.sun.xyz);
    // The ground below the horizon: the table's lower half; the angle where it begins depends on the height
    float horizonCos = -safeSqrt(1.0 - (p.planet.x * p.planet.x) / (r * r));
    bool belowHorizon = d.y < horizonCos;
    float2 uv = skyViewParamsToUv(p, belowHorizon, d.y, lightViewCos, r);
    float3 unitLuminance = skyView.SampleLevel(s, uv, 0).rgb;
    float3 night = p.planet.w * float3(0.7, 0.9, 1.4);
    return max(unitLuminance, float3(0.0, 0.0, 0.0)) * p.sunTop.rgb + night;
}

// The sun's transmittance to the viewer: the share of its light through the air, and what the planet leaves of its disc
float3 atmosphereSunTransmittance(AtmosphereParams p, Texture2D<float4> tTable, SamplerState s) {
    float r = atmosphereViewerRadius(p);
    float sunCos = p.sun.y;
    return transmittanceLookup(p, tTable, s, r, sunCos) * sunVisible(p, r, sunCos);
}

// The sun's illuminance at the viewer, lux, on a surface facing the sun
float3 atmosphereSunIlluminance(AtmosphereParams p, Texture2D<float4> tTable, SamplerState s) {
    return p.sunTop.rgb * atmosphereSunTransmittance(p, tTable, s);
}

// The aerial perspective along 'dir' (unit, y up) for 'meters': rgb the radiance scattered in towards the viewer, nits,
// and a the mean transmittance (a thing 'meters' away is its colour times a, plus rgb)
float4 atmosphereAerial(AtmosphereParams p, Texture3D<float4> aerial, SamplerState s, float3 dir, float meters) {
    float3 d = normalize(dir);
    float lightViewCos = azimuthCos(d, p.sun.xyz);
    float x = sqrt(saturate(-lightViewCos * 0.5 + 0.5));
    float y = (sign(d.y) * sqrt(abs(d.y)) + 1.0) * 0.5;
    float k = sqrt(saturate(meters * 0.001 / AERIAL_FAR_KM));
    float nearFade = saturate(k * float(AERIAL_N));
    float w = max(k - 0.5 / float(AERIAL_N), 0.0);
    float4 v = aerial.SampleLevel(s, float3(fromUnitToSubUvs(x, AERIAL_N), fromUnitToSubUvs(y, AERIAL_N), w), 0);
    return float4(max(v.rgb, float3(0.0, 0.0, 0.0)) * p.sunTop.rgb * nearFade, lerp(1.0, v.a, nearFade));
}
