# sdfmeshgpu

The GPU half of [`sdfmesh`](../sdfmesh/README.md), a package apart because of
what it pulls in: **importing sdfmeshgpu brings `gpuwork`, `gpu` and `sdl`
with it**, so a program that imports it links SDL3.lib, which must be on
`LIB`, and gets SDL3.dll beside it. A program that meshes on the CPU alone
imports `sdfmesh`.

The package is in two halves: `src/`, the root module (the CPU side of the
mesher), and `gpu/gridnet.cone`, the kernels, which Congo compiles into
sdfmeshgpu for the CPU (they are their own twins) and into `sdfmeshgpu.spv`
for the GPU.

## Surface nets on the GPU

`gridmesher.cone` (the CPU side) and `gpu/gridnet.cone` (the kernels) mesh
a grid that has already been sampled: one f32 distance a sample of an
`sdf.SampleGrid`, in a buffer. A part samples its own field on the GPU with
a kernel of its own (one invocation a sample, at `grid.pointOf(i)`), and the
samples go from that job to the mesher without leaving the GPU.
`packages/meshedpart` is the sample of the whole pipeline.

```cone
import sdfmesh use SurfaceNet;
import sdfmeshgpu use *;

var mesher = GridMesher.make(&device);              // reads sdfmeshgpu.spv beside the program
let grid = SampleGrid.covering(box, 0.03);           // surfaceNet's grid for this box and cell
// ... a part's kernel writes grid.sampleCount() distances into 'samples' ...
var net = mesher.mesh(&mut device, grid, samples);   // a GridNet: buffers left on the GPU
let cpu = net.readBack(&mut device);                 // a SurfaceNet, if wanted
let tris = net.readBackMesh(&mut device);            // or a mesh.Mesh, the GPU's own triangles
```

| Name | What it is |
|---|---|
| `GridMesher.make(device)`, `isValid()` | the seven kernels, from `sdfmeshgpu.spv`, each with its CPU twin |
| `mesher.mesh(device, grid, samples Buffer) GridNet` | the samples meshed on the GPU; waits for the GPU twice (the counts, then the mesh) |
| `mesher.meshSamples(device, grid, &Array[f32]) GridNet` | the same of samples on the CPU, uploaded first |
| `mesher.meshOnTwin(grid, &Array[f32]) SurfaceNet` | the same kernels run on the CPU as their twins; slow, for tests |
| `GridNet` | `ok`, `grid`, `vertexCount`, `triangleCount`, and on the GPU `positions` and `normals` (a Vec3 each, 12 bytes; usable as vertex buffers), `indices` (three u32 a triangle; usable as an index buffer), `vertexCells` (each vertex's cell's number), `samples` (handed back) |
| `net.readBack(device) SurfaceNet`, `net.readBackMesh(device) mesh.Mesh` | read back; the buffers stay on the GPU |

**The same mesh as sdfmesh's `surfaceNet`'s.** Given the samples `surfaceNet` takes
(`SampleGrid.covering` of the same box and cell size, which computes each
point as `surfaceNet` does), the GPU makes `surfaceNet(shape, box, cell, 0,
false)`'s net bit for bit: the same vertices in the same order at the same
f32 bits, and the same quads, whose triangles in the index buffer are
`toMesh`'s, index for index. `tests/gpumesh.cone` checks it for a sphere, a
box, a torus, a plate thinner than a cell and the horn, and the twin
against the GPU, every word; `meshedpart` checks it again on a grid of
3.5 million samples.

How it is made the same:

- **Order without atomics.** Each vertex's slot is its cell's place in an
  exclusive prefix sum of the cells' vertex counts, and each quad's its
  grid edge's in a prefix sum of the samples' quad counts, so both come out
  in `surfaceNet`'s z, y, x order. The sums are integer and made by one
  invocation looping over a block of 256 counts in index order, level upon
  level (`scanTotals`, `scanApply`): no barriers, which the twin cannot run
  yet, and no order that depends on timing, as the repository's determinism
  rules for compute ask. An atomic counter handing out slots would make a
  different order every run.
