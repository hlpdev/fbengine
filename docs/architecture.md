# fbengine's architecture

How the engine is built, across its packages. FutureBlitz's docs/engine.md has the goals, the
packages, and the milestones; this doc has how the pieces fit, and docs/plan.md the steps. What waits
on the user is in docs/questions.md.

fbengine is its own engine, not a modern copy of Blitz3D's (the user, 2026-10-31). The
yardstick: it has to cover every engine feature SCP: Containment Breach Ultimate Edition v5
needs, so a remake indistinguishable to play can be built on it later (docs/research/), and be a
good modern engine on its own. Every structural choice is checked against both.

## Layers

```
 game code (FutureBlitz)
   │  imports
   ▼
 fbengine, fbengine_audio, fbengine_physics, fbengine_ui     ← FB: the API, objects with methods
   │  Extern "C" through fb-bindgen's bindings (c/*.fb)
   ▼
 fbengine_native, fbengine_audio_native, fbengine_physics_native   ← C++23 DLLs behind C APIs
   │  statically linked
   ▼
 SDL3, Vulkan (volk, VMA), fastgltf, KTX, stb, miniaudio, Jolt, meshoptimizer
```

- **What goes in C++**: everything per frame and per object in bulk: rendering, culling, skinning
  and animation sampling, collisions and picks, physics, mixing, decoding assets.
- **What goes in FB**: the API's shape, everything a game calls once per thing per frame, glue
  between packages, fbengine_ui, and fbengine_tools. Code that isn't hot
  and is easier to write in FB is written in FB; that's also the engine dogfooding the language.
- A C++ DLL is called only by its own package's FB code; packages meet in FB (physics reads an
  entity's transform through fbengine's FB API and hands Jolt numbers). No C++ links across
  packages.

## The C API

