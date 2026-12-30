// The vfx package's particle renderers: glowing sprites and ribbon trails,
// drawn additively into the HDR frame after the opaque scene (depth tested
// against it, not written) and before bloom and tone mapping, so what is
// bright glows, and smoke, drawn over what is behind it. Compiled ahead of
// time to sprites.spv by tools/shaders/shaders.py and embedded in
// renderer.cone.
//
// Nothing is read from a vertex buffer and nothing is stored per particle:
// instance i of a draw is particle (first + i) of its emitter, evaluated
// where it is drawn by vfx.slang's particleAt, and the vertex index says
// which corner (of the quad, or of which segment of the trail).
//
// Group 0 is the frame's (the camera); group 1 the emitter's parameters and
// its picture; group 2, for soft smoke, the scene's depth.
//
// slangc: -fp-mode precise

import vfx;

struct Frame {
    float4x4 viewProjection;
    float4 cameraPosition;
    float4 cameraUp;            // the camera's up, in the world
    float4x4 inverseViewProjection;
    float4 viewport;            // the target's width and height, in pixels
};

[[vk::binding(0, 0)]] ConstantBuffer<Frame> frame;
[[vk::binding(0, 1)]] ConstantBuffer<VfxBlock> emitter;
[[vk::binding(1, 1)]] Texture2D<float4> picture;       // 1 x 1 white with no picture
[[vk::binding(2, 1)]] SamplerState pictureSampler;
[[vk::binding(0, 2)]] Texture2D<float> sceneDepth;

// The segments of a ribbon trail
static const uint TRAIL_SEGMENTS = 8u;

struct VertexOutput {
    float4 position : SV_Position;
    float2 corner;              // in [-1, 1]: across, along
    float4 color;               // linear rgb times intensity
    float2 uv;                  // in the picture
    nointerpolation float2 look;    // 1 when the picture is drawn, the soft edge (m)
    float3 world;
};

// A quad's corner, two triangles: (-1, -1), (1, -1), (1, 1), (-1, -1), (1, 1), (-1, 1)
float2 quadCorner(uint v) {
    float x = (v == 1u || v == 2u || v == 4u) ? 1.0 : -1.0;
    float y = (v == 2u || v == 4u || v == 5u) ? 1.0 : -1.0;
    return float2(x, y);
}

// Where nothing is drawn: every corner the same point, outside the view
VertexOutput nothing() {
    VertexOutput o;
    o.position = float4(2.0, 2.0, 2.0, 1.0);
    o.corner = float2(0.0, 0.0);
    o.color = float4(0.0, 0.0, 0.0, 0.0);
    o.uv = float2(0.0, 0.0);
    o.look = float2(0.0, 0.0);
    o.world = float3(0.0, 0.0, 0.0);
    return o;
}

// Where the emitter was when particle 'index' was born
VfxBirth birthOf(uint index) {
    VfxBirth birth = vfxStill(emitter.params);
    if (emitter.params.look.w > 0.0) {
        uint2 at = vfxSegment(emitter.params, index, birth);
        birth.a = emitter.poses[at.x];
        birth.b = emitter.poses[at.y];
    }
    return birth;
}

// Where 'corner' of the quad is in the picture: of a sheet, the frame a
// particle of this life has reached, its rows read from the top, from the
// middle of its edge texels, so that sampling takes nothing of the frames
// beside it
float2 pictureAt(float2 corner, float life) {
    float columns = emitter.params.look.y;
    float rows = emitter.params.look.z;
    float2 within = float2(corner.x * 0.5 + 0.5, 0.5 - corner.y * 0.5);
    if (columns <= 0.0) { return within; }
    float width;
    float height;
    picture.GetDimensions(width, height);
    float2 inset = min(0.5 * float2(columns, rows) / float2(width, height), 0.5);
    within = lerp(inset, 1.0 - inset, within);
    float shown = min(floor(life * columns * rows), columns * rows - 1.0);
    float row = floor((shown + 0.5) / columns);
    return (float2(shown - row * columns, row) + within) / float2(columns, rows);
}

// A sprite facing the camera, stretched along the particle's motion across
// the view: as long as its size plus the way it moves in 'stretch' seconds,
// its head at the particle
VertexOutput spriteQuad(uint vid, uint iid, bool smoke) {
    if (iid >= emitter.params.seeds.w) { return nothing(); }
    uint index = emitter.params.seeds.z + iid;
    Particle q = particleAt(emitter.params, birthOf(index), index, vfxAge(emitter.params, index));
    if (q.alive == 0.0 || q.color.w <= 0.0) { return nothing(); }
    float3 toCamera = normalize(frame.cameraPosition.xyz - q.position);
    float3 across = q.velocity - toCamera * dot(q.velocity, toCamera);
    float speed = length(across);
    float streak = speed * emitter.params.motion.z;
    float3 axis = frame.cameraUp.xyz;
    if (streak > 0.0001 * q.size) { axis = across / speed; }
    float3 side = normalize(cross(axis, toCamera));
    float2 c = quadCorner(vid);
    float half = 0.5 * q.size;
    float3 middle = q.position - axis * (0.5 * streak);
    float3 p = middle + side * (c.x * half) + axis * (c.y * (half + 0.5 * streak));
    VertexOutput o;
    o.position = mul(frame.viewProjection, float4(p, 1.0));
    o.corner = c;
    // Glow: light to add. Smoke: the colour, with its opacity beside it
    o.color = smoke ? float4(q.color.xyz, q.color.w) : float4(q.color.xyz * q.color.w, 1.0);
    o.uv = pictureAt(c, q.life);
    o.look = float2(emitter.params.look.y > 0.0 ? 1.0 : 0.0, emitter.params.look.x);
    o.world = p;
    return o;
}

