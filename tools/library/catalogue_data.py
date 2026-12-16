"""The library catalogue's content: domains, subgroups, packages, one line each.

Every purpose is taken from the package's own source header, README or tests. doc/library/*.html is
generated from this file by build_catalogue.py; check_catalogue.py checks this file and the pages against
packages/ and each other, and the full-merge gate runs it, so a new package needs its line here in its own PR.

DOMAINS is a list of (page id, title, one-line scope, subgroups); a subgroup is (title, [(package, purpose)]).
"""

DOMAINS = [
 ("3d", "3D", "Shapes, meshes, animation, physics, rendering, XR, worlds and interfaces for three-dimensional programs.", [
  ("Shapes and sculpting", [
   ("sdf", "Signed distance fields: shapes as functions from a point to its distance from the surface."),
   ("sdfmesh", "Any signed distance field sampled on a grid and made into a manifold mesh of quads, on the CPU."),
   ("sdfmeshgpu", "sdfmesh's surface nets on the GPU, of a grid already sampled there, left as buffers a renderer can draw."),
   ("sculpt", "Edit-mode tools on polygon meshes: bevel, subdivision, multires and the like, rebuilt from Blender's manual."),
   ("sculptbrush", "Sculpt Mode's brushes and stroke engine on a fixed-topology mesh; a recipe of strokes replays to the same bits."),
   ("shapefit", "Deterministic instruments for deciding how to shape a mesh: fits, landmark alignment and measures."),
   ("skinmesh", "A quad mesh grown from a graph of nodes and edges, with a rig from the same graph."),
   ("quadremesh", "Automatic quad retopology: a mesh of triangles or polygons becomes a mesh of quads at a face count asked for."),
   ("morphogen", "Form that arises from growth rules (morphogenesis), made as graphs of points."),
   ("starship", "Elizabeth's \"Starship 1\", the skeletal dragon ship, reproduced."),
  ]),
  ("Meshes and geometry", [
   ("geomath", "The numbers 2-D and 3-D worlds are built from: vectors, matrices, quaternions, colours."),
   ("meshsolve", "Sparse linear solves on meshes: a sparse matrix, the cotangent Laplacian and a conjugate-gradient solver, shared by fairing and fitting."),
   ("mesh", "Surfaces made of polygons in the two forms the industry keeps them in: indexed triangles and a half-edge polygon mesh."),
   ("spatialindex", "Where things are, asked three ways: which boxes a ray, a box, a ball or a frustum meets."),
   ("autolod", "Levels of detail for any mesh, made automatically: decimation to an error budget, octahedral maths."),
   ("autolodgpu", "autolod's levels ending in an octahedral impostor, baked and drawn on the GPU through render."),
   ("gltfimport", "glTF 2.0 models read into plain data: meshes, materials, a node tree, skins and animations."),
  ]),
  ("Procedural nature and surfaces", [
   ("noise", "Coherent noise for displacement and procedural textures, the same on the CPU and (mostly) bit for bit on the GPU."),
   ("noiserock", "Rocks as meshes, from a sphere cut by planes and roughened by noise."),
   ("weberpenn", "Trees grown by Weber and Penn's parametric method, as a skeleton of stems and then meshes."),
   ("leafrosette", "Low plants that grow as a ring of blades from one point, as meshes."),
   ("groundcover", "Lush, lived-in ground from rules."),
   ("terraingen", "Landscapes from parameters: a terrain described as data, then eroded and made."),
   ("terraingengpu", "terraingen's kernels run on a GPU: generation, erosion and landscapes built there."),
   ("terrainlod", "Ground that refines itself with distance, over any height function or heightmap tiles."),
   ("terrainlodgpu", "terrainlod's quadtree drawn through render."),
   ("oceanwaves", "An FFT ocean, calm to storm, that can be stepped, queried and drawn."),
   ("oceanwavesgpu", "oceanwaves' sea drawn on the GPU through render."),
   ("analyticdaylight", "The light of a clear day and its night as functions of the time of day: sun, moon, sky colour."),
   ("boidflock", "Flocks of small birds flying round a home point over rising and falling ground, and how each flaps."),
   ("surfacepatterns", "Procedural patterns that fill a tile with a recognisable surface (boards, shingles, stone, bark, brick) and its material maps."),
   ("pbrmaterial", "What goes into a physically based material: its parameters, and textures of them baked from procedural noise."),
  ]),
  ("Animation and rigs", [
   ("bonepose", "A skeleton as data, a pose of it, forward kinematics and two-bone inverse kinematics."),
   ("poseik", "Inverse kinematics, foot placement, look-at, hand reach, pose blending and a small animation state machine."),
   ("animlayers", "Layered animation on top of a base pose."),
   ("keyframetracks", "Property animation: keyframes with easing, grouped into clips, played with cross-fades, layers and events."),
   ("tweenstack", "Animators that run over time and write the value of a field each tick."),
   ("creaturerig", "Any creature's skeleton from data, and the weights that bind a mesh to it."),
   ("facerig", "A face that is alive, for any face mesh described by data."),
   ("handpose", "Five fingers that can hold, turn, press and knead: grip shapes and hands on handles."),
   ("humanbody", "People of game quality as data: measures, a look and an outfit, made into a skinned body."),
   ("livingbody", "Bodies that look alive: breathing and the other small continual motions of a standing person."),
   ("walkgait", "A phase-driven biped walk with feet planted on the ground, an idle layer and a hard-landing crouch."),
   ("leggedgait", "Gaits as data: a footfall pattern for N legs, and what goes with it."),
   ("wingflight", "Wings and flight for any rig with wing chains."),
   ("strandflow", "Strands in a flow: hair, manes, tassels and tentacles moving in air or water, drawn as cards or tubes."),
   ("splinetrack", "Anything that runs on a track: splines, junctions and switches, and what moves along them."),
  ]),
  ("Physics", [
   ("rigidcollide", "The collision half of a Jolt-like rigid-body engine: shapes, broad phase and contacts."),
   ("rigiddynamics", "The solver half of a Jolt-like rigid-body engine: a World of bodies, joints and queries stepped at a fixed rate."),
   ("ragdollrig", "Ragdolls for bonepose's skeletons over rigiddynamics, limp or powered towards a pose."),
   ("xpbdsoftbody", "Cloth, ropes, chains and inflated envelopes by extended position-based dynamics."),
   ("clothrope", "Cloth and rope that push and pull on the world, joining xpbdsoftbody and rigiddynamics."),
   ("garmentdrape", "Garments draped on a body, with cloth materials: weave, sheen, wear and dirt."),
   ("garmentdrapegpu", "garmentdrape's cloth drawn on the GPU: the cloth pipeline and each garment's material."),
   ("buoyancy", "Bodies that float, and a boat from data: hull, engine, rudder."),
   ("wheelvehicle", "Anything on wheels, from data: engine, gearbox, differential, suspension."),
  ]),
  ("Rendering and the GPU", [
   ("vulkan", "Raw bindings to Vulkan 1.3, written by hand from the specification."),
   ("gpu", "Cone's own thin GPU layer, shaped like WebGPU's objects, with Vulkan underneath."),
   ("gpuwindow", "The gpu package's window side: an instance with the extensions a window needs, and a Vulkan surface made of an SDL window."),
   ("gpuwork", "Handing wide, repetitive work to the GPU: kernels run per invocation, data moved only when it must."),
   ("renderdata", "render's plain data, with no GPU: cameras, lights, images, skins and morph targets."),
   ("render", "Drawing lit 3-D meshes on the GPU: cameras, lights, materials and image-quality passes."),
   ("renderxr", "The render package's headset side: OpenXR frames drawn into a headset's swapchain, with foveation."),
   ("vfx", "Visual effects drawn by the GPU, beginning with stateless particle emitters."),
   ("effectsfx", "Effects at the standard of the best shooters, defined as data and drawn by the GPU."),
   ("msdftext", "Text for the world, sharp at every size and angle, from TrueType fonts as an MSDF atlas, laid out on the CPU."),
   ("msdftextgpu", "msdftext's text drawn on the GPU: overlay and world text from the atlas, with outline and shadow."),
   ("vector2d", "2-D vector graphics: paths, strokes, fills and a recording canvas, tessellated on the CPU."),
   ("vector2dgpu", "vector2d's canvas drawn on the GPU, anti-aliased, with text."),
   ("diagramlayout", "Diagrams from data, laid out and routed, drawn in 2-D by vector2d."),
   ("diagramlayoutgpu", "diagramlayout's graphs as boxes and tubes in 3-D through render."),
  ]),
  ("XR", [
   ("openxr", "Raw bindings to OpenXR 1.0 and 1.1, the part a headset's Vulkan swapchain needs."),
  ]),
  ("Worlds, input and interfaces", [
   ("window", "A window to render into, opened through SDL, and the glue of a render loop around it."),
   ("sdl", "Raw bindings to SDL3: video, windows, Vulkan surfaces, clocks, the event queue and audio streams."),
   ("input", "The keyboard and the mouse as a program reads them: raw events, state, and named actions with bindings."),
   ("controls", "Cameras steered by input actions, giving back a pose."),
   ("frame", "The loop a world runs in: the owner calls the world, and the world never owns a 'while running'."),
   ("worldinteract", "Action scenarios for a world as pure logic: doors, targeting, held things, properties, events and triggers."),
   ("navmesh", "Finding the way: a navigation mesh, A* over it, funnel paths, raycasts, off-mesh links and steering."),
   ("npcbehave", "What a non-player character decides and how it moves: behaviour trees, utility, state machines and steering."),
   ("editgizmo", "Editing 3-D in place: pick by ray, move/rotate/scale handles, snapping, selection outlines, undo and redo."),
   ("uilayout", "The layout and interaction core under widgets, for screen overlays and panels placed in a 3-D world."),
   ("uipickers", "The controls an editor needs and uilayout lacks, and a property inspector built from a description of fields."),
  ]),
 ]),
 ("regions", "Regions and collections", "Where values live and how they are kept: homogeneous collections and pools, and the regions that hold many kinds.", [
  ("Homogeneous: collections, pools and buffers", [
   ("collections", "A growable list, an owned string, dictionaries, a set, a fixed-length bit set, a double-ended queue and a column-per-field SoaList."),
   ("pool", "The older generational pool, Pool[T] and Ref[T], still built but going; new code uses pools."),
   ("pools", "Sets of records that holders elsewhere name by a handle, so a stale handle reaches nothing: GenPool[T] is the default kind, DensePool[T] keeps its rows contiguous for walking, and IdPool is bare u32 ids with no values."),
   ("iobuf", "Owned buffers for I/O, lent to an operation by moving them."),
   ("bufpool", "The buffer pool: a static region of power-of-two buffers."),
  ]),
  ("Heterogeneous: arenas, reference counting and garbage collection", [
   ("arena", "A dynamic region: values allocated one after another and freed all together, finalizers newest first."),
   ("rcweak", "Reference counting with weak references, beside core's Rc."),
   ("collector", "Gc, a garbage-collected region, and its collector."),
   ("cnmalloc", "One shared heap for a process, in Cone over an OS layer, that replaces the C runtime's malloc family at the link; off unless a program links it."),
   ("alloc", "The Alloc module trait: allocate, resize and release, with size and alignment."),
   ("allocheap", "Alloc over cnmalloc's heap, called directly."),
   ("alloccrt", "Alloc over the C runtime's malloc and aligned family.")
  ]),
 ]),
 ("core", "Core and the basics", "The prelude and runtime, the operating system, time, numbers, threads and actors.", [
  ("The prelude and the runtime", [
   ("core", "The prelude: loaded before any module and wildcard-imported into every module."),
   ("conestd", "The runtime every native Cone program links beside its own objects: panics, traced roots, printing, raw blocks."),
   ("stdio", "Printing to standard output and standard error."),
   ("libc", "Raw bindings to the ISO C standard library."),
   ("posix", "Raw bindings to the POSIX functions beyond the C library: files, directories, processes, environment."),
  ]),
  ("The program and its machine", [
   ("env", "The process's environment: its arguments and environment variables, read, set and removed."),
   ("args", "A program's command line: a declared parser (options, typed values, defaults, generated help and errors) over a small lexer."),
   ("config", "Layered settings for a server: defaults, a TOML file, environment variables and the command line, with typed reads whose errors name the key and the layer."),
   ("process", "Run another program and wait for it with its output captured; this program's own arguments and path."),
   ("signals", "Ctrl-C and terminate as a flag the program looks at, or as a request to shut down, so it can end cleanly."),
  ]),
  ("Time and numbers", [
   ("tzdata", "The IANA time zone files as data, generated by tools/tzdata/gentzdata.py."),
   ("locale", "Which locale a writer writes in, and the number and date conventions of the locales known, from Unicode's CLDR."),
   ("time", "Time values: Duration, Instant, Timestamp and Clock."),
   ("calendar", "The civil calendar over Timestamp: dates, times of day, RFC 3339 and HTTP dates."),
   ("zonedata", "Where a calendar Zone comes from on this machine, by IANA name or the machine's own."),
   ("random", "A seeded, repeatable pseudo-random generator and what is drawn from it, and the OS's secure random bytes for secrets."),
   ("bigint", "Arbitrary-size integers, BigUint and BigInt, written in Cone with no C."),
  ]),
  ("Threads and actors", [
   ("thread", "Operating-system threads, a deliberately small layer."),
   ("sync", "What threads share safely: Arc, the futex, Mutex, Rwlock, Condvar, Semaphore and Once."),
   ("actors", "The runtime Cone's actors run on: mailboxes, behaviours and worker threads."),
   ("cancelgroups", "The one carrier of \"stop this work\" for all of Cone's concurrency."),
   ("retry", "Backoff policies with jitter, and a retry helper with a deadline, for calls that fail now and then."),
  ]),
 ]),
 ("streaming", "Networking and streaming", "Streams first, then what is streamed: the asynchronous I/O runtime, HTTP, files, archives, compression and messages.", [
  ("Streams and the I/O runtime", [
   ("stdinput", "Standard input read as a String, plain Cone over conestd's stdin read."),
   ("streams", "The shapes a transform of bytes takes, written once with no I/O inside, plus byte cursors."),
   ("stages", "Stages between actors: a stream of owned chunks handed on under credit."),
   ("stageio", "The ends of a stream in the OS: file, socket, pipe and child-process sources as generators, and the sinks that walk them."),
   ("iocore", "The completion loop of the async I/O runtime: a job handed in, exactly one answer back."),
   ("aio", "I/O an actor awaits: files and connections read and written with await."),
   ("ioerror", "What went wrong with I/O, the same on every system."),
   ("timewheel", "The timers of the async I/O runtime, cheap to arm and to cancel."),
   ("diag", "The async I/O runtime's diagnostics records: where the time went."),
   ("metrics", "Lock-free counters, gauges and histograms with labels, and a Prometheus text exposition for scraping."),
  ]),
  ("HTTP and its clients", [
   ("http", "HTTP's messages as data, the same for every version of the protocol."),
   ("http1", "HTTP/1.1's connection core, sans-IO."),
   ("http2", "HTTP/2's connection core (RFC 9113), sans-IO, client or server."),
   ("http3", "HTTP/3 over QUIC's streams (RFC 9114), sans-IO."),
   ("quic", "QUIC version 1 (RFC 9000) over ngtcp2, sans-IO."),
   ("h3driver", "HTTP/3 over real UDP: joins quic and http3 to sockets on an iocore Loop."),
   ("httpconn", "HTTP/1.1 and HTTP/2 connections over the completion loop, client and server."),
   ("sendshare", "One server-wide send share for HTTP/2 and HTTP/3 connections: a floor each, FIFO waiting, stall deadline."),
   ("httpclient", "HTTP fetched by URL in one call, with pooled connections."),
   ("actorhttp", "HTTP and HTTPS an actor awaits."),
   ("httpdecode", "An HTTP body decoded as it arrives (gzip, deflate, zstd, br)."),
   ("sse", "Server-sent events as bytes, sans-IO: a reader and a writer."),
   ("tls", "TLS 1.2 and 1.3 over OpenSSL 3, client and server, sans-IO."),
   ("url", "URLs as data (RFC 3986): read, resolved against a base, written back."),
  ]),
  ("Files and folders", [
   ("fs", "Files and folders, synchronously: read, write, map, list, walk, find by pattern (glob), copy a folder, remove, temp files and folders."),
   ("path", "File paths taken apart and put together, as text; asks the file system nothing."),
  ]),
  ("Archives and compression", [
   ("deflate", "DEFLATE compression and decompression with zlib and gzip framing, Adler-32 and CRC-32, streaming."),
   ("zstd", "Zstandard decompression and compression (levels 1 to 3), with xxHash64, streaming."),
   ("brotli", "Brotli (RFC 7932) decompression of a stream in memory or fed in pieces, with the static dictionary built in; its Decompressor is a Transform."),
   ("zipfile", "ZIP archives read, written and extracted safely."),
   ("tarfile", "Tar archives (POSIX ustar) read as bytes arrive and written entry by entry."),
   ("archivestage", "A zip archive read as a stream between actors, each entry handed on as a stream."),
  ]),
  ("Messages", [
   ("netmsg", "Application messages over UDP connections (or in-process), an actor per connection with an event handler."),
  ]),
 ]),
 ("audio", "Audio and voice", "Mixing and playing sound, and speaking with a local model.", [
  ("Sound", [
   ("audiomixer", "A real-time mixer, positional audio and procedural synthesis, written in Cone with no C."),
   ("audiodevice", "audiomixer's output to the speakers, over SDL3's audio streams."),
  ]),
  ("Speech", [
   ("voiceaudio", "The microphone and speaker of a spoken conversation, with voice activity detection."),
   ("speechtotext", "NVIDIA Parakeet speech recognition on the GPU: 16 kHz samples in, text out."),
   ("texttospeech", "Kokoro 82M text to speech on the GPU: English text in, 24 kHz samples out."),
   ("speechkernels", "The GPU kernels for Kokoro, run through gpuwork."),
   ("englishphonemes", "English text to phonemes for Kokoro, with its own spelling rules where misaki would call espeak."),
   ("voicechat", "A spoken conversation with a local Qwen3: microphone, Parakeet, Qwen3, Kokoro, speaker."),
  ]),
 ]),
 ("ai", "AI and language models", "Running and talking to language models.", [
  ("Model files and tokens", [
   ("gguf", "GGUF model files read and written over a byte slice."),
   ("safetensors", "Hugging Face safetensors files read."),
   ("bpetokenize", "Byte-level byte-pair-encoding tokenization, as in GPT-2 and Llama 3."),
  ]),
  ("Running a model", [
   ("llmrun", "A language model from a GGUF file running on the GPU: Qwen3 or a Llama-layout model, with a KV cache and sampling."),
   ("llmkernels", "The GPU compute kernels for a Llama-family transformer, each checked against a CPU twin."),
   ("llmreference", "The CPU side: weight block layouts, decoders, and CPU twins of the kernels."),
  ]),
  ("Talking to a model", [
   ("chatapi", "A client for the OpenAI-compatible Chat Completions API, over json, sse and actorhttp."),
  ]),
 ]),
 ("text", "Text, formats and data", "Text, character data, encodings and file formats.", [
  ("Text", [
   ("unicode", "Character properties, case mapping, full case folding, NFC/NFD normalization, grapheme clusters and the regex word, digit and space classes from the Unicode Character Database."),
   ("format", "Options for one number in a text, as small typed values that are themselves writable."),
   ("regex", "Regular expressions compiled to a byte-level automaton, with Unicode word, digit and space classes."),
   ("textdiff", "The differences between two texts, line by line, and the unified diff."),
  ]),
  ("Editing and documents", [
   ("textedit", "An editing core for text and code (a piece table), its undo commands and a code editor widget."),
   ("richtext", "Documents with paragraphs, styles, lists and images, and their editor."),
   ("richtextgpu", "richtext's laid-out documents drawn on the GPU."),
  ]),
  ("Data formats and encodings", [
   ("json", "JSON (RFC 8259) read and written: a value tree, a streaming reader, and accessors."),
   ("toml", "A reader for a subset of TOML, enough for Congo's manifests."),
   ("yaml", "The YAML people write (block and flow, core schema, anchors with a size cap) read and written as text, in Cone; tags and complex keys are refused."),
   ("binarytext", "Bytes as text: Base64 and hex, one-shot and streaming."),
   ("textcodec", "UTF-16 (both byte orders, byte-order marks), Latin-1 and Windows-1252 to and from UTF-8, in Cone."),
   ("uuid", "UUIDs (RFC 9562): random v4, time-ordered v7, parse and print."),
   ("cryptohash", "SHA-256, SHA-512, SHA-1, SHA-3 and MD5 (not for security), HMAC, constant-time comparison, PBKDF2 and HKDF."),
   ("imagedecode", "PNG and JPEG decoders and a PNG writer, with no C library."),
   ("csv", "CSV (RFC 4180) read and written as text, in Cone, with no C library."),
   ("markup", "HTML and XML read forgivingly to a tree, with notes for what was forgiven, in Cone, with no C library."),
  ]),
 ]),
 ("tools", "Tools and testing", "What builds, checks, observes and demonstrates the language and its packages.", [
  ("Testing and observing", [
   ("testing", "Checks for a package's tests, run by congo test."),
   ("trace", "The facade every package logs and traces through: kinds of event declared once, emitted through macros."),
   ("logsink", "A sink for trace: events written as one text line on standard output or to a file, rotated by size."),
   ("actortrace", "Tracing the actors runtime, a first round: three ways of recording the same events."),
   ("memstats", "Memory instrumentation, off by default: a tagging link shim and core's who-is-asking markers, built with -D MEMSTATS."),
   ("memtrace", "A sink for trace's memory target: what each region asks for, added up by key and sampled every 100 ms, with a report script."),
  ]),
  ("The compiler's own libraries", [
   ("llvmc", "LLVM's C API declared by hand, groundwork for a code generator written in Cone."),
  ]),
  ("Samples of language features", [
   ("actortraitlib", "Sample: an actor trait that other packages' actors conform to."),
   ("closurelib", "Sample: closures written in bodies other packages use."),
   ("genwalk", "Sample: generators that other packages walk."),
   ("genuser", "Sample: generators that hand on to another package's generators."),
   ("gpupart", "Sample: a program package with a gpu/ folder, a part in two halves."),
   ("gpusample", "Sample: a package of Cone kernels marked for the GPU, compiled for both CPU and GPU."),
   ("meshedpart", "Sample: a part sampled and meshed on the GPU, end to end."),
  ]),
 ]),
]


def systems_text(root, name):
    """The systems a package claims, as the catalogue prints them: its congo.toml's [package] os (windows and
    linux where it is not written), "Windows only", "Windows and Linux", and so on."""
    import os, tomllib
    path = os.path.join(root, "packages", name, "congo.toml")
    claimed = ["windows", "linux"]
    if os.path.isfile(path):
        with open(path, "rb") as f:
            claimed = tomllib.load(f).get("package", {}).get("os", claimed)
    names = [{"windows": "Windows", "linux": "Linux", "macos": "macOS"}[s] for s in claimed]
    return names[0] + " only" if len(names) == 1 else ", ".join(names[:-1]) + " and " + names[-1]
