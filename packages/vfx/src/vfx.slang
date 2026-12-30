// The vfx package's stateless particle evaluation, for shaders: the same
// names, and the same arithmetic in the same order, as emitter.cone, so that
// the CPU and the GPU agree (tests/parity.cone checks it on a real GPU). A
// shader reaches it with 'import vfx;'. It is a module, with no entry points:
// tools/shaders/shaders.py compiles the shaders that import it, not it alone.
//
// A particle is a pure function of its emitter's parameters, its spawn index,
// its age and where the emitter was when it was born: nothing is stored,
// nothing is simulated. Every random number is an integer hash of (event seed,
// layer seed, spawn index), from the noise package's PCG.
//
// A shader binds a VfxBlock. It hands 'params' (by value) and the particle's
// VfxBirth to particleAt: vfxStill's for an emitter with no poses, else that
// with the two poses vfxSegment names.
//
// Compile what imports it with slangc's '-fp-mode precise' (a shader says so
// with a '// slangc: -fp-mode precise' line), so that no driver fuses a
// multiply and an add where the CPU rounds twice.

import noise;

// An emitter bound to its event, as emitter.cone's EmitterParams packs it:
// 40 words of 4, 640 bytes
struct EmitterParams {
    float4 column[4];   // the event's placement, local to world, by columns
    float4 timing;      // elapsed (s) from the birth of particle counts.y, the spawn interval (1 / rate), lifetime, lifetime jitter
    float4 launch;      // spawn shape, its radius, the cosine of the spread, speed
    float4 motion;      // speed jitter, drag (1/s), stretch (s), size jitter
    float4 gravity;     // the constant acceleration (world), buoyancy at birth (m/s^2, up)
    float4 heat;        // cooling (1/s), wobble (m/s), wobble rate (rad/s), trail time (s)
    float4 sizes;       // size at birth, size at death, 1 / fade-in fraction, 1 / fade-out fraction
    float4 colors[8];   // the colour curve's keys: linear rgb, intensity
    float4 colorAt[2];  // each key's fraction of life
    float4 colorInv[2]; // 1 / each span between keys
    float4 sizeValues[2];   // the size curve's keys
    float4 sizeAt[2];
    float4 sizeInv[2];
    float4 birth;       // when the burst was born, swirl speed, swirl drift, inherit (1 or 0)
    float4 look;        // soft edge (m), picture columns, rows, how many poses
    uint4 seeds;        // event seed, layer seed, first spawn index drawn, how many
    uint4 counts;       // the burst's size, the index born at time 0, colour keys, size keys (0: none)
    float4 poseAt[8];   // each pose's time
};

// Where the emitter was at a time: its placement's columns
struct VfxPose {
    float4 column[4];
};

// The uniform buffer: the parameters, then the poses in use
struct VfxBlock {
    EmitterParams params;
    VfxPose poses[32];
};

// Where the emitter was when a particle was born: between two poses
struct VfxBirth {
    VfxPose a;
    VfxPose b;
    float blend;        // how far from a to b
    float perSecond;    // the emitter's speed inherited: (b - a) times this
};

static const float VFX_TAU = 6.28318530717958647692;
static const uint VFX_SHAPE_DISC = 1u;
static const uint VFX_SHAPE_SPHERE = 2u;
static const float VFX_SWIRL_SCALE = 1.25;
static const float VFX_SWIRL_DRIFT = 0.25;
static const int VFX_SWIRL_PERIOD = 64;
static const uint VFX_SWIRL_STEPS = 4u;

// What a particle is at an age
struct Particle {
    float3 position;
    float3 velocity;
    float size;
    float4 color;       // linear rgb, and the intensity it is drawn with
    float life;         // its age over its lifetime: 0 at birth, 1 at death
    float alive;        // 1 when its age is in [0, lifetime), else 0
};

// The integral of e^(-r s) over s from 0 to t: (1 - e^(-r t)) / r, its
// series where r t is small
float vfxDecay1(float r, float t) {
    float x = r * t;
    if (x < 0.001) {
        return t * (1.0 - x * 0.5 + x * x * 0.16666667);
    }
    return (1.0 - exp(0.0 - x)) / r;
}

// The integral of vfxDecay1 over t: (t - vfxDecay1(r, t)) / r, its series
// where r t is small
float vfxDecay2(float r, float t) {
    float x = r * t;
    if (x < 0.05) {
        return t * t * (0.5 - x * 0.16666667 + x * x * 0.041666668);
    }
    return (t - vfxDecay1(r, t)) / r;
}

// From 'a' to 'b' by 's' (written out, as the Cone side writes it)
float4 vfxMix(float4 a, float4 b, float s) {
    return a + (b - a) * s;
}

