// The render package's hair, a custom pipeline (hair.cone): many fine strands made on the GPU from a few guides, lit by a
// hair lobe. Compiled by tools/shaders/shaders.py and embedded in hair.cone.
//
// WHAT IT TAKES IN is a GUIDE FIELD, not a mesh: an r32float texture with a row for each guide (hair.cone's contract and
// strandflow's writeGuides: [seed, widthScale, P, 0] then P points of position xyz and frame normal xyz). The mesh it draws
// holds only ids: a vertex's position is (guide, child, 2 * point + side), the strand being a ribbon of K points a side.
//
// THE VERTEX STAGE makes the strand: the guide is sampled at u * (its length less a jitter) by a Catmull-Rom spline through its
// points, the frame carried along by lerp and orthogonalised against the tangent, and the child is put at an offset in that
// frame, all from hashes of (seed, guide, child) so the same input gives the same bits:
//   - a LOCK: a point of a disc about the guide, its radius tapering toward the tip so locks come to points;
//   - a STRAY (a share of the children): an offset growing as u squared along the length, flyaways and tufts;
//   - FRIZZ: a small sine wander in the frame, growing with u;
//   - a BRAID (one material mode): three bundles of children at phases a third of a turn apart, weaving about the guide.
// The ribbon is then expanded in clip space, facing the camera, at least 'minPixels' wide; where the strand is thinner than that
// it keeps the width and fades by the fraction of coverage it has (the fragment stage dithers it away: alpha to coverage
// where there is MSAA, which the gpu package does not have, so here a stable threshold that TAA resolves).
//
// THE FRAGMENT STAGE is Kajiya and Kay's hair (1989) in Scheuermann's form ("Hair Rendering and Shading", GDC 2004): the
// diffuse is sin(T, L), a primary highlight white, shifted along the strand by the lock's normal, and a second tinted by the
// hair's colour, shifted the other way and by a noise of the child, plus a cheap transmission term for light behind, a darkening
// by depth in the lock (the child's disc radius) as self-shadowing, and the scene's sun shadow map. Lighting convention as
// renderframe.slang's.

import renderframe;
import shadowing;