- Functions are `<prefix>_<area>_<verb>`: `fbe_entity_set_position`. Every type is fixed-size, so
  one checked-in binding is every target's. Structs go by pointer, never by value, so a Callback
  never needs a Struct by value (FutureBlitz's deferred work).
- **Handles**: an engine object is a `uint64_t`: a 32-bit slot, an 8-bit kind, and a 24-bit
  generation. 0 is none. Each pool (worlds, entities, meshes, textures, materials, sounds, bodies,
  ...) has its own kind, so a handle given to the wrong kind of call is refused, never taken for
  another object; a freed slot's generation goes up, so an old handle is caught, never aliased,
  and a slot whose generation would wrap is retired. Kinds are listed in one place,
  `native/common/handles.hpp`, each package in a range of its own so two never share one:
  fbengine 1 to 63 (World 1, entity 2, geometry 3, material 4, then as its milestones add pools),
  fbengine_audio 64 to 95, fbengine_physics 96 to 127, fbengine_video 128 to 143.
- **OS devices** go by the OS's own IDs, not pool handles: gamepads and joysticks by SDL's
  instance IDs, which SDL never reuses in a run, so a stale one names no device, and the FB side
  wraps each in an object of its own; displays by their place in the OS's list, read afresh.
- **Errors**: a call that can fail returns `bool` or a 0 handle, and `fbe_error()` says why, per
  thread. The FB side throws a typed Error for what a game should handle (a file that won't load,
  a mode that can't be set) and panics for a programming mistake (a freed handle, a value out of
  range), with the object's kind and the call in the message.
- **Batches** where a game touches many objects a frame: `fbe_entity_set_transforms(handles,
  matrices, count)`, so physics and animation sync is one call, not thousands.
- Headers are split by area (`fbe_window.h`, `fbe_input.h`, `fbe_scene.h`, ...) under one
  `fbengine.h`, and each gets its own binding file, so lanes don't edit the same files.

## The FB API

- Decided (2026-10-31): `@MainThread` Functions and Methods, no Properties; Structs' Fields for
  plain data; Enum members UPPER_CASE; checked Errors for what can fail at run time.
- **An object per handle**: the FB side keeps one wrapper per live handle in a table, so
  `CameraPick` returns the same `Entity` object the game made, and `==` and Map keys work.
  `Free()` frees the engine object and drops the table's entry; the wrapper stays, and using it
  panics ("this Mesh was freed").
- **What edits the API reads it by reflection** (E13): a property is what has both an `X()` and a
  `SetX()` of one type, and a setter says what it takes by attributes, `@Limits`, `@ShownInDegrees`,
  `@NoAlpha`, and `@NotEdited`, the one place for a rule of one number, since a setter panics for what
  it can't take and a tool can't catch that; a rule of two, as a spot's cone's, a tool keeps by
  hand. An Enum is listed by what Load takes by number, as FutureBlitz can't list its members yet.
- **Components are data** (E13): FutureBlitz has no reflection at run time and no loading of a game's
  code, so a tool can't see a game's Classes. A component is a Class Load can make from nothing;
  `Components.Add<T>(name)` describes it by reflection; a game's components/main.fb ends with
  `Components.Describe()`, which a tool builds by fb and runs to learn them; a tool edits plain
  Values, which a scene keeps; and
  `Components.Attach(entity, name, values)` makes one as a scene loads, checking `@Limits`, which
  `entity.Data<T>()` gives back, one of each type. fbengine_physics's bodies are one of these, so
  fbengine never names it.
- Engine Classes are Final, and a game attaches its own object with `entity.SetData(obj)` and
  `entity.Data()`, rather than extending `Entity` (the user, 2026-10-31). That keeps the wrapper
  table simple, and picks hand back the game's object through it.
- **Units and axes are std.math's** (the user, 2026-10-31): right-handed, Y up, -Z forward,
  radians, Vec3, Quat, Mat4, with `Deg()` where a game thinks in degrees
  (`cube.Turn(0, Deg(1), 0)`).

## The scene

- **The game's view is a tree of entities**: `Pivot`, `Camera`, `Light`, `Mesh`, `Sprite`,
  `Terrain`, each with a parent, a local transform, a name, and its render, pick, and collision
  settings. A Terrain's UVs are in its squares, u along x and v its size less z, so a map over it
  has its first row at the far edge, the reverse of its heights' order.
- **Inside, it's data-oriented**: transforms in arrays with dirty flags, world matrices updated
  once a frame for what moved, components (mesh renderer, light, camera, collider) in pools
  indexed by entity. No ECS is exposed; a game never sees the arrays.
- **Worlds**: entities live in a `World`. There's a default one, so a small game never names it,
  and a game or a tool can make more (a preview scene, a scene rendered to a texture). A Camera
  renders the World it's in.
- `UpdateWorld(seconds)` steps animation and the scene's collisions; `RenderWorld()` draws every
  camera; both are the game's to call, in its own loop. A fixed-step helper (`FixedUpdate(rate)`)
  gives a game logic at a fixed rate with tweening between steps, as SCP:CB's needs.
  `CaptureWorld()` keeps where everything is for that; `entity.Capture()` keeps one entity and
  what's under it, so what's put somewhere, a camera cut or a sprite used again, is drawn there
  and not tweened from where it was, with no second capture of the World.
  `entity.SetTweened(Tweened.PLACE)` tweens an entity's place and draws the turn it has now, for
  a player's eyes that the step walks and the mouse turns each frame; TURN is the other way
  about, NONE draws it as it is, and ALL, as at first, tweens both. It's one branch where a drawn
  pose is worked out (tweened_t::pose), so cameras, lights, culling, and what's under it all see
  the same.
- **Particles** are records on the GPU, each a birth: where, when, its velocity, life, roll, spin,
  its size's multiple, and when it's gone, 48 bytes. The vertex shader (scene.slang's
  particleVertex) works out each one's place, size, color, and roll from its age by a closed
  formula, so nothing is stepped a frame and a million draw. What a game would step a tick at a
  time is in that formula by `SetSteps(seconds, held)`: `SetGrowth(added, multiplied)` adds to a
  half-size and multiplies it each step, n steps at once as a geometric sum, worked out from the
  power's logarithm so a multiple next to 1 loses nothing, and never past 1e9, so it's finite on
  the CPU and the GPU alike; and `SetFade(aStep)`
  takes that off its alpha, one at none being gone then and no longer counted alive. Smooth, the
  steps are age over the step's length; held, its floor, as a game's ticks have it, and the two
  agree at each whole step. `SetStartBox`, `SetVelocityBox`, `SetSizeRange`, and `SetShape` are
  where it's born, a velocity added on the world's axes, its size's multiple, and a width and
  height of its own; `SetRollAlong` turns each to how it's moving in the view; `SetBursts` sets
  off so many every so often, for so long, and again: a long step walks its bursts twice, first
  counting those sure to be alive at its end, and passes over one only if those after it fill the
  emitter, or it's older than the longest life. Each takes random numbers only where it's
  set, so a seed's run without them is what it was. `Read()` gives each live particle's place,
  half-width, half-height, alpha, and age by the same formula on the CPU (particles.cpp's
  particle_state), for a server with no GPU or a game that wants them; it keeps the births only
  from its first call on. The GPU tests hold the pixels to what it reads.
- **Collisions and picks** are the scene's own, for games that don't need a physics engine:
  swept spheres and ellipsoids against meshes, boxes, and spheres, with stop and slide responses,
  step-up, and ray and sphere picks, in C++ on the job system. SCP:CB's player and NPCs move this
  way; a game wanting rigid bodies uses fbengine_physics.
  - A mover goes from where it was at its World's last `Collide` to where it is now, as an
    ellipsoid swept in its own space, where it's a sphere: against meshes' triangles (their
    fronts), boxes (their twelve triangles), and ellipsoids, each a snapshot at its current
    transform. Both sides get the contact.
  - Where it differs from Blitz3D, on purpose: targets are where they are now, never swept, so
    one moving into a mover pushes it out only as far as nothing else is; squeezed between two
    facing each other, the mover's middle goes to the middle of the gap, never inside either,
    unless one closes faster than its radius in a frame and passes over its middle first. A move
    that begins in two surfaces at once, as a mover put down beside a wall can be, is freed: its
    push out of one goes along the other, not stopped by it. Only such a move is, so every other
    ends where it did before there was this. A flat piece is one surface however many triangles it's
    split into, and what's near is gathered again only as far as a push sweeps, as a floor of small
    triangles has many in a wide box; the move's kept for the next collide as any is, by all it
    gathered. A mover's last two moves are kept, as a game that collides twice a tick has a body it
    holds make two that take turns: the one before last is gone by again only if nothing near it
    changed at either collide since. An ellipsoid target keeps both its radii; a box turns and
    scales with its entity. A mover whose touches use up its World's iterations (8 by default) is
    pushed out of every plane it still touches at once, where that leaves it less in them, and stops
    there, unless it's still further in than where the move began, as along a crease into a
    narrowing wedge: then it stays where it was.
  - The skin keeps a mover off what it touches: it backs away the way it came, never pushed off
    along the face's normal into something it was leaving, and goes on with what it backed off
    along the face. Long walks among turned solids measured it at most 0.00004 in, over 200 seeds
    of 20,000 frames at the first skin of 0.001, which a test holds at the three that were worst
    before.
  - A mover already within its radius of a face, an edge, or a corner, or just at it, touches it
    only going further in, so one starting in a seam goes out of it, never through, and one that
    rounding puts exactly its radius from an edge isn't held there. Edges' and corners' terms are
    worked out in double, since for a long sweep beside a big triangle they're far bigger than how
    near it passes.
  - A mover climbs ground, a slope within its max slope of level (45 degrees at first), as far as
    the slope goes, as physics' Character does. Sliding along anything steeper, edges and corners
    too, raises it no more than the move's own rise and its step height, so a tall mover isn't
    thrown up over a ledge, and a step up lands on ground no higher than its step height. A step
    height of 0 is ramps up to the max slope, and no steps.

## The renderer

- **No GPU, for a dedicated server** (2026-11-08): nothing loads Vulkan until something draws, makes
  a Texture, or shows a window, so World, entities, picks, scene files, physics, audio on MANUAL,
  Flip with no window, and an untextured Model all run with no driver, loader, or display. A Model
  makes its Textures as it loads, which would start the GPU, so a server calls
  `Gpu.SetDisabled(True)` (`fbe_gpu_set_disabled`) before anything else: Vulkan's instance and
  device are refused ("the GPU is disabled"), so a Model loads without its images (its materials
  keep their factors, TextureOf is Null), and a Texture or a draw throws. It's explicit, not a
  fallback when the GPU can't start, so a player's broken driver still says so, and a server on a
  machine with a GPU never makes a device. It's refused while the GPU's started. examples/
  dedicated_server runs so in ctest, with no Vulkan driver given.
- **Vulkan 1.2** with dynamic rendering, synchronization2, descriptor indexing (bindless
  textures), and buffer device addresses (shaders read buffers through addresses in push
  constants), through volk and VMA; MoltenVK on macOS supports that set. Two frames in flight.
  What's freed, a texture's image or a buffer, goes once nothing on the GPU can use it, and that
  needs no Flip: with the frame being recorded if anything recorded could use it, or a pass waits
  in the graph (gpu::after_use); at once if nothing is and the GPU's done with every frame; or
  with the last frame submitted. An allocation the device has no room for, as past NVIDIA's
  4,096, frees nothing itself, in the middle of whatever wanted it, which may hold what freeing
  would move or end: it fails, saying it was for room (gpu::allocated). The exported call it's
  in, if it's one of a texture's (create, a target, a load's or a model's, a write, a read, a
  reload) or a camera's Prepare, has undone what it began and holds nothing, so it frees what the
  frames already submitted left, waiting on each one's fence and submitting nothing, and runs again
  from the top; only if that has no room either does it submit what's recorded, wait, free what that
  left, and run a last time (gpu::with_room), and a game that builds a level and leaves it over
  and over with no Flip between, a loader, a test, a server, runs out only of what's alive. What
  that forced submit can't make for want of room is dropped as a Flip's is, with fbe_error's why.
  Nor does what waits grow to that: what's uploaded and what's freed with the frame being recorded
  is counted in bytes, staging buffers too, and once it's past 128 MB the next such call submits
  what's recorded, waits, and frees it before it begins (gpu::release_heavy). A frame that leaves
  less by its Flip is submitted once, as it was. A texture freed keeps its slot till its frame's
  done, so having no slot left is having no room.
  Nothing inside the engine runs itself again, a Flip's present least of all, and a frame's own
  draws fail that frame as they did, the buffers a draw makes among them: 2D quads with no room
  in the frame's memory as their batch goes to the graph are dropped, with fbe_error's why, never
  held to be drawn later, after what came after them. A submit that isn't a Flip's, as a read's
  is, first frees what the frames before it left, so what it records has that room. What's
  written into a texture's CPU copy and couldn't be sent is still to send only for the call that
  fails for it, which run again sends it; a call that goes on drops it. Never in a
  frame's submit, where the graph makes its transient targets. A shader's code and its pipelines, which
  hold none of the device's memory, wait for the next frame submitted without beginning it
  (gpu::after_next_frame), so a shader freed and made again before then has its pipelines still,
  and what's freed after it doesn't wait with it; they go too when room's wanted.
  A pass of the scene starts making the pipelines it draws with on workers as it's added
  (gpu::start_pipeline), so a frame's new ones are made side by side while the frame goes on, and
  recording waits only for those not done yet; a game prepares a camera under a loading screen
  (fbe_render_prepare, Camera.Prepare), which does the same for everything of its World the camera
  could draw, wherever it is and shown or not, and its passes after its own (ambient occlusion,
  the HDR image's resolve, bloom and tonemap, FXAA; a game's own passes are made as they're found),
  and sends it to the GPU, drawing nothing; and prepares a 2D target (fbe_2d_prepare,
  Canvas.Prepare), each blend's pipeline in stored values and not, at its format and samples, as
  each pass's pipeline comes of one function that its pass and the prepare both ask. With the
  pipeline log on (fbe_gpu_set_pipeline_log), each pipeline a frame compiles at its recording, or
  waits for, is a line a game takes, naming it and how long the frame spent on it. A frame's
  first 8 MB of writes to buffers stage through its ring, whose every frame in flight grows
  together, doubled, as one frame first needs more, and which never shrinks; the rest, as a level's
  geometry sent by a Prepare or its first frame, goes through 16 MB blocks of staging. Each 64 MB
  of those, the uploads recorded so far are submitted ahead of the frame, and their blocks used
  again once the GPU's done with them, waited for past 128 MB: so a level takes its geometry and at
  most that, where the ring grew to hold all of it, twice, for good (2026-12-29: 1.2 GB took 4.2 GB,
  now 1.4). Only the uploads are submitted, which go before all else in the frame, and only staging
  is freed, which nothing else holds, so this can be amid a frame's own draws; an allocation with no
  room frees it too, and staging makes do with blocks down to 1 MB. A spare block's kept for four
  Flips, so a game that sends more than 8 MB every frame makes none. The GPU's time in the counters
  hasn't those uploads. A Prepare holds nothing but the buffers it's filled, so it runs again with
  no room as a texture's calls do. A geometry's buffers keep their size, made again only for more, at
  twice what they held. So a frame's draws make no buffer once what they draw has been drawn, or
  prepared.
  The window's images and the screen are sRGB, so drawing is in linear light. A camera can draw in
  stored values instead, off by default: textures read as stored, lit and blended as stored, into
  a UNORM target, with no tonemap, and an HDR camera refuses it. DirectX 7 blended stored values,
  so a game keeping that look (forced alpha 128 giving 128, not 188) needs it. A Canvas can too,
  by its pen: its batch is drawn through the target's view of its bytes, its color as it's
  given, and an sRGB texture's texels encoded again once they're sampled, so a HUD's fades and
  adds are the old game's.
  A portability driver holds what it promises: on MoltenVK the bindless set is 1180 textures
  against 16384 elsewhere, and samplers take no LOD bias, which SetLodBias keeps and doesn't draw.
  What a camera's Prepare works out for the frame's memory no draw reads, so it's the CPU's own, freed
  as the Prepare ends (gpu::unread_frame_memory_t), and the rings are only made to hold as much, for
  the camera's first draw: 22 cameras prepared with no Flip between take the ring of the largest,
  where each frame's had grown to 128 MB in a game (2026-12-29).
- **What it runs on** (the user, 2026-10-31): Vulkan 1.2 GPUs (2016 onward), Windows 10, Linux with
  glibc 2.28, macOS 13.3 on MoltenVK (13.3 is the first with what std::format needs, 2027-01-01).
  **What it aims for** (the user, 2026-10-31): a scene of SCP:CB's scale in the high hundreds of
  fps, 500 or more at 1080p on the user's RTX 4080 and well over 144 on a GTX 1060-class GPU, so
  about 2 ms a frame for the engine, CPU and GPU: batched draws, culling, no per-object overhead
  per frame. Each milestone measures its test scenes against it.
- **Linux's windows are X11's** (the user, 2026-12-22), through XWayland on a Wayland desktop, as
  Steam's overlay doesn't draw over a Wayland window; Wayland's own where there's no X11. SDL alone
  would choose Wayland on a desktop with its fifo-v1 protocol. A player's SDL_VIDEO_DRIVER, as
  `SDL_VIDEO_DRIVER=wayland`, is kept over it (native/fbengine/core/driver.cpp).
- **Depth and clip space**: targets and the screen use reversed 32-bit float depth, cleared to 0,
  1 at the near plane, compared GREATER_OR_EQUAL, and Vulkan's clip space, y down. Cameras build
  their own projections for it; std.math's `Perspective` and `Frustum` are the general ones,
  near 0 and far 1, y up, and the engine doesn't use them for drawing.
- **A small frame graph**: each frame's passes (shadows, a prepass where one's asked for, opaque, sky,
  transparent, post, 2D overlay) declare what they read and write; the graph orders them, places
  barriers, and reuses transient targets.
- **Prepass**: only for a camera with ambient occlusion or antialiasing over frames: its main
  view's opaque draws in order 0 again, one sample, its own depth, into a half-float target: view
  depth and what 16 bits lose of it, and motion. It doesn't share depth with the scene pass: two
  shaders don't promise one position on every driver, and a test on AMD's shows they don't.
- **Ambient occlusion**: full resolution, 16 spiral samples, depth-aware blur both ways, normals
  from depth. It scales ambient and environment light only, of what's in the prepass; a tenth of
  the view's height is the most its samples reach. At 1080p, +0.26 ms on an RTX 4080, +9.2 ms on an
  AMD integrated GPU.
- **Antialiasing over frames**: on an HDR camera, Halton 2,3 of 8 in the scene pass's projection
  only; resolved before bloom, by motion at the nearest depth of 3 by 3, Catmull-Rom, clamped to 3
  by 3 in YCoCg, 0.1 of what's now once settled. What has no motion of its own: particles, what
  blends, other orders, morphs, an Instances' own instances, reflections. +0.14 ms and +6.7 ms.
- **FXAA**: after the tonemap and a game's own passes, from the picture alone, +0.02 ms and +0.94 ms.
- **A game's own passes**: `Camera.AddPass` runs a Shader whose file says `#define FBE_PASS` as a
  full-screen pass, cooked as a game's other shaders are. Its `pass(uv, color, depth)` gets what's
  drawn so far, the camera's depth in meters (its first sample's, if the camera has samples), and
  its UV across the camera's viewport, plus the parameters and layers of the Material AddPass gives
  back, each layer at its own index. Colors in and out are premultiplied by their alpha, and in
  stored values they're the bytes. Passes run in the order they were added, after the tonemap and
  grade and before FXAA, on any camera, into a target or the screen. Each but the last goes into an
  image of its own, as near the target's format as there is, at one sample a pixel. A pass no
  pipeline can be made of, last or between two, is reported once by name and left out, and so is
  one reloaded as no pass. With none added, nothing more is drawn. A scene file keeps them by their
  shaders' files.