- **The CPU's arithmetic.** Additions, subtractions and multiplications in
  the CPU's order (conec never fuses them on the GPU); the crossing's
  `d0 / (d0 - d1)` and the average's `1 / count` by `divExact`, the
  normal's length by `sqrtExact`, both sdf's: Vulkan lets a GPU's division
  be 2.5 ulp off and its square root 1, and both are made from integer long
  division and the digit-by-digit root, correctly rounded, subnormals
  included. sdf's `tests/exact.cone` checks each against the CPU's on
  1,000,000 arguments.
- **The same tables.** The GPU reads `surfaceNet`'s own tables of a cell's
  pieces (`netTableWords`), two words a config, so its cells split into
  the same pieces.

**Where it differs from `surfaceNet`**, each a choice:

- **Normals from the grid.** The mesher never sees the shape, so a vertex's
  normal is the gradient the samples give: the central difference on each
  axis at each corner of its cell (one-sided, doubled, at the grid's
  faces), blended trilinearly at the vertex, made a unit vector (marching
  cubes' normal, Lorensen and Cline 1987). `surfaceNet`'s is the shape's
  own gradient at the vertex, a tenth of a cell either side. On smooth
  shapes they agree within a degree (the sphere's and the torus's least
  cosine 0.9998); at a box's edges and where detail is finer than a cell
  (the horn's ribs, a plate thinner than a cell) the grid's is smoother:
  the horn at cells of 0.06 has 1,150 of 2,042 normals more than 8 degrees
  from the gradient's.
- **No relaxation.** `surfaceNet` moves each vertex `relax` times along the
  gradient by the distance, which asks the shape; the GPU's vertices are
  the unrelaxed ones (relax 0). A part that wants them relaxed, or normals
  from its own field, can run a kernel of its own over `positions`,
  `normals` and `vertexCells` (which cell each vertex may move within)
  with its shape and sdf's `gradient`; `packages/starship` does
  (`gpu/shipfield.cone`: relaxation as `surfaceNet`'s, the field's
  normals, and each quad cut again at the relaxed positions, since `emit`
  chose its diagonal at the unrelaxed ones).
- **No sparse sampling.** Skipping blocks far from the surface is the
  sampler's business, not the mesher's: the mesher reads every sample it
  is given. `surfaceNet`'s sparse path gives its dense mesh anyway.
- **Statistics.** A read-back SurfaceNet's `evaluations` is 0, `sampled`
  the grid's samples, `blocks` and `blocksSkipped` 0.

**Limits.** A buffer is at most 128 MiB (WebGPU's storage binding): the
samples at most 33.5 million, the triangles' indices 5.6 million quads.
`mesh` refuses a grid past that (`ok` false). The output buffers are sized
from the counts, which is why `mesh` waits for the GPU in the middle.

**Measured**, release, RTX 4060 Laptop (`meshedpart`, its part a ball and a
ring smoothly joined and a rod through both, 205 x 100 x 173 = 3,546,500
samples in cells of 0.01242, 86,290 vertices and 172,576 triangles; five
runs, the least and the median, wall clock from the CPU):

| Step | Time |
|---|---|
| sampling on the GPU, one job | 6.1–6.3 ms |
| meshing on the GPU, both jobs and the counts' round trip | 21.7–22.0 ms |
| reading the mesh back (positions, normals, indices: 3.1 MB) | 13.8–14.1 ms |
| `surfaceNet` of the same part on the CPU, dense, unrelaxed, one thread | 375 ms |

Of the meshing's 22 ms, measured once by instrumenting it: making the
first job's buffers 2–3 ms, recording and submitting its 13 dispatches
3–5 ms, waiting for it 6.5 ms; the second job about 4.5 ms in all.
`mesh` makes every buffer anew each call; keeping them between calls
would save most of the first two.
