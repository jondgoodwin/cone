# sdf

Signed distance fields: shapes as functions from a point to its distance
from the surface, negative inside. Cone source in `src/*.cone`; the same
functions, in the same order of operations, for shaders in `src/sdf.slang`.

```cone
import sdf use *;

fn scene(p: Vec3) f32 {
  let body = roundBox(p, Vec3(1., 0.5, 0.5), 0.1);
  let hole = cylinder(rotate(p, turn), 1., 0.3);
  smoothSubtract(body, hole, 0.05)
}

let horn = Horn.make(3.4, 0.34, 0.97, 1.7, 22, 0.12);   // length, base radius, taper, curl, ribs, rib depth
let fine = horn.fluted(40, 0.018, 0.8);                  // flutes, their depth, their twist
let d = horn.distance(p);
let n = normal(&horn, p, 0.001);
```

```slang
// slangc: -fp-mode precise
import sdf;
Horn horn = makeHorn(3.4, 0.34, 0.97, 1.7, 22, 0.12);
Horn fine = fluted(horn, 40, 0.018, 0.8);
float d = horn.distance(p);
float3 n = normal(horn, p, 0.001);
```

`examples/hornmarch.cone` sphere-traces the horn on the GPU, in render's
chitin under the dusk sky (a preview); `examples/hornmesh.cone` meshes it on
the CPU at four levels of detail and draws the mesh in the same chitin, the
same framing; `examples/horn.cone` is the chitin horn's demo: the fluted
horn, meshed, turning under a blue-hour sky on wet ground beside the same
horn in Blinn-Phong, its mesh hashes pinned, its distance and normal
compared with the GPU's (`hornparity.slang`), and a mode that dumps the
video's frames. The meshing is the `sdfmesh` package's (its README), and
on the GPU `sdfmeshgpu`'s.

`sdf` is field maths: values and operations on them, each result of a size
known in advance, nothing allocated, so all of it can run on a GPU. It
imports only `geomath`, `noise` and `libc`. Frames along a curve are kept
by their owner (a `List` on the CPU) and viewed by `PathCurve` and
`CurveCells`; so are many capsules and their grid, viewed by `Capsules`.

## API

Numbers are `f32`, points `geomath`'s `Vec3` (`float3` in Slang), rotations
unit `Quat`s (`float4` x, y, z, w). "Exact" is the Euclidean distance; a
"bound" never exceeds it. Every function says which in its comment.

**Primitives** (`primitive.cone`), at the origin, round ones about y:
`sphere(p, radius)`, `box(p, extent)`, `roundBox(p, extent, radius)`,
`capsule(p, a, b, radius)`, `torus(p, major, minor)`,
`cylinder(p, halfHeight, radius)`, `cone(p, halfHeight, bottom, top)`,
`roundCone(p, bottom, top, height)`, `plane(p, n, offset)`: exact.
`ellipsoid(p, radii)`: Quilez's approximation, not a bound (below).
Placed between given points: `taperedCapsule(p, a, b, ra, rb)` (the hull of
a ball of radius ra at a and one of rb at b) and `triangle(p, a, b, c)` (a
two-sided sheet, no thickness): exact. `membrane(p, a0, a1, b0, b1,
scallop)`, the bilinear patch between two spars, its free edge scalloped
back by `scallop`: exact where its Gauss-Newton steps converge, otherwise
never less than the true distance.

**Operators on distances** (`operator.cone`): `union`, `subtract`,
`intersect`; `smoothUnion(a, b, k)`, `smoothSubtract`, `smoothIntersect`,
Quilez's quadratic smooth minimum normalized so that `k` is the most the
blend swells; `smoothUnionBlend(a, b, k) Blend` with the blend factor
(0 all a's material, 1 all b's); `onion(d, thickness)`, `round(d, radius)`,
`exclusive(a, b)`.

**Operators on the point** (`domain.cone`): `translate(p, offset)`,
`rotate(p, q)` (the point for a shape turned by q), `scalePoint(p, s)` with
`scaleDistance(d, s)` (both are needed, or the field is s-Lipschitz),
`Placement` (position, rotation, uniform scale: `toLocal(p)`,
`distance(d)`), `mirrorX`/`Y`/`Z`, `mirror(p, n, offset)`,
`repeat(p, period)`, `repeatLimited(p, period, limit)` (exact for shapes
symmetric in their cells), `elongate(p, extent)`.

**Fillets** (`fillet.cone`, from hg_sdf, MIT): `unionRound`,
`intersectRound`, `subtractRound`, `unionChamfer`,
`unionColumns(a, b, r, n)`, `unionStairs(a, b, r, n)`, `intersectStairs`,
`subtractStairs`, `pipe`, `groove`, `tongue`, `engrave`.