- **Extract, then draw**: after UpdateWorld, the scene is read into render lists (visible
  objects, sorted), so drawing never reads the live scene; a render thread can take drawing over
  later without changing the API.
- **PBR** is pbr.slang: color and layers its base color; metal-rough, normal, occlusion, and
  emissive maps read at run time, not by pipeline key; a surface's optional tangent stream, or a
  pixel's derivatives; a World's environment beside its ambient; a PBR base color is saturated.
- **A camera's HDR** is its own choice, off at first: an image of half floats at its target's
  size, then a full-screen pass into its target, so light past white is kept until then. All it
  draws goes through this, UNLIT, VERTEX, and its clear color too: white is 0.869 through NEUTRAL,
  0.673 through ACES, 0.5 through REINHARD, so what has to stay white wants NONE or a camera of its
  own, and an exposure of 0 clears to black. The order in that pass: light plus bloom, exposure,
  tonemap, color grade, gamma; a target stored as sRGB then encodes it. The grade is the ASC color
  decision list, slope, offset, power, then saturation, on linear values after the tonemap. For
  partly covered pixels the curves run on rgb over alpha, multiplied back after. At alpha 0, light
  is added over what's under it, graded by what that adds, so an offset lights no empty pixel and a
  non-clearing camera leaves what's under it alone.
