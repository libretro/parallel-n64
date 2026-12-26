# AGENTS.md

Rules for anyone, human or agent, changing this core. Accuracy comes first:
the same guest-visible bytes, order and timing. Within that, the goal is that
a game never hitches and no work is done that the hardware did not need done.

## First rule: never compile a pipeline on the draw path

A shader, program or pipeline is never compiled because a draw needs it. That
holds on the emulation thread, the RDP command thread, the GL context thread and
anywhere a draw waits for the result, on a cold cache as much as a warm one.
"Only the first time" is the hitch this rule exists to stop.

- Everything a game can reach is built at content load, or by a worker or the
  driver's own threads without anyone waiting for it.
- On a miss, draw with something already built that renders the same. If nothing
  can, skip the draw; never wait.
- A new shader variant, pipeline key or special case joins the load-time build in
  the same change.
- Content load is the only place that may wait for a compile.

Not there yet, most urgent first. These are debts, not precedent:

1. GLideN64 on GLES2, which has no ubershader, compiles on the draw path.
2. `mupen64plus-video-gln64`, `mupen64plus-video-rice` and
   `mupen64plus-video-glide64` on GLES still compile a combiner never met
   on the draw path: their shared shader option is off there by default,
   as its uniform-driven program may cost weaker GPUs too much (unmeasured).
   On desktop GL it is on by default: a shared program built at load
   draws a combiner never met while its own links behind (parallel shader
   compiles), else all session, the next load building it from the
   journal (`glitch64_combiner.c`, `ShaderCombiner.c`, `RiceCombiner.c`);
   a program that did not link is drawn by the shared program too. Only a
   shared program that did not link, or the option turned off, brings the
   compile back. Rice and glN64 on Vulkan compile nothing on the draw path
   (`RiceVk.c`, `gln64Vk.c`).
3. paraLLEl-RDP does not wait at load for the pipelines built ahead (on a cold
   driver cache that took minutes and looked like a hang), and a compute or VI
   stage has nothing else that renders the same: until the worker has built
   one, a draw that needs it builds its own. Cold cache only.

## Second rule: no allocation mid-game

Nothing allocates while a game runs: no `malloc`, `new`, growing container or new
GPU object on the emulation, RDP, render or audio paths. An allocation mid-game is
a stutter, and "only when it first grows" is the same stutter.

- Allocate at content load, context reset or a resolution change, sized for the
  worst case the guest can ask for.
- Past that size, flush, drop or recycle something already allocated. Never grow.
- A new per-frame or per-draw path brings its storage with it, in the same change.
- Pools and fixed tables are the default; a free list costs nothing to pop.

Not there yet, in GLideN64. These are debts, not precedent:

1. New frame and depth buffers are created when a game first draws to them, list
   nodes, textures and FBOs alike (`FrameBufferList`, `DepthBufferList`). A
   colour or depth buffer's texture of a shape let go before takes that one's
   storage (`gli_textures_fb_storage`), detached from every frame buffer it
   was attached to when let go and cleared as new storage is; one of a new
   shape, a renderbuffer, and the FBOs are still made. On Vulkan the main
   frame buffer's colour and depth images, of the screen's size (and the
   single-sampled ones it resolves into, with multisampling), are made at
   load and taken from the stock (`vkr_texture_stock`), and the
   framebuffers it draws and resolves its depth with are built for them at
   load (`vkr_framebuffer_stock`). An image of another shape, one level,
   made mid-game is written down in the cache file, under the game's frame
   buffer settings (screen size, resolution factor, multisampling), and
   made at the game's next loads with those settings; from then on one
   let go of that shape is kept, not made again (`vkr_on_shape_made`, up
   to 64 such shapes): a game's first session still makes them. An FBO is a
   slot in a fixed table, and a framebuffer built is kept for the views it
   holds (`vkr_fbc`), so a frame buffer handed images let go or stocked
   finds theirs already built; a pair not seen before is still built.