**Repetition along a curve** (`curve.cone`):

| Name | What it is |
|---|---|
| `Curve` (trait) | `length()`, `nearest(p)` (arc length of the nearest point), `frameAt(s) CurveFrame` |
| `Repeated` (trait) | `repeatedDistance(q, index, u)` (the copy in its frame: x normal, y binormal, z tangent; u from 0 to 1 along), `bound(index, u)` (a ball about the frame's origin holding the copy) |
| `repeatAlong(curve, shape, p, count)` | the exact union of `count` copies at even steps of arc length |
| `Arc.make(length, curl)` | a circular arc from the origin up +y, turning towards +x through `curl` radians; rotation-minimizing frames (binormal +z); `project(p)` (arc length and distance, no trigonometry inside the arc), `point(s)`, `cells(count) ArcCells` |
| `repeatAlongArc(arc, cells, shape, p)` | the same union on an arc, its cells' frames stepped round by rotation, no trigonometry |
| `PathCurve.make(frames, distances)` | a view of a path's frames (`&Array[CurveFrame]`) and their arc lengths (`&Array[f32]`), kept by their owner; for a `sculpt.Path`, `path.curveFrames()` and `path.distances()` (sculpt's rotation-minimizing frames) |
| `curveCellFrame(curve, k, count) CurveFrame` | cell k's frame of `count`, as `repeatAlong` finds it: what an owner keeps, one per cell |
| `curveCells(curve, out)` | every cell's frame written into `out` (`&mut Array[CurveFrame]`), as many cells as it holds |
| `CurveCells` | a view of cells' frames (`frames: &Array[CurveFrame]`), made where the distance is found: `CurveCells(list.view())` |
| `repeatAlongCells(cells, shape, p)` | `repeatAlong` over cells already found: the same bits, no frame found per evaluation |

A copy's size and twist are the shape's own functions of `u` (and of its
index, for hashed variation).

**The horn** (`horn.cone`): `Horn.make(length, baseRadius, taper, curl,
ribs, ribDepth)`, Latham's horn and Raup's unwound shell: an Arc cut into
one cell per rib, each cell a round cone along its chord (radius falling
linearly by `taper` of the base) smooth-unioned with a torus rib as thick as
`ribDepth` of the radius. `distance(p)`, `radiusAt(u)`, `bounds() Aabb3`
(a box holding every cell's ball, for a mesher).
`horn.fluted(count, depth, twist)` grooves `count` flutes along the tube
between the ribs, each `depth` of the radius deep, turning `twist` radians
about the tube from base to tip: the groove is `depth` times the distance
from the chord (up to the radius) times |sin| of half `count` times the
angle about the chord, so the ridges are sharp creases and the grooves
round. It is only added to each cell's tube, so the union's pruning by
bounding balls still holds, and the horn's distance is divided by 1 plus
the groove's steepest slope, so it stays a bound (a conservative one: the
fine flutes' ratio measures 0.75, so a tracer steps short there). Each
evaluation of a fluted horn takes an atan2 and a sin per cell.

**Many capsules** (`capsules.cone`): `Capsules` is a view of tapered
capsules and the grid of buckets that finds them, kept and built by their
owner (morphogen's `CapsuleSet`: `make(blend, reach)`, `add`, `extend`,
`build(cell)`, `view()`). Its slices: capsule i from `a[i]` (radius
`ra[i]`) to `b[i]` (radius `rb[i]`) in chain `chain[i]`, its bounding ball
`centre[i]`, `radius[i]` (`capsuleCentre`, `capsuleBallRadius`); bucket
k's capsules `items[start[k]]` to `items[start[k + 1]]`, the grid's shape a
`CapsuleGrid` (`none()`, or `over(box, cell)`, buckets placed by
`capsuleBox` and `capsuleBucket`); `blend` and `reach`. `distance(p)`;
`distanceAll(p)` asks every capsule, `bounds()`, `cap()` (reach - 12
blend). A chain is the hard union of its capsules, so a strand of segments
end to end has no bulge at its joints; chains are smooth-unioned, so forks
and crossings fuse. At a point with hard union m, the field is the smooth
union, in the order added, of the chains nearer than m + 8 blend, started
from m + 4 blend, held to the cap: a chain at the limit could not change
the union, so the field never jumps as chains come and go, and is
1-Lipschitz, a bound everywhere, between m - 4 blend and m under the cap. A
bucket lists the capsules within `reach` of it; that gives every capsule's
bits wherever m is under reach - 8 blend, and both are held to the cap
elsewhere. Outside the grid's box: the cap plus the distance to the box.
With no grid every capsule is asked. A skeleton of thousands of segments:
a tree, roots, veins, struts. No Slang twin yet.

**Gradient** (`shape.cone`): the `Shape` trait (`distance(p)`),
`gradient(shape, p, h)` (central
differences, six evaluations), `normal(shape, p, h)` (Quilez's tetrahedron,
four).

**Sample grid** (`grid.cone`): `SampleGrid`, where a field is sampled for a
mesher, one plain value of seven 32-bit numbers (`origin`, `cellSize`,
`samplesX`, `samplesY`, `samplesZ`), laid out alike on the CPU and in a GPU
buffer, so a part's own sampling kernel and the mesher, sdfmesh's on the CPU
or sdfmeshgpu's on the GPU, share one declaration. `SampleGrid.covering(box, cellSize)` is the
grid sdfmesh's `surfaceNet` samples `box` on (the box and a cell more each
way); `point(x, y, z)` and `pointOf(i)` (sample i, x fastest) compute a
sample's point as `surfaceNet` does, so a field sampled there gives its
samples, bit for bit, where the field's arithmetic is the same bits;
`index`, `sampleCount`, `cellCount`.