- **Bloom**: what's past a threshold, fading in from half of it, down a chain from the camera's
  viewport to 8 to 15 texels on its short side, 13 taps down with Karis's average on the first
  level, a tent up. A level's worth is fixed from the coarsest, 0.8 of what's left by the one
  before, with the finest taking the rest, so the glow is at the same part of a view at any size.
  It's added before exposure, and over partly covered pixels as a layer of its own. A viewport
  under 16 pixels on its short side has none.
- **Which material a surface draws in**: a mesh's own for that surface
  (`mesh.SetSurfaceMaterial(surface, material)`), else the mesh's for all (`SetMaterial`), else
  the surface's own in its geometry. So one copy of a model is re-skinned with no geometry copied
  and the geometry's materials untouched. It's one function (mesh_material) that drawing, shadows,
  occluders, and decals all ask. It's by the surface's index, kept across a change of geometry,
  shared by copies, and saved by scene files as `surface_materials`, a list by index with "" for
  a surface without.
- **One material system, three shading models**: PBR, UNLIT, and VERTEX (per-vertex lighting,
  for a retro look). Texture layers with blend modes and their own UV sets, lightmaps (SCP:CB's
  rooms are lightmapped), fog, and alpha all go through the same pipelines, as specialization
  constants, so any mix of them draws in the same pass.
  UNLIT and VERTEX are the fixed-function look, so they work in encoded values: layers, ADD, ×2,
  and fog on what's stored, with only the final color converted to linear for the target; PBR is
  linear throughout. VERTEX's light is `range / distance` with no end, past 1 within its range, as
  DirectX 7's attenuation of `1 / range` alone is, and only the lights' sum is clamped, per vertex
  before texturing, from 8 shown lights at most: all of 8 or fewer, in the tree's order, and of
  more, each draw's own 8 that light it most, directional ones first, then by a light's distance
  from the draw's bounds over its range, which is what `range / distance` falls off by, and of
  those alike the first made, so the choice holds from frame to frame (lights_for); PBR keeps
  KHR_lights_punctual's window, which clusters need. Range means each in its model. A Texture has
  an alpha flag, which AUTO blending honors. A Texture's mipmaps are made from its first level by
  the GPU, or a game writes a level of its own (`WriteLevel`), which leaves the others as they are,
  as for mipmaps that keep what an alpha cutoff keeps; a write of the first level makes them all
  again (2026-11-05).
