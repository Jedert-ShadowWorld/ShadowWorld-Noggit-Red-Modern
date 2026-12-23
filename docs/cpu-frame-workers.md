# CPU frame workers

Retail preview prepares independent, already uploaded M2 animations on a persistent
CPU worker pool. The calling render thread also contributes; all jobs finish before
OpenGL uploads or drawing. Models with emitters or per-instance billboard animation
remain on the render thread. Fewer than eight eligible models execute inline.

The default worker count is `min(8, logical_processors - 2)` (zero on CPUs with at
most two logical processors). On a Ryzen 5 2600 this gives eight animation workers.
The existing asynchronous asset loader now defaults to eight workers on that CPU
as well; the two pools serve different phases and do not imply a guaranteed FPS gain.

QSettings overrides (restart Noggit after changes):

- `retail/animation_workers`: 0 disables parallel animation; maximum 16.
- `async_thread_count`: existing loader override, clamped to 1–16.

Retail MapView and WorldRender write aggregated `[Performance]` phase timings every
five seconds. These are wall times, including waits, rather than CPU sampling.
Compare the same scene, camera, preview settings and loading state before drawing
performance conclusions. No FPS improvement has yet been measured for this change.

`frame_workers` in the regression CMake project checks bounded parallel execution,
deterministic results, exact-once jobs, repeated dispatch, exception recovery and
the serial fallback. It can also be compiled directly from
`tests/frame-workers-main.cpp` with the source directory on the include path.

## Recovered Windows build optimization

The recovered build script previously cleared `CMAKE_CXX_FLAGS_RELEASE` and
`CMAKE_C_FLAGS_RELEASE`. The generated Particle.cpp command therefore had no MSVC
optimization option, despite using the Release configuration. The canonical build
script now always configures with `/O2 /Ob2` for C++ and `/O2` for C, including when
invoked with `build`, so an existing empty cache cannot silently persist.

This retains the existing CRT selection, assertions, floating-point settings and
CPU instruction target. It adds no fast-math or CPU-specific instruction flags.
Detailed frame timings remain enabled for a comparison of the same scene.