// Interleaved gradient noise (Jimenez, 2014), as fxcommon.slang has it
float hairPixelNoise(float2 pixel) {
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

struct Params {
    float4 shape;       // x levelScale (a coarser level's strands are this much thicker), y points a child K, z seed, w lock radius (m)
    float4 strand;      // x width at the root (m), y width at the tip over the root's, z least width (pixels), w length jitter
    float4 stray;       // x share of strays, y their reach (m), z frizz amplitude (m), w frizz turns along the child
    float4 braid;       // x 1 for a braid, y its radius (m), z its turns for each guide point, w unused
    float4 rootColor;   // rgb, w the darkening at the root (0 to 1)
    float4 tipColor;    // rgb, w the variation of colour from child to child (0 to 1)
    float4 lobe;        // x primary exponent, y secondary exponent, z primary shift, w secondary shift
    float4 lobe2;       // x primary strength, y secondary strength, z transmission, w darkening by depth in the lock
    float4 misc;        // x ambient scale, y 1 when the sun's shadow map is looked up
};

[[vk::binding(0, 1)]] ConstantBuffer<Params> params;
[[vk::binding(1, 1)]] Texture2D<float> guides;
[[vk::binding(2, 1)]] SamplerState unused;

struct VertexInput {
    float3 id : POSITION;        // guide, child, 2 * point + side
};

struct VertexOutput {
    float4 position : SV_Position;
    float3 world : TEXCOORD0;
    float3 tangent : TEXCOORD1;
    float3 outward : TEXCOORD2;          // the way the child lies out of its lock (for the highlight's shift)
    float4 color : TEXCOORD3;            // rgb, a the coverage (0 to 1)
    float4 extra : TEXCOORD4;            // x depth in the lock (0 on the outside, 1 in the core), y u, z the child's hash, w its dither
};

uint pcg(uint v) {
    uint s = v * 747796405u + 2891336453u;
    uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}

float h01(uint key, uint salt) {
    return float(pcg(key ^ (salt * 2654435761u)) >> 8u) * (1.0 / 16777216.0);
}

float gf(int x, int g) {
    return guides.Load(int3(x, g, 0));
}

float3 gpos(int g, int j) {
    int x = 4 + 6 * j;
    return float3(gf(x, g), gf(x + 1, g), gf(x + 2, g));
}

float3 gnrm(int g, int j) {
    int x = 7 + 6 * j;
    return float3(gf(x, g), gf(x + 1, g), gf(x + 2, g));
}

[shader("vertex")]
VertexOutput vertexMain(VertexInput input, uint instance : SV_VulkanInstanceID) {
    VertexOutput o;
    o.position = float4(2.0, 2.0, 2.0, 1.0);
    o.world = float3(0.0, 0.0, 0.0);
    o.tangent = float3(0.0, 1.0, 0.0);
    o.outward = float3(0.0, 0.0, 1.0);
    o.color = float4(0.0, 0.0, 0.0, 0.0);
    o.extra = float4(0.0, 0.0, 0.0, 0.0);
    Instance inst = instances[instance];

    int g = int(input.id.x + 0.5);
    int child = int(input.id.y + 0.5);
    int idz = int(input.id.z + 0.5);
    int k = idz >> 1;
    float side = (idz & 1) == 0 ? -1.0 : 1.0;
    int points = int(gf(2, g));
    if (points < 2) {
        return o;
    }
    uint guideSeed = uint(gf(0, g));
    float widthScale = gf(1, g);
    uint key = pcg(guideSeed * 7919u + uint(g) * 104729u + uint(child) * 1299709u + uint(params.shape.z));
    float u = float(k) / max(params.shape.y - 1.0, 1.0);

    // The child's length, and where on the guide it stands
    float lengthJitter = params.strand.w * h01(key, 1u);
    float s = u * (1.0 - lengthJitter) * float(points - 1);
    int i = min(int(floor(s)), points - 2);
    float t = s - float(i);
    float3 p0 = gpos(g, max(i - 1, 0));
    float3 p1 = gpos(g, i);
    float3 p2 = gpos(g, i + 1);
    float3 p3 = gpos(g, min(i + 2, points - 1));
    float t2 = t * t;
    float t3 = t2 * t;
    // Catmull-Rom and its derivative
    float3 pos = 0.5 * ((2.0 * p1) + (-p0 + p2) * t + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2 + (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3);
    float3 dpos = 0.5 * ((-p0 + p2) + (2.0 * (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3)) * t + (3.0 * (-p0 + 3.0 * p1 - 3.0 * p2 + p3)) * t2);
    float3 tang = normalize(dpos + float3(0.0, 1e-7, 0.0));
    float3 n = lerp(gnrm(g, i), gnrm(g, i + 1), t);
    n = n - tang * dot(tang, n);
    n = normalize(n + float3(1e-7, 0.0, 0.0));
    float3 b = cross(tang, n);

    // The child's offset
    float h1 = h01(key, 2u);
    float angle = 6.2831853 * h01(key, 3u);
    float lockR = params.shape.w * sqrt(h1) * lerp(1.0, 0.12, u);
    float3 dir = n * cos(angle) + b * sin(angle);
    float3 off = dir * lockR;
    float depth = saturate(1.0 - sqrt(h1));
    float3 outward = dir;
    if (params.braid.x > 0.5) {
        float phase = 6.2831853 * (float(child % 3) / 3.0 + s * params.braid.z);
        float3 weave = (n * cos(phase) + b * (0.45 * sin(phase))) * params.braid.y;
        off += weave;
        outward = normalize(weave + dir * 0.001);
        depth = depth * 0.5 + 0.5 * (0.5 + 0.5 * sin(phase));
    }
    float strayShare = params.stray.x;
    if (h01(key, 4u) < strayShare) {
        float3 sdir = normalize(n * (2.0 * h01(key, 5u) - 1.0) + b * (2.0 * h01(key, 6u) - 1.0) + tang * (0.4 * h01(key, 7u)) + float3(1e-5, 0.0, 0.0));
        off += sdir * (params.stray.y * (0.35 + h01(key, 8u)) * u * u);
        outward = sdir;
        depth = 0.0;
    }
    float frizz = params.stray.z * u;
    float fp = params.stray.w * u + h01(key, 9u);
    off += (n * sin(6.2831853 * fp) + b * cos(6.2831853 * (fp * 1.37 + h01(key, 10u)))) * frizz;

    float3 model = pos + off;
    float3 world = mul(inst.model, float4(model, 1.0)).xyz;
    float3 tangentWorld = normalize(mul((float3x3)inst.model, tang));
    float3 outwardWorld = normalize(mul((float3x3)inst.model, outward) + float3(1e-6, 0.0, 0.0));

    // The ribbon: camera facing, at least minPixels wide
    float4 clip0 = mul(frame.viewProjection, float4(world, 1.0));
    float4 clipT = mul(frame.viewProjection, float4(world + tangentWorld * 0.01, 1.0));
    float2 viewport = frame.viewport.xy;
    float2 dirPx = (clipT.xy / clipT.w - clip0.xy / clip0.w) * viewport;
    float lenPx = length(dirPx);
    dirPx = lenPx > 1e-4 ? dirPx / lenPx : float2(0.0, 1.0);
    float2 perp = float2(-dirPx.y, dirPx.x);
    float proj11 = length(float3(frame.viewProjection[1][0], frame.viewProjection[1][1], frame.viewProjection[1][2]));
    float pxPerMeter = 0.5 * viewport.y * proj11 / max(clip0.w, 1e-4);
    float widthM = params.strand.x * widthScale * lerp(1.0, params.strand.y, u) * params.shape.x;
    float widthPx = widthM * pxPerMeter;
    float usePx = max(widthPx, params.strand.z);
    float coverage = saturate(widthPx / usePx);
    float2 ndcOff = perp * (side * 0.5 * usePx) * 2.0 / viewport;
    o.position = float4(clip0.xy + ndcOff * clip0.w, clip0.z, clip0.w);
    o.world = world;
    o.tangent = tangentWorld;
    o.outward = outwardWorld;
    float variation = (h01(key, 11u) - 0.5) * 2.0 * params.tipColor.w;
    float3 color = lerp(params.rootColor.rgb, params.tipColor.rgb, smoothstep(0.0, 1.0, u));
    color *= 1.0 + variation;
    color *= lerp(1.0 - params.rootColor.w, 1.0, smoothstep(0.0, 0.25, u));
    o.color = float4(color * inst.tint.rgb, coverage);
    o.extra = float4(depth, u, h01(key, 12u), h01(key, 13u));
    return o;
}

// The sine of the angle between a and b, and a highlight along the strand: Kajiya and Kay's
float strandSpec(float3 t, float3 v, float3 l, float3 shiftDir, float shift, float exponent) {
    float3 ts = normalize(t + shiftDir * shift);
    float3 h = normalize(v + l);
    float th = dot(ts, h);
    float sinTH = sqrt(saturate(1.0 - th * th));
    float atten = smoothstep(-1.0, 0.0, th);
    return atten * pow(sinTH, exponent);
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target {
    float3 t = normalize(input.tangent);
    float3 outward = normalize(input.outward);
    float3 v = normalize(frame.cameraPosition.xyz - input.world);
    float3 l = frame.lightDirection.xyz;
    float depth = input.extra.x;

    // The sun's shadow map, before any discard (it takes derivatives)
    float visible = 1.0;
    if (params.misc.y > 0.5) {
        visible = sunVisibility(input.world, outward, l, input.position.xy);
    }

    // Kajiya-Kay diffuse
    float tl = dot(t, l);
    float diffuse = sqrt(saturate(1.0 - tl * tl));
    float3 base = input.color.rgb;
    float lockDark = 1.0 - params.lobe2.w * depth;
    float3 lightColor = frame.lightColor.rgb;
    float3 radiance = base * (diffuse / RENDER_PI) * lightColor * visible * lockDark;

    // Two highlights: the primary white, the secondary tinted and shifted the other way, by a noise of the child
    float noise = input.extra.z - 0.5;
    // (the reflected highlight belongs to light on the viewer's side of the strand; against the light the glow is the
    // transmission term below, tinted by the hair, so the white one fades out when the light is behind the hair)
    float front = smoothstep(-0.6, 0.2, dot(v, l));
    float p1 = front * strandSpec(t, v, l, outward, params.lobe.z, params.lobe.x);
    float p2 = strandSpec(t, v, l, outward, params.lobe.w + 0.25 * noise, params.lobe.y);
    // (the hue of the hair at a strength by how light it is: a dark tail's second highlight is dark, not pale gold)
    float maxc = max(base.r, max(base.g, base.b));
    float3 tint = lerp(float3(1.0, 1.0, 1.0), base / max(maxc, 1e-3), 0.9) * saturate(0.15 + 3.0 * maxc);
    float sparkle = 0.7 + 0.6 * input.extra.z;
    radiance += lightColor * (params.lobe2.x * p1 + params.lobe2.y * sparkle * p2 * tint) * visible * lockDark * (1.0 / RENDER_PI);

    // Light through the hair from behind: wide and soft, by the strand's colour
    float back = saturate(dot(v, -l));
    radiance += base * lightColor * (params.lobe2.z * pow(back, 3.0) * diffuse * (1.0 / RENDER_PI)) * visible;

    // The ambient light, darker deep in the lock and near the root
    radiance += base * frame.ambient.rgb * params.misc.x * lockDark;

    // Fade by coverage: a stable dither (hair thinner than a pixel keeps its width and loses its share of the pixel)
    float coverage = input.color.a;
    if (coverage < 1.0) {
        float threshold = frac(input.extra.w + hairPixelNoise(input.position.xy));
        if (coverage <= threshold) {
            discard;
        }
    }
    return float4(radiance * frame.exposure.x, 1.0);
}