// A point (w 1) or a direction (w 0) carried by a pose's columns
float3 vfxPlace(VfxPose pose, float3 p, float w) {
    return pose.column[0].xyz * p.x + pose.column[1].xyz * p.y + pose.column[2].xyz * p.z + pose.column[3].xyz * w;
}

// The birth of a particle of an emitter with no poses
VfxBirth vfxStill(EmitterParams e) {
    VfxBirth birth;
    birth.a.column = e.column;
    birth.b.column = e.column;
    birth.blend = 0.0;
    birth.perSecond = 0.0;
    return birth;
}

// When particle 'index' was born, on the clock of 'timing.x'
float vfxBorn(EmitterParams e, uint index) {
    if (index < e.counts.x) {
        return e.birth.x;
    }
    return float(int(index - e.counts.y)) * e.timing.y;
}

// Particle 'index's age at the emitter's elapsed time
float vfxAge(EmitterParams e, uint index) {
    return e.timing.x - vfxBorn(e, index);
}

// For an emitter with poses: the two that particle 'index' was born between,
// and into 'birth' how far from one to the other and its inherited speed
uint2 vfxSegment(EmitterParams e, uint index, inout VfxBirth birth) {
    uint count = uint(e.look.w);
    float born = vfxBorn(e, index);
    uint lo = 0u;
    uint hi = count - 1u;
    while (hi - lo > 1u) {
        uint mid = (lo + hi) / 2u;
        if (born >= e.poseAt[mid / 4u][mid % 4u]) { lo = mid; } else { hi = mid; }
    }
    uint next = min(lo + 1u, count - 1u);
    float from = e.poseAt[lo / 4u][lo % 4u];
    float dt = e.poseAt[next / 4u][next % 4u] - from;
    if (dt > 0.0) {
        birth.blend = clamp((born - from) / dt, 0.0, 1.0);
        birth.perSecond = e.birth.w / dt;
    }
    return uint2(lo, next);
}

// Where the closed form has a particle born at 'p0' with 'v0' at 't' seconds
// of age
float3 vfxPath(EmitterParams e, float3 p0, float3 v0, float phase, float t) {
    float k = e.motion.y;
    float c = e.heat.x;
    float b = e.gravity.w;
    float3 g = e.gravity.xyz;
    float f1 = vfxDecay1(k, t);
    float f2 = vfxDecay2(k, t);
    float lift = b / (k - c);
    float rise = lift * (vfxDecay1(c, t) - f1);
    float3 position = p0 + v0 * f1 + g * f2;
    position.y = position.y + rise;
    float angle = e.heat.z * t + phase;
    float reach = e.heat.y * t;
    position.x = position.x + reach * cos(angle);
    position.z = position.z + reach * sin(angle);
    return position;
}

// The swirl's velocity field at 'x' and 'time', for a speed of 1
float3 vfxCurl(EmitterParams e, uint4 seed, float3 x, float time) {
    float tau = e.birth.z + time * VFX_SWIRL_DRIFT;
    tau = tau - floor(tau / float(VFX_SWIRL_PERIOD)) * float(VFX_SWIRL_PERIOD);
    float3 q = x * VFX_SWIRL_SCALE;
    float3 a = gradient3Periodic(float3(q.x, q.y + tau, q.z), VFX_SWIRL_PERIOD, seed.x).d;
    float3 b = gradient3Periodic(float3(q.x, q.y, q.z + tau), VFX_SWIRL_PERIOD, seed.y).d;
    float3 c = gradient3Periodic(float3(q.x + tau, q.y, q.z), VFX_SWIRL_PERIOD, seed.z).d;
    return float3(c.y - b.z, a.z - c.x, b.x - a.y);
}