**Exact arithmetic** (`exact.cone`): `divExact(a, b)` and `sqrtExact(x)`,
IEEE's correctly rounded division and square root (to nearest even,
subnormals included), made from integer long division and the
digit-by-digit root. Vulkan lets a GPU's own division be 2.5 ulp off and
its square root 1, so GPU code that must give the CPU's bits uses these:
sdfmeshgpu's GPU mesher and the starship's relaxation and normals.
`tests/exact.cone` checks each against the CPU's on 1,000,000 arguments.
Cone only: Slang code has no use for them yet.

**Noise detail** (`detail.cone`, over `noise`):
`displace(d, p, seed, octaves, frequency, amplitude)` adds fBm and is not a
distance; `fbmDetail(d, p, seed, octaves, size)` is Quilez's fBm of
spheres, clipped to a band at the surface and smooth-unioned on, which stays
a bound; `latticeSpheres(p, seed)`, its octave.

In Slang the constructors are `makeArc`, `makeArcCells`, `makeHorn`,
`fluted(horn, count, depth, twist)`; the
traits are the interfaces `IShape`, `ICurve`, `IRepeated`.

## Distances: what holds, measured

`tests/lipschitz.cone` samples 4096 pairs of points 1/64 apart for each
shape and checks |d(p) - d(q)| / |p - q|:

- Every primitive but the ellipsoid, every hard and smooth operator, onion,
  round, placement (turned, moved, scaled), mirror, limited repetition and
  elongation: at most 0.99999.
- **The horns** (curled 2 and 4.5 radians, and straight): at most 0.99991;
  the gradient's length at most 1.007 (central differences at the creases).
- **Fluted horns** (40 fine flutes twisted 0.8, 12 deep ones twisted -2;
  also sampled within the horn's bounds, 16384 pairs 1/256 apart): 0.73 to
  0.75 and 0.55 to 0.64, the gradient 0.77.
- **fBm detail**: 0.9994.
- **Fillets**: 1 where the two surfaces meet at a right angle. In general
  the gradient with respect to (a, b) has length at most 1 but the two
  shapes' gradients add, so the field is up to sqrt 2-Lipschitz: 1.30 for
  planes at 45 degrees, 1.36 on the test's sphere and box. A sphere tracer
  should shorten its steps there.
- **The ellipsoid**: 1.20. Not a bound.
- **Displacement**: 2.27 (amplitude 0.1 at frequency 4): not a distance.

Two findings shaped the code:

- **Repetition along a curve accounts for every copy.** A window of the
  point's cell and its neighbours (Quilez's advice for varying copies) is not
  enough along a curve: near the centre of curvature every copy is about as
  far away and the cell says nothing. Measured with such a window, the horn's
  ratio reached 2.2. `repeatAlong` asks the copy whose origin is nearest,
  then every other copy whose bounding ball is nearer than the best so far:
  the exact union, continuous everywhere. `tests/curves.cone` checks over
  2048 points that the pruning gives the same bits as asking every copy.
  Magniez and Zanni (I3D 2026, doi:10.1145/3804498) interpolate instead;
  that is not built. The horn's tube is itself cells, round cones along
  chords (a tube whose radius depends on the nearest point's arc length is
  not Lipschitz near the centre of curvature either).