2. The texture cache's entries are a pool made at load, but a slot's GPU
   texture is made on its first use and its storage made again for each
   texture of another shape loaded into it (`Textures.c`). On Vulkan,
   images of the shapes games load most are made at load and kept, and so
   is one of up to 64x64 let go (`vkr_texture_stock`): a texture of such a
   shape takes one, no image made. One of another shape, one level, made
   mid-game is written down in the cache file (a shape record of the
   game's) and made at the game's next loads, as many as it made, while
   they fit in a quarter of the memory budget (`vkr_on_shape_made`): a
   game's first session still makes it, its later ones do not; one with
   mipmaps is still made. The
   cache's storage is held to a budget, half of the free video memory the
   backend reports at init (`getTextureMemoryBudget`); past it the least
   recently used textures' storage is deleted, mid-game.

In paraLLEl-RDP, one fallback stays, by choice: the timeline worker's nodes are
reserved at load (`rdp_timeline_reserve`: 64 for waits and timeline values, 4
for readbacks of the most copies one can have), and only with more in flight
than that is one made (`rdp_timeline_t.grown`). What would bound it is the RDP
thread waiting for the worker, which the frame path forbids; a node made is
the lesser cost. Raise the reservation rather than add a wait.

GLideN64's Vulkan renderer does the same with device memory: its blocks are
made at load (`vkr_reserve`: the textures' share, and colour and depth
buffers of the screen's size, each in the memory type its images take), and
only past them is one made mid-game (`vkr_renderer.grown`); with
`GLIDEN64_VULKAN_STRICT` that aborts. Raise the estimate in
`reserve_memory` (vk_ContextImpl.c) when it does.

## Method: the speed of light

Compare a path with what the hardware must physically do, not with the last
build. For the path you touch, write down the least it could cost: bytes
moved, conversions, driver calls, waits. Everything above that is a defect to
remove or a cost with a named reason to exist.

Work in this order:

1. Remove the work: no representation, copy or wait without a consumer.
2. Keep data where it is: mutate in place, write the final form once, lend it.
3. Prepare ahead what cannot be removed, off the frame path.
4. Only then schedule what is left better.

Moving a copy to another thread is not removing it. Removing a required wait
is not throughput. Any measured or provable gain is welcome however small; if
part of an optimization is risky, do the safe parts first and then the rest.

## The frame path

The frame path is `retro_run` and everything under it: the emulation thread,
the RDP command thread (`command_ring.c`), the timeline worker, the GL context
thread, the RSP JIT and the angrylion workers (`parallel_al.c`). On it:

- No shader or pipeline compile, no JIT growth that can be done earlier.
- No heap allocation. Allocate at init or on a resolution change.
- No file I/O, no logging, no profiling counters in release builds.
- No lock of any kind, no sleep, no device or queue idle.
- No wall-clock reads to decide anything. Host time never drives guest time.
  One host-side exception, named: paraLLEl-RDP submits recorded work to the GPU
  1 ms after the last submission (`rdp_submit_due`), so the GPU is not left idle
  between batches. It decides only when work reaches the GPU, never what is
  drawn, and the frames are the same without it.
- The emulation thread never waits on a worker. The exceptions are the guest
  dependencies below, and they are named, not added to.

Required waits are the ones a guest or an API contract demands: the
`synchronous` RDP option at `SyncFull`, CPU reads of GPU-written RDRAM,
savestates, teardown, `wait_sync_index`. Name the producer and the consumer of
any wait before keeping or adding one. Nothing waits on the pipeline worker,
at content load either: a load that did took minutes on a cold driver cache.
The machine is never held back for it either.

These also still break the rules: the pipeline compiles listed under the first
rule, and the paraLLEl RSP JIT, which compiles blocks on first use and allocates
`cached_blocks` nodes.

## Shaders and pipelines

Know which layer you are changing. Having one does not give you the next.

| Layer | Where | Scope |
| --- | --- | --- |
| Prebuilt SPIR-V | `shaders/slangmosh.h` (picked by `shader_bank.c`), `upscaler_shaders.h` | every device |
| Recipes (what to build) and the driver blob, one file (`<system>/parallel-n64/parallel_rdp.cache`) | `rdp_pipeline_files.c`, `pipeline_record.h` | portable / one device and driver |
| Live `VkPipeline` | `Program::get_pipeline` | this device |
| GL binaries / keys, one file every game shares, the binaries by the options they were built with (`shaders/GLideN64.OpenGL.cache`) | `glsl_ShaderStorage.c` | GL vendor and version / portable |
| glN64 and Rice: keys, one journal every game shares, each session's after a line of its game (`shaders/gln64.keys`, `rice.keys`) | `CombinerKeyJournal.c` | portable |
| Glide64 on GL: combiners' sources (with the games that compiled them), one file every game shares (`shaders/glide64-opengl.cache`, `glide64-gles.cache`) | `glitch64_combiner.c` | GL shader version / portable |
| Glide64 on Vulkan: combiners (with the games that drew with them) and the driver blob, one file every game shares (`shaders/glide64-vulkan.cache`) | `glitch64_vk_cache.c` | portable / one device and driver |
| GLideN64 on Vulkan: the driver blob and the keys, one file every game shares (`shaders/GLideN64.Vulkan.cache`) | `vk_cache.c`, `vk_ContextImpl.c` | one device and driver / portable |
| Rice on Vulkan: combiners (with the games that drew with them) and the driver blob, one file every game shares (`shaders/rice-vulkan.cache`) | `RiceVk.c`, `glitch64_vk_cache.c` | portable / one device and driver |
| glN64 on Vulkan: the same, in its own file (`shaders/gln64-vulkan.cache`) | `gln64Vk.c`, `glitch64_vk_cache.c` | portable / one device and driver |

A cache file is written only where what it holds changed: a session that
meets nothing new writes nothing (`tools/ci/vulkan_cache_files.py`,
`tools/ci/gliden64_keys_journal.py`, `tools/ci/parallel_rdp_pipelines.py`,
`tools/ci/glide64_gl_cache.py`, `tools/ci/gl_keys_shared.py`).

### parallel-RDP

- Shaders stay prebuilt SPIR-V. No runtime GLSL compiler, ever. After a
  shader change regenerate `slangmosh.hpp` (see the parallel-rdp README),
  turn it into the C the core builds with `tools/slangmosh_to_c.py slangmosh.hpp`,
  run `tools/rdp_no_storage_8bit_bank.py` and then its `--check` and
  `tools/slangmosh_to_c.py --check`.
- A draw never waits for a variant. Specialised rasterizer variant ready:
  use it. Missing: `flush_pipeline_state_without_blocking` fails, the variant
  goes to the "RDP Pipelines" worker, and this dispatch runs the generic
  variant (spec mask 7), which produces the same pixels. Never skip a draw,
  never substitute an approximation, never wait.
- Every new pipeline goes through the records (`recordable`) so a warm run
  builds it ahead. A warm run must build none on the frame's threads.
- A new compute or VI pipeline joins `queue_known_pipelines` in the same change,
  through the state setter its draw uses, so a cold run builds it at load too.
  `tools/ci/parallel_rdp_pipelines.py` holds a first run to none on the frame's
  threads. The other lanes skip this: it takes a software driver most of a minute.
- Content close starts no compile: the worker drops what is still queued,
  ahead or asked for by a draw, and only the compile already in the driver is
  waited for. The frontend lane counts the pipelines begun after
  `context_destroy`: none.
- Nothing waits for the pipelines built ahead, at load or later, and the
  machine is never held back for them: a draw that gets to one before the
  worker builds its own. Only the test hosts wait, at load
  (`PARALLEL_RDP_TEST_WAIT_PIPELINES`). Specialised rasterizer variants are
  never urgent: the generic variant covers them.
  `tools/ci/parallel_rdp_pipelines.py` (as a frontend) runs without that wait:
  load must return at once and every frame must be presented.
- Each bit in the specialization constants multiplies the variants. Fewer
  permutations beat compiling them faster. Prefer state read from buffers
  unless a specialisation is a measured win.
- `normalize_static_state` and `normalize_combiner` may drop a field only when
  no shader path reads it in that mode. Prove it: identical frames and a
  passing `rdp-validate-dump` (`DUMPING.md`), including `--sync-only`.
- Pipeline identity is the complete recipe: program and shader hashes, static
  state, spec constants, render pass. Zero padding before hashing. A hash-only
  lookup may lose speculative work, never make a draw wrong.
- When the meaning of a record field changes, bump
  `PIPELINE_RECORD_LIST_VERSION`, even if the size did not change.
- A foreign, damaged or short cache file is a miss, never a crash or an abort.
  The list only grows by union, capped at `PIPELINE_RECORD_LIST_MAX`, oldest
  out. Save only after no thread builds pipelines, and only when it changed.
- A finished pipeline publishes in its own entry at once. Never hold it behind
  an older unfinished job.
- Do not add workers or capacity because a queue looks idle or busy. Measure
  miss-to-adoption time first. Admission counts results not yet consumed.
- Publish complete jobs: fill, then release-store. Nothing in a queued job may
  point at a stack or at storage the producer can reuse.

### Compile cost

- Smaller SPIR-V does not mean faster driver compile. Bytes and instruction
  counts are not the result; the first-use driver time of the worst variant
  is. Reject a change that is smaller but compiles slower, and say so in the
  commit message.
- A validator pass does not prove correctness. Valid SPIR-V can compute the
  wrong value; only pixel results decide. Add a negative control for new
  checks: break the code on purpose and see the check fail.
- Do not relax precision, reassociate, or fuse arithmetic for compile speed
  unless the result is identical on every input the RDP can produce.

### GLideN64 and the other GL plugins

- GL calls stay on the context thread. `glsm` state must be restored for the
  frontend; do not move a compile to a worker without a shared context and
  explicit ownership.
- On a combiner miss, where the driver compiles on its own threads
  (`GL_KHR_parallel_shader_compile`), the ubershader
  (`build_async` in `glsl_CombinerProgramBuilder.c`) draws while the key's
  own program compiles. A driver without the extension stays on the ubershader
  until the next load builds the keys from the journal. It must draw the same:
  anything added to `compile_combiner` goes into `uber_combiner` too, and
  `tools/ci/gliden64_ubershader.py` holds the two to the same frames, with
  `GLIDEN64_GL_STRICT` aborting on a draw that has to compile.
- Every ubershader variant is finished at load, and every copy and fill key is
  built at load (`_buildFixedKeys`). Nothing else may be waited for.
- GLES2 has no ubershader and still compiles on a miss, so a miss must be correct
  first. Cut misses through `CombinerKey` canonicalization and shader storage.
- Bump `m_formatVersion` when generated shaders or the binary layout change
  and `m_keysFormatVersion` when a key's meaning changes.
- Poll `GL_COMPLETION_STATUS_KHR` before asking anything of a program being
  compiled. Asking for link status or uniform locations early serializes the
  driver.
- New file access uses libretro-common `file_stream`, not iostreams.

### GLideN64 on Vulkan

- Written from the ground up in MSVC C89 under
  `src/Graphics/VulkanContext/` (`vk_spirv.c`, `vk_shaders.c`, `vk_renderer.c`,
  `vk_device.c`, and `vk_ContextImpl.c`, which maps GLideN64's context calls
  to the renderer). New code here stays C89.
- The rest of GLideN64 moves to C89 a file at a time, leaf files first. A moved
  file goes on `GLIDEN64_C89` so it stays moved; its public functions take a
  `gli_` prefix, because the other plugins export the same C names.
- There is no GLSL and no compiler. Shaders are written directly as SPIR-V;
  every module goes through `test_gliden64_spirv`. One writer gives both the
  generic shader (combiner read from push constants) and each combiner's own,
  so a known condition writes only the arm that runs.
- A draw never waits and never compiles: without its own pipeline it runs the
  generic one, which draws the same, and the job goes to the worker. `prewarm`
  builds every generic and special pipeline at load, the only wait there is.
  Which there are is said once, for every backend, in `vkr_states.c`: the
  blend pairs and depth tests that come together, no other
  (`test_gliden64_states` runs every render mode against the list, both
  ways), into each target. The start waits for them all, so a new state is
  first kept out of the pipeline: set beside it, or told to the generic and
  special shaders in the push block (`vkr_shader_config.folded`: culling,
  clipping in depth, a rect's vertices). The strict mode
  (`GLIDEN64_VULKAN_STRICT`, on D3D12 and Metal too) aborts on a draw whose
  state is not in the list.
- Blending and depth clamp are dynamic state where the device allows
  (`VK_EXT_extended_dynamic_state3`): a state left out of the pipeline key is
  a pipeline never built. `GLIDEN64_VULKAN_NO_EDS3` runs the other path, and
  `GLIDEN64_VULKAN_NO_EDS` that of a device with no dynamic state at all. A
  software driver takes megabytes for each of those: `*_NO_PREWARM` only lists
  them at load and builds the ones drawn with.
- Anything added to `compile_combiner` goes into `vkr_write_combiner` too.
  `tools/ci/gliden64_vulkan.py` holds Vulkan to GL frame for frame.
- Vertices and combiner values are written once, final, into the frame's
  ring. Values are the `CombinerValues` the GL backend also reads. Textures
  decode straight into the ring (`lendTextureData`) unless something has to
  read them back, which leaves no copy, and upload ahead of the render pass
  unless the image was already used in the commands being recorded.

### The same renderer on Metal

- `src/Graphics/MetalContext/`: `mtl_renderer.c` is one more backend of the
  `vkr_*` renderer (`vkr_dispatch.c`), on the frontend's `MTLDevice` and queue.
  All four plugins draw through it. It is C89 that sends its messages through
  the Objective-C runtime (`-lobjc`, no Metal framework); no `.m` file, and no
  Metal source, compiled or not.
- `spv_air.c` turns the renderer's SPIR-V into AIR and `air_writer.c` writes
  that as a `.metallib`, at load and on the worker. A SPIR-V instruction a
  writer starts to use goes in there too, and `test_air_shaders` runs every
  shader against its SPIR-V. An AIR form that is new to it is one only a Mac
  can say yes to: put it where the macOS lane loads it.
- What Apple's compiler writes a call of its own for is that call: a float of
  an integer is `air.convert`, never LLVM's cast (`air_native.py` refuses it).
- `objc_msgSend` is called as what the method is (`MTR_SEND`), every selector
  a system may lack is asked for first (`mtr_responds`), and what Metal hands
  out without a reference has an autorelease pool round it.
- A pipeline state has the blend and the colour mask in it, which the encoder
  cannot change. A combiner's own is the worker's; the generic, special and
  rect ones are built at load, for every state there is (`vkr_states.c`).
- Memory the CPU writes is written again once the command buffer that read it
  has completed. That is polled, never waited for: with every chunk still read
  one more is made and kept (`mtr_take`), the named exception to the second
  rule. The one wait for the GPU is a readback the caller needs now
  (`vkr_readback_ready`).
- Commands go in two command buffers, copies ahead of passes, committed before
  the frame is handed over. A clear is the next pass's load action, and
  nothing reads a target inside the pass that draws into it: a depth buffer
  sampled while it is tested against is copied first.
- The N64 depth compare's two images, storage images on Vulkan, are colours 1
  and 2 of the pass, which a fragment reads as its pixel has them: Apple's GPUs
  do that in the order of the triangles, which is what Vulkan's interlock is
  for. On another GPU, and where the system turns such a shader down at load,
  the plain depth test is drawn. With it on nothing is multisampled.
- Lines are quads: Metal's own are one pixel wide.
- Not there: the frontend's upscaler, paraLLEl-RDP (GLideN64 draws in its
  place).
- iOS and tvOS have no OpenGL: `HAVE_OPENGL=0 HAVE_VKR_METAL=1` compiles the
  plugins' GL code against pointers nobody fills in, with the headers in
  `libretro/glsym/nogl`, and asks for no GL context (`HAVE_VKR_ALONE`). On
  another driver than Metal or Vulkan such a build runs Angrylion.

### The same renderer on Direct3D 9

- `src/Graphics/D3DContext/dx9_renderer.c`, all four plugins through it, its
  shaders the same SPIR-V as shader model 3 tokens (`spv_sm3.c`), or as shader
  model 2 on a device whose vertex or pixel shaders are below 3.0. There is no
  HLSL and no compiler. Shader model 3's tokens do not change for the sake of
  2: what is only for 2 is behind `sm3_options.two`.
- Shader model 2 has 64 arithmetic instructions. A shader for it is written the
  short way (`spv_module.terse`, the same values), for the switches among its
  uniforms as they are (`sm3_two.known`), and what reads only uniforms is done
  by the CPU (`sm3_host_run`). One that still does not fit is written again
  with less in it (`SPV_LESS_*`, `dx9_fit`): none is left without a shader.
  Something new in a combiner has to have a short way too, or something to
  leave out.
- `test_sm2_shaders` holds the tokens to every rule of the model and says how
  many of what fit; with `D3DCOMPILER_DLL` set to Microsoft's
  `d3dcompiler_47.dll` its validator has to take them as well. A device's
  other lacks are in `two_init`; `lrhost_d3d9` with `LRHOST_D3D9_SM2` is such
  a device, and complains of what one would not do.
- A debt, not precedent: the device is one thread's at a time, so no worker
  makes shaders. A combiner's is made with its program, a client's at its
  first draw, and shader model 2's at the first draw in each state of its
  switches, on the draw path.
- Not there on shader model 2: the N64 depth compare.

### paraLLEl RSP JIT

Blocks are keyed by a hash of IMEM and built on first use on the emulation
thread. Treat this as shader stutter: the key must cover everything the code
depends on, invalidation must stay exact, and code memory must not move or
grow under a running block.

## Stutter

Attribute a hitch before fixing it. It can be a pipeline, an RSP block, an
upscaling allocation, an RDRAM readback, a GL compile or the frontend, and
they look alike. A cause needs direct evidence at that frame: the "Stalled
compile" warning, `PARALLEL_RDP_TIMELINE_TRACE`, `PARALLEL_RDP_BENCH`.

Never hide a stall with a skipped draw, a no-op fallback, a sleep, deeper
audio buffering or less guest work.

## Zero-copy and borrowed lends

Look for a copy to remove on every data path you touch. Say exactly what was
removed. "No CPU copy" does not mean no GPU transfer; "no roundtrip" means no
readback followed by re-upload of the same content.

Classify every copy before touching it: format conversion, immutable
snapshot, ownership handoff, API staging, or redundant duplicate. Only the
last is simply deleted. Find out why the others exist first.

A pointer is not a version. A consumer may reuse data only if producer,
content version, interpretation and lifetime all still match. Handles and
addresses get recycled, so a cache key needs a generation.

- A lend must outlive its last CPU and GPU consumer. State who ends it.
- Never hand a pointer to guest RDRAM to anything that outlives the guest's
  next write, unless the write is ordered against it. A bounded snapshot of
  mutable guest memory can be the correct and fastest design.
- Write the final representation once, directly into its destination: the
  ring slot, staging span, or frontend buffer.
- Reset counts rather than clearing payloads. Do not clear bytes about to be
  fully overwritten, but keep the zeros a hash or file format depends on.
- Prove full overwrite before skipping initialization.
- Copy or hash only the bytes the consumer reads. Use half-open, overflow-safe
  ranges; a pitch is a row stride, not an offset.

Lends in place, which must stay:

- RDRAM imported with `VK_EXT_external_memory_host`, with the page-diff path
  as the fallback (`PARALLEL_RDP_VERIFY_UPLOADS` checks it).
- RDP command lists run from where they are in `process_commands`.
- angrylion drawing into the frontend's lent software framebuffer.
- GLideN64's persistently mapped vertex rings and deferred readback slots.
- The VI downscale and deinterlace folded into the scale pass.

Keep rendered data on the GPU until a real CPU reader needs it, and batch that
readback at the dependency, in writer order. Synchronize the dependency, not
the device. Size barriers and flushes to the bytes concerned.

## Memory and GPU resources

- Capacity comes from the largest live set or the guest address space, not a
  number chosen to hide an allocation. Define exhaustion for every pool.
- Keep high-water storage; do not free and refetch per frame.
- Size caches from the device's real limits and budget. Never page.
- Use the smallest exact formats and no oversized targets. On tile GPUs: no
  needless clears, no mid-pass readback, discard what is not needed.
- Retire a resource only after every reader has finished, the frontend
  included. A display can outlive the submission that drew it.
- Warn-and-lower is correct where a device cannot fit a mode
  (`parallel_rdp_binding_fit.py`); crashing is not.

## Threading

- Lock-free always: `retro_atomic`, `command_ring.c` (SPSC), `rdp_worker.c`
  and `mpsc_stack` (MPSC), eventcounts for parking. No new mutex, no
  OS-specific atomics.
- Prefer one owner over any synchronization at all.
- Park idle workers with prepare, recheck, commit. Never spin indefinitely and
  never `sleep(1)` poll. A lock-free queue does not make the system wait-free.
- A full queue defers speculative work; it never blocks a draw or loses
  required work.
- Stop admitting, join, drain, then destroy, and retain results until then.
- Be conservative with core counts. Past 8 workers, parallel-RDP's replay
  costs more than it saves.

## Guest progress and accuracy

- Faster by doing less is a regression. Frame count, VI cadence, interrupts
  and audio totals must match.
- DP, SP and VI interrupts stay where the hardware puts them.
- parallel-RDP stays bit-exact with angrylion, hidden RDRAM bits included.
- Savestate load, reset and Run-Ahead must invalidate derived state.
- Timing and motion code goes by real time and gets smoother with refresh
  rate; nothing is tuned to 60 Hz.

## Quantization

Precision is lost only where the N64 lost it. Look out, in anything touched,
for precision thrown away on the host side for no reason of accuracy: in
audio, video, texture formats, colour and depth conversion, anywhere a value
changes width or type.

- A value is kept at the width the hardware gave it until the hardware itself
  narrows it. 5-bit channels widen to 8 by replicating bits, not by shifting
  (`x << 3` leaves white at 248).
- No narrower host format than the source: no RGBA4444 or RGB565 upload of
  texels that had more, no 16-bit target or depth where the guest's needs more,
  no 8-bit intermediate between two wider stages.
- No conversion there and back (float to integer to float, sRGB twice, a
  resample undone later), and no rounding in the middle of a chain: round
  once, at the end, the way the hardware does.
- Audio stays at the guest's sample rate and width until the frontend; nothing
  truncates where it should round or clips before the last mix.
- Dithering and the VI's filters are emulation: keep them bit-exact. Anything
  else that dithers, truncates or clamps needs a reason, in a comment.
- A fix says what was lost and shows it: the values before and after, and a
  test that fails on the narrower path.

## Measuring

- Do the measuring yourself. Keep counters and timers in `tools/` or
  uncommitted, never as runtime logging.
- Cold and warm are different experiments. Use
  `tools/ci/parallel_rdp_pipelines.py` for its cold, warm, warm-cache, foreign,
  damaged and cut cases. Never delete a user's caches to get a cold run.
- Time separately from correctness. Frame hashes and dumps
  (`LRHOST_HASHLOG`, `LRHOST_DUMPDIR`) cause the readbacks you are timing.
- Report median, p99 and max, not averages. Alternate baseline and candidate
  (ABBA) with nothing else running. Keep raw samples.
- Give the workload and denominator. A byte count is not bandwidth, and a
  microbenchmark is not FPS. Percentages from different runs do not add up.
- Keep bad results visible, including a regression inside a tolerance.
- lavapipe and llvmpipe prove correctness of a path, not performance, and not
  behaviour on real GPUs. Call GPU work unverified on hardware until it runs
  on some.

## Patch Manager

`libretro/patch_manager/` holds built-in enhancement patches for single
games. Each is a core option in the Patch Manager category, which is among
the options only while a cartridge that has patches is loaded (known by the
header's two check words).

- **Nothing kept outside the emulated machine.** A patch is words in the
  game's memory. Every frame `patch_manager_frame()` reads that memory and
  brings it to the option: a reset, a savestate from another setting and the
  option changed mid-game are one case.
- **Checks.** Games inflate their code into memory as they go, and one
  address holds different code at different times. A patch names words that
  are the game's own while the code it is for is there; it is in only while
  they are, and nothing is written otherwise.
- **Single words.** A write replaces one word of the game's code and stands
  alone, whatever the processor is doing. Code of a patch's own goes in
  memory the game never uses, is written before the words that lead into it,
  and stays there when the patch goes off.
- **The game's own pace.** A patch that shows more pictures runs the
  console's vertical blank faster (`pmv_rate`, for each 60 of the console's own)
  and has the game draw at each one; what the game counts, decides and reads
  from the pad happens as often as it did. `pmv_cpu_percent` is the CPU's time
  between two vertical blanks of the console's own. Both count only while
  the patch is in the game's memory (`vi_set_pace()`, `vi_pace.h`); the DAC
  plays at its own rate throughout.
- **No idle loops.** A patch's code never waits in a loop: it waits on what
  the game waits on. A loop of the game's own that only waits is fixed with
  the patch that meets it.
- **The game goes on from its own state.** What a patch changes for a
  picture (things put in between two ticks) is put back before the game's
  next tick, and what the game's own picture would have left for that tick
  (where on the screen each thing came) is what the tick finds. The gate is
  the game's memory compared with a run at the console's rate, bit for bit.
  What the code keeps is cleared as the patch goes in, and a patch with
  something to put back goes off in two steps (`pmt_idle_address`): the code
  is told, puts things back and says so, and only then are its ways in
  taken back.
- **Parts, each in once.** A patch is made of parts
  (`patch_manager_part_t`: checks, words, code, what the code keeps). A
  part can be of several patches - what FPS Unlock needs of a game's waste
  taken out is what Code Optimizations is - and it is in the game's memory
  once while any patch it is of is on, and out when none is. A patch's
  setting goes to its first part, and a part with a setting is of one patch.
- **Code Optimizations.** Where a game's own code does work it has no
  need to (the same thing made again, a wait that spins), the part that
  takes it out is a patch of this name, on to begin with (`pmp_default`),
  and a part of that game's FPS Unlock too. The gate is the game's memory
  with and without it, word for word, and its pictures; what cannot be the
  same is said, with how much it differs.
- **Graphics Enhancements.** A patch that changes the picture on purpose
  (more detail, farther drawing) is a patch of this name, off to begin
  with. The gate is the game's state with and without it - the player's
  position and action at the same moments of a demo the game plays by
  itself - and what the pictures show that differs.
- **Reduce Audio Latency.** A patch that hands the game's sound to the
  audio output sooner, where the game waited for a console's RSP that the
  emulated one does not need waiting for. Off to begin with. The gate is
  the sound with and without it, from the same savestate with anything
  the game draws randomness from (a game reading Count) held: the same
  samples, sooner by what was measured.
- **Expansion Pak Enhancements.** A patch that puts code or what it keeps
  in the 4 MiB the Expansion Pak adds, for a game that never uses them
  (check: with the Pak enabled, run the game's screens and see nothing
  but the boot's size test written there). Its first part needs 8 MiB
  (`pmt_min_words`), and without it the patch's other parts are out with
  it; the option is Auto (on, the default) or OFF. The gate is a build
  that redoes, at every place the patch saves work, the work it saves and
  compares: no difference. Keeping what it saves costs the first time;
  where that is on the game's path (a load), a faster way to the same
  result goes in with the patch so the first time is not slower.
- **Code in memory of its own.** The recompiler makes code again whenever
  the 4 KiB it lies in are written to: a patch's code shares none with
  what it keeps.
- **Guest code is built into a header.** A patch's code is C and assembly
  under `libretro/patch_manager/<game>/`, built for the VR4300 by its
  `build.sh` into a header kept in the tree; the core's build needs no
  cross compiler. `docs/<game>-fps-unlock.md` says how the game keeps time,
  what each rewritten place is and what was measured.
- `make platform=unix test_patch_manager && ./test_patch_manager` (in
  `check-core`).
- `make platform=unix test_kigold_guest && ./test_kigold_guest` (in
  `check-core`) steps a patch's guest code itself, in memory laid out as
  the game's: what a way in does at the game's vertical blanks is checked
  there, for each cartridge.

## What does not carry over from other cores

The disciplines above transfer from the Xbox and 360 work; constants and
mechanisms do not. The RDP has no guest shaders, so there is no microcode to
scan offline: its states exist only once the RSP produces them, and the
record list is the equivalent. Graphics pipeline libraries and multi-draw do
not fit a renderer that is mostly compute dispatches. The generic rasterizer variant
already is the fallback; do not add another.

## Before delivering

Build, with `make -j` matched to `nproc`:

    make -j$(nproc) platform=unix WITH_DYNAREC=x86_64 HAVE_THR_AL=1 HAVE_PARALLEL=1 HAVE_PARALLEL_RSP=1
    make platform=unix HAVE_PARALLEL=1 lrhost_vk
    make platform=unix lrhost_gl lrhost

Run what the change touches:

    make platform=unix check-core check-angrylion
    python3 tools/ci/check_cxx_runtime.py
    python3 tools/ci/check_vtables.py
    python3 tools/gen_upscaler_shaders.py --check
    python3 tools/rdp_no_storage_8bit_bank.py --check
    python3 tools/ci/parallel_rdp_regress.py --core ./parallel_n64_libretro.so --host ./lrhost_vk
    python3 tools/ci/parallel_rdp_syncval.py --core ./parallel_n64_libretro.so --host ./lrhost_vk
    python3 tools/ci/parallel_rdp_pipelines.py --core ./parallel_n64_libretro.so --host ./lrhost_vk
    python3 tools/ci/parallel_rdp_rdram.py --core ./parallel_n64_libretro.so --host ./lrhost_vk
    python3 tools/ci/gl_renderers.py --core ./parallel_n64_libretro.so --host ./lrhost_gl
    make platform=unix test_gliden64_spirv && ./test_gliden64_spirv
    python3 tools/ci/gliden64_vulkan.py --core ./parallel_n64_libretro.so --gl ./lrhost_gl --vk ./lrhost_vk
    make platform=unix test_air_shaders lrhost_metal && ./test_air_shaders 24
    python3 tools/ci/metal_renderers.py --metal-core <the core built with HAVE_VKR_METAL=1> --vk-core ./parallel_n64_libretro.so
    python3 tools/ci/angrylion_lend.py --core ./parallel_n64_libretro.so --host ./lrhost

Threading changes also go through the ThreadSanitizer lane in
`.gitlab-ci.yml`, and memory changes through `SANITIZER=address,undefined`.
A bug fix ships with a regression test in the same patch, shown failing on the
old code. Tests must build on Windows and Linux.

## Code and patches

- parallel-RDP and its glue use no C++ runtime (`check_cxx_runtime.py`). New
  self-contained modules are MSVC-compatible C89, like `rdp_worker.c`.
- Use libretro-common and its VFS rather than shims. Its files stay identical
  to RetroArch's; what a core needs goes into RetroArch first.
  Resync by copying, never merging. The generated GL tables
  (`glsym_gl/es2/es3`) are this core's own and live in `libretro/glsym/`.
- Keep comments short and commit messages concise.
- Deliver `git format-patch` mailbox patches, cut after fetching upstream and
  checked with `git am` on a clean checkout. Author:
  `LibretroAdmin <libretroadmin@users.noreply.github.com>`. No AI attribution
  trailers.