[shader("vertex")]
VertexOutput spriteVertex(uint vid : SV_VulkanVertexID, uint iid : SV_VulkanInstanceID) {
    return spriteQuad(vid, iid, false);
}

// A puff of smoke: the same quad, drawn over what is behind it (see
// smokeFragment), not as light added
[shader("vertex")]
VertexOutput smokeVertex(uint vid : SV_VulkanVertexID, uint iid : SV_VulkanInstanceID) {
    return spriteQuad(vid, iid, true);
}

// A ribbon trail: the particle's own path over the last 'trail time'
// seconds, TRAIL_SEGMENTS quads facing the camera, as wide as the particle
// at its head and narrowing to nothing at its tail, dimming as it goes. A
// picture is not drawn on a trail
[shader("vertex")]
VertexOutput trailVertex(uint vid : SV_VulkanVertexID, uint iid : SV_VulkanInstanceID) {
    if (iid >= emitter.params.seeds.w) { return nothing(); }
    uint index = emitter.params.seeds.z + iid;
    float age = vfxAge(emitter.params, index);
    VfxBirth birth = birthOf(index);
    Particle head = particleAt(emitter.params, birth, index, age);
    if (head.alive == 0.0 || head.color.w <= 0.0) { return nothing(); }
    uint segment = vid / 6u;
    float2 c = quadCorner(vid % 6u);
    // This corner's end of its segment: 0 the head, 1 the tail
    float along = (float(segment) + (c.y > 0.0 ? 0.0 : 1.0)) / float(TRAIL_SEGMENTS);
    float back = max(age - along * emitter.params.heat.w, 0.0);
    Particle q = particleAt(emitter.params, birth, index, back);
    float3 toCamera = normalize(frame.cameraPosition.xyz - q.position);
    float3 direction = q.velocity;
    if (dot(direction, direction) < 1e-12) { direction = frame.cameraUp.xyz; }
    float3 side = normalize(cross(direction, toCamera));
    float width = 0.5 * head.size * (1.0 - along);
    float3 p = q.position + side * (c.x * width);
    VertexOutput o;
    o.position = mul(frame.viewProjection, float4(p, 1.0));
    o.corner = float2(c.x, 0.0);
    o.color = float4(head.color.xyz * (head.color.w * (1.0 - along)), 1.0);
    o.uv = float2(0.0, 0.0);
    o.look = float2(0.0, 0.0);
    o.world = p;
    return o;
}

// A soft glow: brightest at the middle, falling to nothing at the edge, or
// the picture's colour and opacity in place of that fall-off
[shader("fragment")]
float4 glowFragment(VertexOutput input) : SV_Target {
    float4 texel = picture.Sample(pictureSampler, input.uv);
    if (input.look.x > 0.5) {
        return float4(input.color.xyz * texel.xyz * texel.w, 0.0);
    }
    float r2 = dot(input.corner, input.corner);
    float glow = max(1.0 - r2, 0.0);
    glow = glow * glow;
    return float4(input.color.xyz * glow, 0.0);
}

// A puff of smoke: a soft round disc of the particle's colour whose opacity
// is its alpha (the colour key's alpha, at most 1) falling off to the edge,
// or the picture, premultiplied for blending ONE, ONE_MINUS_SRC_ALPHA. Smoke
// is dark or pale against what is behind it, so it is drawn over it, not
// added to it. 'fade' is how much of it shows.
float4 puff(VertexOutput input, float fade) {
    float4 texel = picture.Sample(pictureSampler, input.uv);
    float r2 = dot(input.corner, input.corner);
    float soft = max(1.0 - r2, 0.0);
    soft = soft * soft * (3.0 - 2.0 * soft);
    float3 color = input.color.xyz;
    if (input.look.x > 0.5) {
        color = color * texel.xyz;
        soft = texel.w;
    }
    float a = clamp(input.color.w, 0.0, 1.0) * soft * fade;
    return float4(color * a, a);
}

[shader("fragment")]
float4 smokeFragment(VertexOutput input) : SV_Target {
    return puff(input, 1.0);
}

// The same with a soft edge, in a pass with no depth attachment: the depth
// test is made here, and the puff fades as it nears what is behind it, by
// how much farther from the eye that is than this point of the puff
[shader("fragment")]
float4 softSmokeFragment(VertexOutput input) : SV_Target {
    float depth = sceneDepth.Load(int3(int2(input.position.xy), 0));
    if (input.position.z > depth) { discard; }
    float fade = 1.0;
    if (depth < 1.0) {
        float2 at = input.position.xy / frame.viewport.xy;
        float4 h = mul(frame.inverseViewProjection, float4(at.x * 2.0 - 1.0, 1.0 - at.y * 2.0, depth, 1.0));
        float3 behind = h.xyz / h.w;
        float gap = length(behind - frame.cameraPosition.xyz) - length(input.world - frame.cameraPosition.xyz);
        fade = saturate(gap / input.look.y);
    }
    return puff(input, fade);
}