- **Many capsules: which ones count must not move the field.** A first
  `Capsules` smooth-unioned its bucket's capsules from infinity and held the
  result to `reach`: a capsule just beyond `reach` of a bucket still blended
  into an intermediate value, so the field differed from every capsule's by
  up to 4.8e-6 and jumped at buckets' edges (ratio 1.089 over 8192 pairs
  1/256 apart). Starting the union from m + 4 blend and taking only chains
  nearer than m + 8 blend makes the set's edge invisible: the grid gives
  every capsule's bits at 8192 points, ratio 0.9998 (morphogen's
  `tests/capsules.cone`, which builds the grid; `tests/capsules.cone`
  here checks the view with none). A second finding: the
  smooth union of two capsules meeting end to end swells the joint by the
  blend, which beads a strand of short segments like a caterpillar; hence
  chains, hard-unioned within.
- **hg_sdf's Columns switches to the plain union outside its band**, which
  cuts the field where a column crosses the band's edge (measured ratio
  6.7). `unionColumns` clips the columns to the band instead: the same
  surface, a continuous field.

## CPU and GPU agree

`tests/parity.cone` draws 59 quantities at 256 points with `sdf.slang` on
the GPU and compares each with the Cone package (the pattern of `noise`'s
parity test). Measured on the RTX 4060 and the UHD 770:

| Quantities | Agree |
|---|---|
| `plane`, `rotate`, `mirror` (add, subtract, multiply only) | bit for bit |
| every other primitive, operator, domain operator and fillet, fBm detail, displacement (square roots, divisions) | within 7.2e-7 (the ellipsoid's); from half (the ellipsoid) to 95% of samples bit for bit |
| the arc's projection, the horns (fluted too), repetition along the arc (atan2, cos, sin) | within 4.8e-7 |
| the horn's gradient and normal (differences over 2 h = 1/32) | within 1.5e-5 |

The test holds them to 2^-19, 2^-16 and 2^-12: the measured differences
with a margin, not Vulkan's bounds (which allow trigonometry 2^-11), so a
change to the order of operations on one side shows. The unfluted horn
uses no trigonometry per evaluation (its cells step round by rotation),
only when it is made; flutes add an atan2 and a sin per cell. The example's
frames on the two GPUs differ by at most 3/255 in any channel.

`examples/horn.cone` checks the demo's own fluted horn the same way, at
4096 points of a grid over its bounds (148 within 0.02 of its surface):
distance and normal, the GPU's table against the CPU's and the two GPUs'
against each other. Measured (27 Sep 2026):

| | distance, bit for bit | distance, most apart | normal, bit for bit | normal, most apart |
|---|---|---|---|---|
| RTX 4060 against the CPU | 52% | 3.6e-7 | 10–11% | 1.2e-5 |
| UHD 770 against the CPU | 62% | 2.4e-7 | 18–19% | 1.1e-5 |
| RTX 4060 against the UHD 770 | 68% | 2.4e-7 | 20–21% | 1.1e-5 |

The sign of the distance, what the mesher decides by, agrees at every
point. The meshes are made on the CPU, so their hashes are the same
whichever GPU draws them; the demo pins them.

Shaders that import `sdf` need `// slangc: -fp-mode precise`, since it
imports `noise` (whose README, "Determinism", says why).

## The representation is not decided

Shapes are composed here as code: functions of a point, the same functions
in Slang. Whether what is sent between machines is Cone source, a data tree
of operators that can be serialized and evaluated, or something else is an
open question. Each function here is one node of such a tree (a primitive
with its sizes, an operator with its constants, a domain operator on the
point, a repeated shape along a curve), so a tree can be built over them
later.

## Sources and licences

- Inigo Quilez's articles, iquilezles.org: the primitives
  (`distfunctions`), smooth minimum and its blend factor (`smin`), domain
  repetition (`sdfrepetition`), normals by a tetrahedron (`normalsSDF`), fBm
  detail (`fbmsdf`), and in the example soft shadows (`rmshadows`) and
  ambient occlusion (`raymarchingdf`). The pages state no licence for their
  code; the functions here are written from the mathematics, not copied.
- Mercury's hg_sdf (mercury.sexy/hg_sdf, version 2021-07-28), dual-licensed
  MIT or CC BY-NC: the fillets, `mirror` (its pReflect) and the repetition
  in Columns (pR45, pMod1), used under the MIT licence. `unionColumns`
  departs from it (above).
- Wang, Juttler, Zheng and Liu, "Computation of rotation minimizing
  frames", ACM TOG 27(1), 2008: the frames (`PathCurve` takes sculpt's; an
  arc's are analytic).
- William Latham's FormSynth horn (Todd and Latham, "Evolutionary Art and
  Computers", 1992) and Raup, "Geometric analysis of shell coiling", J.
  Paleontology 1966: the horn.
- Magniez and Zanni, "Improving Spatial Domain Repetition of Implicit
  Surfaces", PACMCGIT 9(1), 2026: cited for the neighbour problem, not
  implemented.