// Particle 'index' of the emitter 'e', born at 'birth', at 'age' seconds
Particle particleAt(EmitterParams e, VfxBirth birth, uint index, float age) {
    uint4 h1 = pcg4d(uint4(index, e.seeds.x, e.seeds.y, 0u));
    uint4 h2 = pcg4d(uint4(index, e.seeds.x, e.seeds.y, 1u));
    float lifetime = e.timing.z * (1.0 + e.timing.w * toSigned(h1.x));
    float speed = e.launch.w * (1.0 + e.motion.x * toSigned(h1.y));

    // The launch direction: uniform in the cone about local +y
    float cosTheta = 1.0 - toUnit(h1.z) * (1.0 - e.launch.z);
    float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    float phi = VFX_TAU * toUnit(h1.w);
    float3 direction = float3(sinTheta * cos(phi), cosTheta, sinTheta * sin(phi));

    // Where it is born, in the emitter's frame
    float3 start = float3(0.0, 0.0, 0.0);
    uint shape = uint(e.launch.x);
    if (shape == VFX_SHAPE_DISC) {
        float r = e.launch.y * sqrt(toUnit(h2.x));
        float psi = VFX_TAU * toUnit(h2.y);
        start = float3(r * cos(psi), 0.0, r * sin(psi));
    } else if (shape == VFX_SHAPE_SPHERE) {
        float z = toSigned(h2.x);
        float ring = sqrt(max(0.0, 1.0 - z * z));
        float psi = VFX_TAU * toUnit(h2.y);
        start = float3(ring * cos(psi), z, ring * sin(psi)) * e.launch.y;
    }

    // And in the world: by the placement, or by where the emitter was then
    float born = vfxBorn(e, index);
    float3 p0 = vfxPlace(birth.a, start, 1.0);
    float3 v0 = vfxPlace(birth.a, direction * speed, 0.0);
    if (e.look.w > 0.0) {
        float3 pb = vfxPlace(birth.b, start, 1.0);
        float3 vb = vfxPlace(birth.b, direction * speed, 0.0);
        v0 = v0 + (vb - v0) * birth.blend + (pb - p0) * birth.perSecond;
        p0 = p0 + (pb - p0) * birth.blend;
    }

    // The closed form
    float t = max(age, 0.0);
    float k = e.motion.y;
    float c = e.heat.x;
    float b = e.gravity.w;
    float3 g = e.gravity.xyz;
    float f1 = vfxDecay1(k, t);
    float lift = b / (k - c);
    float riseSpeed = lift * (exp(0.0 - c * t) - exp(0.0 - k * t));
    float phase = VFX_TAU * toUnit(h2.z);
    float3 position = vfxPath(e, p0, v0, phase, t);
    float3 velocity = v0 * exp(0.0 - k * t) + g * f1;
    velocity.y = velocity.y + riseSpeed;
    float angle = e.heat.z * t + phase;
    float ca = cos(angle);
    float sa = sin(angle);
    float reach = e.heat.y * t;
    velocity.x = velocity.x + e.heat.y * ca - reach * e.heat.z * sa;
    velocity.z = velocity.z + e.heat.y * sa + reach * e.heat.z * ca;

    // The swirl: the particle carried by the field along its path
    if (e.birth.y != 0.0) {
        uint4 seed = pcg4d(uint4(e.seeds.x, e.seeds.y, 0u, 2u));
        float3 carried = float3(0.0, 0.0, 0.0);
        float step = t * 0.25;
        for (uint n = 0u; n < VFX_SWIRL_STEPS; n++) {
            float at = (float(n) + 0.5) * step;
            float3 x = vfxPath(e, p0, v0, phase, at) + carried;
            carried = carried + vfxCurl(e, seed, x, born + at) * (e.birth.y * step);
        }
        position = position + carried;
        velocity = velocity + vfxCurl(e, seed, position, born + t) * e.birth.y;
    }

    // Colour and size over life
    float life = t / lifetime;
    float4 color = e.colors[0];
    uint lastColor = e.counts.z - 1u;
    [ForceUnroll]
    for (int i = 0; i < 8; i++) {
        float from = e.colorAt[i / 4][i % 4];
        if (life >= from) {
            if (uint(i) < lastColor) {
                color = vfxMix(e.colors[i], e.colors[min(i + 1, 7)], (life - from) * e.colorInv[i / 4][i % 4]);
            } else if (uint(i) == lastColor) {
                color = e.colors[i];
            }
        }
    }
    float fade = 1.0;
    if (e.sizes.z > 0.0) { fade = min(fade, life * e.sizes.z); }
    if (e.sizes.w > 0.0) { fade = min(fade, (1.0 - life) * e.sizes.w); }
    color.w = color.w * max(fade, 0.0);
    float width = e.sizes.x + (e.sizes.y - e.sizes.x) * life;
    if (e.counts.w > 0u) {
        width = e.sizeValues[0][0];
        uint lastSize = e.counts.w - 1u;
        [ForceUnroll]
        for (int i = 0; i < 8; i++) {
            float from = e.sizeAt[i / 4][i % 4];
            float value = e.sizeValues[i / 4][i % 4];
            int next = min(i + 1, 7);
            if (life >= from) {
                if (uint(i) < lastSize) {
                    width = value + (e.sizeValues[next / 4][next % 4] - value) * ((life - from) * e.sizeInv[i / 4][i % 4]);
                } else if (uint(i) == lastSize) {
                    width = value;
                }
            }
        }
    }
    float size = width * (1.0 + e.motion.w * toSigned(h2.w));

    Particle q;
    q.position = position;
    q.velocity = velocity;
    q.size = size;
    q.color = color;
    q.life = life;
    q.alive = (age >= 0.0 && age < lifetime) ? 1.0 : 0.0;
    return q;
}

// Particle 'index' of an emitter with no poses, at 'age' seconds
Particle particleAt(EmitterParams e, uint index, float age) {
    return particleAt(e, vfxStill(e), index, age);
}

// The same at the elapsed time the emitter was bound at
Particle particleNow(EmitterParams e, uint index) {
    return particleAt(e, index, vfxAge(e, index));
}