- **Lights**: clustered forward, so the many small lights of a facility work, per pixel or per
  vertex. A point or spot light ends at its range, as clustering needs, and falls off inside it as
  glTF's KHR_lights_punctual says, the inverse square windowed to 0 at the range, in every shading
  model. PBR draws take the clusters' lights; VERTEX draws take lists of their own, the lights
  that reach them, at most 8 in the tree's order, so a light by an off-screen vertex still lights
  it. A mirrored world matrix is a pipeline key bit of its own, as the front face is baked into a
  pipeline. Shadows come with E6.
- **Order and depth**: material orders other than 0 neither test nor write depth and draw
  furthest first, behind the scene or over it, as Blitz's EntityOrder did; in order 0, opaque
  draws test and write depth, by pipeline, material, and nearest first, and what blends only
  tests it, furthest first. Each draw carries its pipeline key (shading, blend, alpha cutoff,
  vertex colors, sides, fog, depth), which a texture layer's part joins when textures land.
- **Render to texture**: any Camera can render into a Texture (security monitors, mirrors,
  portals), and post effects run per camera.
- **2D** draws after 3D, in the same frame graph, into the window or into a Texture; pixel
  access (`Lock`, `ReadPixel`, `WritePixel`) works on a CPU copy, uploaded or read back once per
  frame, never per pixel.
- **Text** is FreeType's rasterizing and HarfBuzz's shaping, statically linked, into glyph
  atlases (the user, 2026-10-31).
- **Names**: fbengine's GPU image is `Texture`, made from a file or a std.image `Image`, and its
  `Font` lives in its 2D module, qualified where a file imports both (the user, 2026-10-31).
  A 2D drawable is a `Sprite2D`, which a Canvas draws; `Sprite` is the scene's billboard entity,
  as Mesh and Camera are entities (2026-10-31, as Godot names its Sprite2D and Sprite3D). A
  Canvas's blend is `Blend2D`; a Material's is `Blend`.
- **Shaders** are Slang, compiled to SPIR-V when the engine's built and embedded in the DLL
  (the user, 2026-10-31).
  Games' own shaders (E6) come with the asset pipeline's build step.
- **Intel's Windows driver** crashes compiling what reads memory through pointers to structs, as the
  scene's, the canvas's, and a game's own shader's modules do (32.0.101.7095, on a UHD Graphics;
  exactly what it crashes on isn't known). So each of those is compiled a second time, with
  FBE_READS_UINTS, from the same source: shaders/address.slang's `At<T>`, a pointer in the first, is
  a 64-bit number in the second, whose structs are read as uints and put together. The scene's second
  module is, to the byte, one that compiled there; 2D's does both things that did apart, and an own
  shader's was never run on that driver. It's given only where the driver is
  VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS (device_t's `reads_uints`), which then needs shaderInt64 to
  start; every other driver, Mesa's for Intel too, has the first. The other shaders, and a game's
  full-screen pass, have one module, which it compiles as it is. A cooked shader holds both, the
  second two to three times the first; one without the second is refused on that driver, never given
  to it, and the second is validated as it's cooked and where it's given, so another driver's load
  doesn't wait for it. A pointer in a second module to anything but a uint fails ctest's gpu.spirv
  (tools/check_spirv.py), and a game's cook. FBE_INTEL_SHADERS=1 in the environment gives any GPU the
  second modules, for tests only, as ctest's gpu.intel_shaders has it (2026-12-28).
  A shader of its own sees, as it moves a vertex, where that vertex's instance is in its Instances'
  space (`MovingVertex.place`, 0 for what isn't an instance), so each of a field of instances moves
  on its own beat with no parameter of its own; an Instances culls each instance by its geometry's
  cull box, as a Mesh does, for what its shader moves out of its bounds (2026-11-05).

## Assets

- Paths are std.vfs's (`res://`), with folders in development and pak files in a release.
- Loaders are C++ (fastgltf, KTX, stb_image), on worker threads.
  `Assets.Load<T>(path)` loads now; `Await Assets.LoadAsync<T>(path)` loads on a worker, and the
  Task completes on the main thread at a Flip, or at a tick of the main scheduler while FB waits.
- A cache keyed by normalized path hands out the same asset again, refcounted; `Free()` and the
  last reference let it go.
- A glTF names its buffers and images by paths from its folder or `res://` paths, and a game
  reads URIs of its own, as ids like `scpcb:textures/wall.png`, with `Model.SetUriResolver`: a
  `Sendable Func` given each URI and the model's `res://` path, giving the path to read or Null
  for the URI as it is. What a URI means is the game's, not the engine's (the user, 2026-12-19).
  The native loads call it on the workers through a C Callback, and fbengine_tools' cook asks the
  same resolver, for the model's release path, so a pak's models read what their folder's do.
  What's known, cached, and watched for hot reload is the `res://` path it gave.
- A glTF's image that's a file of its own, a URI image, has one texture that every model naming
  the file shares, whatever folder or model names it: it's known by the file's normalized `res://`
  path and a hash of its bytes, and by how it's made, the color space it's read in (sRGB for a
  color, linear for a map), its mipmaps, and its sampling (filter and wraps), so the same file read
  another way is another texture. The first model to want one makes it; a load that finds one
  there leaves the image undecoded, keeping its file's bytes in case it's gone, or wanted another
  way, by the time the model's made; each model, material, and entity holds it, and it's freed
  after the last lets go, which the texture area tells the assets area, whose list holds nothing.
  Its `Texture.Path` is the image file's, not a model's. A changed file is another hash, so hot
  reload makes each model reading it again, the first making the new texture and the rest sharing
  it, and the old one goes with the last model made of the old file. Images inside a model's file
  (a buffer view, a data URI, a GLB's) are that model's alone. The coordinator's decision,
  2026-11-10: a game's pack named 526 image files 2,037 times, more textures than an Apple M3's
  bindless set of 1,116 holds.
- A game's `[build]` names fbengine_tools' step, `step/game.fb`. Its files are in `assets/`, and
  each build the step writes its module `res`, the typed references to them, with a `Mount`: a
  debug build mounts `assets/` and watches it for hot reload, and a release cooks it into
  `build/<name>.pak`, each file again only when it or its settings change, and mounts the pak
  beside the executable or in a macOS bundle's Resources. The game has no folder of the PC it's
  built on: for `fb run --release`, whose executable is elsewhere, the pak is in the `build/` of the
  package fb says in FUTUREBLITZ_PACKAGE, or, as fb up to 1.5.4 doesn't, where a note in the user's
  cache folder says, by the random name the step gave the build. Both are read only for what fb runs.
  The native libraries name their sources without their folders (cmake/source_names.cmake). The cooker's written paks are stored
  zips, a file at a time, with Zip64 where sizes or counts need it. Names starting with '.' aren't
  in a folder mount, a pak, or the references, and Thumbs.db and desktop.ini aren't in the last
  two.
- A game with a `pak.key` has its release's pak encrypted (native/fbengine/vfs/sealed.hpp): not a
  zip, but a header, each file sealed with XChaCha20-Poly1305, its name authenticated with it, and
  the index of names sealed last, all by Monocypher. The key, compiled into the game by `res`,
  makes the key that seals, the key that makes nonces, and an id, by keyed BLAKE2b. A nonce is of
  the file's name and bytes, so an unchanged file is the same bytes in every build and a store's
  patch stays small; the bytes are read twice as they're written, for the nonce, then to seal
  them. A file's read whole and checked before it's given; the index is checked as it's mounted.
  It's against unzipping a game's files, not against someone who takes the key from the
  executable. Mods' paks and debug builds' folders aren't encrypted, and a pak mounted with a key
  has to be encrypted with it (2026-11-16).
- Hot reload loads a watched file's assets again only when the file's size or its write time isn't
  what their loads read: each load keeps, for every file on the disk it read, its own, its sidecar,
  and what its file names, the size and write time it had just before it was read, a model's
  buffers and images too, so one written as it's decoded is loaded again; and what a watcher
  tells of is checked against those once it's settled. A watcher tells of more than writes, as
  std's on Windows did of a file that was only read, which reloaded it and all that read it; that
  changes neither, and does nothing. What a load read is kept by its asset's type and path, so
  two types' assets of one path, which may read other files and at other times, are each loaded
  again until each has read it as it is, and it goes with the asset's entry from the cache. A
  reload that fails keeps what it read too, so a file that doesn't load is told of once, not at
  each thing its watcher tells, until it's written, and it depends besides on what it tried to
  read, so a model naming a buffer that isn't there yet is loaded when that comes. An asset that's
  gone without the cache being told has what it read let go at the next reload of its path. A
  file isn't said to be what its assets read while one of them is loading for the first time,
  which may have read it before a write. A sidecar's write loads its asset again once. A model
  loaded again keeps what a game set on each Material the file says nothing new of, in its
  entry, the names of the images it reads, and their samplers: found by its name, or else its
  number if the file has as many as it had (the new one takes the old one's settings, its
  textures are followed to the new file's, and whether it draws vertex colors is the new
  meshes'). One the file's changed is the file's, as is one that read a texture of the model's
  a game's freed, and `Assets.OnReload` runs a game's hook as each asset's loaded again, or
  couldn't be, to give it its look. The write
  time is the file system's own, 100 ns on Windows and nanoseconds elsewhere, not the C++
  library's, which is whole seconds on Windows. That's how finely it's kept, not how finely it's
  given: Linux gives a write the kernel's clock as of its last tick, 1 to 4 ms before (kernels
  from 6.13 a finer one, once the last has been read), so two writes within a tick have one
  write time. A write that keeps the size and has the write time the load read isn't seen, then,
  a fix of a file that didn't load among them, the failed reload's stamp being kept: an editor's
  save, long after the last, is seen; a tool's two writes of one size in a row may not be. The
  tests' writes that must be seen are given a write time of their own (tests/written.fb), not
  left to fall in another tick. `Assets.Reload` loads a path again whatever's changed. An asset
  taken in place is what
  its file says again: a Model's materials have the
  file's shading, layers, maps, and textures, and its surfaces the file's materials, so what a
  game set on them after loading is the game's to set again, from `Assets.Reloaded()`. The
  coordinator's decision, 2026-11-10, for 1.1.0, whatever std's watcher reports.
- A model's image that's a file of its own has the color space the model reads it in, in a debug
  build and a release alike: a color for a base color or emissive texture, numbers for the rest. A
  debug build decodes the PNG or JPEG so; the cooker, for an image whose sidecar doesn't say
  `srgb`, cooks it as the glTFs naming it read it, and one read both ways both ways, the numbers
  beside it as `<name>.linear.ktx2`, which a load that reads it as numbers alone looks for first. A
  sidecar that does say `srgb` wins, and one that says the other of what a model reads is an
  INVALID_DATA error naming the model and the sidecar, at that model's load and in the cook. A
  material in one model that reads a color's image as numbers too reads the color's texels,
  undecoded, as before. The coordinator's decision, 2026-11-10: a game's lightmaps with no
  sidecars were linear in debug and sRGB in its pak, where their models couldn't be read.
- The engine loads modern formats only: glTF for meshes, scenes, and animation; KTX2, PNG, and
  JPEG for textures; OGG, WAV, FLAC, and MP3 for sound. Converting anything else is a game's own
  tooling, outside the engine and the language (the user, 2026-10-31).

## Threads

- The API is the main thread's (`@MainThread`). Inside, the C++ core has one job system, a
  worker per core less one, which asset decoding, culling, animation, and collisions use;
  Jolt runs on its own pool.
- Nothing calls into FB from a worker; finished work is queued and handed over at Flip, and at
  the main scheduler's ticks while FB waits without one.

## How packages work together

- `Frame.OnFlip(hook)`: a package registers what it does each frame (audio moving its listener
  with a camera, physics syncing bodies to entities), so a game doesn't call each package's
  update itself. Hooks run in Flip, in registration order, before `Scheduler.Main.Step()`.
- fbengine_audio's 3D sound and fbengine_physics' bodies follow entities through fbengine's FB
  API, read in a batch per frame.

## Testing

- C++ unit tests (Catch2) per area; FB tests (`fb test`) per package; examples that ctest runs.
- **No windows**: SDL's offscreen video, and Vulkan on lavapipe (Linux and Windows) and MoltenVK
  (Apple silicon) in CI.
- **Golden images**: a test renders on lavapipe, which is the same on every machine, and compares
  with a checked-in PNG within a tolerance (per pixel, and how many may differ). A tool rewrites
  them on purpose, and a changed image is reviewed like code.
- Performance budgets per milestone, measured on the user's machine.
