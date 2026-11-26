# Incremental city builds

The default city build compiles eleven independent translation units in
`src/build_units/`. Each unit includes its layer's implementation files, keeping
unity compilation within the layer. Third-party implementation files remain
separate. An implementation edit rebuilds its owning object and relinks `City`.

| Translation unit | Implementation ownership |
| --- | --- |
| `base.cpp` | Base, OS backend, debug logging |
| `utility.cpp` | Coordinate conversion |
| `async.cpp` | Thread pool, HTTP, WebSockets |
| `gltf.cpp` | glTF loading |
| `render.cpp` | Rendering and Vulkan |
| `draw.cpp` | Draw commands |
| `misc.cpp` | Geometry, input, camera |
| `simulation.cpp` | Network loading, transport, replay state, and playback clock |
| `city.cpp` | Roads, agent visuals, terrain sampling, and tile loading |
| `cesium.cpp` | Cesium tile integration |
| `app.cpp` | Entrypoint and main loop |

Each layer unit has its own required header list. `core_inc.hpp` supplies common
base types, memory services, thread context, OS declarations, and debug macros.
Optional base utilities are included only by their consumers. `includes.hpp` is
an aggregate header used by the entry point and the monolithic build. The build
uses the third-party PCH, `pch.hpp`, except for `simulation.cpp`, which explicitly
skips it to keep rendering dependencies out of simulation.
Project headers and implementation files stay outside that PCH, so editing them
does not invalidate the expensive third-party precompilation.

Mutable allocator defaults, async thread-local state, application context,
OS backend state, Vulkan entry points, and debug logging each have one
implementation owner. Cross-layer functions have external linkage. Template
definitions live in separate `*_templates.hpp` files and are included after their
layer declarations. They remain visible to callers for instantiation; the template
files are not separate CMake translation units. `base_templates.hpp` collects the
base definitions, while `core_inc.hpp` includes the common `base_allocator_templates.hpp`
and `container_templates.hpp` definitions. Backend-specific rendering templates live in
`vulkan_if_templates.hpp`. Private Vulkan asset-manager templates remain inside
the rendering unit. Worker queue and timer
heap headers are included by `async_inc.cpp`, rather than by async API consumers.
`simulation/simulation_inc.cpp` owns simulation implementation files;
`city/city_inc.hpp` includes the public simulation client interface. There is no
separate JSON or OSM build unit.

## Building

Existing presets use the layer build automatically. Ninja can compile independent
objects concurrently:

```powershell
cmake --preset debug-no-asan
cmake --build --preset debug-no-asan
```

Add implementation files to the owning `*_inc.cpp`, or to its wrapper in
`src/build_units/`. Register a new layer wrapper in `CITY_LAYER_SOURCES` in
`CMakeLists.txt`. Do not add included implementation files directly as additional
CMake sources, which would compile their definitions twice. `clang-tidy-check`
checks the selected translation units.

The equivalent monolithic build is available for comparisons:

```powershell
cmake --preset debug-no-asan -B build/Windows/debug-monolithic -DCITY_MONOLITHIC_BUILD=ON -DVCPKG_INSTALLED_DIR="$PWD/build/Windows/debug-no-asan/vcpkg_installed"
cmake --build build/Windows/debug-monolithic --target city --parallel
```

Use identical compiler, linker, dependency, debug, sanitizer, and profiler settings
when comparing the modes. `CITY_MONOLITHIC_BUILD` is off by default. CMake's own
automatic unity merging is disabled for `city` to preserve these explicit groups.

## Measuring

```powershell
./scripts/benchmark_incremental.ps1 -build_directory build/Windows/debug-no-asan
./scripts/benchmark_incremental.ps1 -build_directory build/Windows/debug-monolithic
```

The script warms the build, touches five representative implementation files,
and reports median wall time over three builds per file. It verifies that each
edit compiles exactly one object and restores the original source timestamps,
without changing source contents. Raw results are saved in
`incremental-benchmark.csv` in the build directory. Run comparisons sequentially
with other builds stopped. Wall time includes shader dependency checks, compiler,
linker, and dependency-copy commands. Compiler-only durations are available in
Ninja's `.ninja_log`.

Header edits rebuild only the units that include them. For example, `city.hpp`
affects city and app; `gltfw.hpp` affects glTF and city; `async_heap.hpp` affects
async. Shared base headers still affect many units. Template edits rebuild their
consumers. PCH edits rebuild all
application objects. Clean builds trade repeated project-header parsing for
parallel compilation; the best grouping can vary by machine. Measure clean and
incremental builds separately before splitting a layer further. Linking remains
a substantial part of the measured incremental wall time.

### Historical measurements

The following measurements were collected in `fleet-owl` for the original layer
split. They are reference results for that version of the code, not measurements
of the current eleven-unit build.

Windows MSVC 19.51 debug builds with LLVM's linker, reused dependencies/PCH, and
three repetitions per edit produced these median times. Comparisons ran
sequentially on a machine with sixteen logical processors. The monolithic column
uses `CITY_MONOLITHIC_BUILD=ON` with the same code and build settings.

| Edited implementation | Monolithic wall time | Layer wall time | Compiler time: monolithic to layer |
| --- | ---: | ---: | ---: |
| Utility / UTM | 5.51 s | 3.65 s | 2.33 to 0.49 s |
| Async / thread pool | 5.53 s | 3.62 s | 2.28 to 0.51 s |
| Vulkan pipelines | 5.60 s | 3.91 s | 2.42 to 0.75 s |
| City | 5.74 s | 4.07 s | 2.32 to 0.88 s |
| Cesium tiles | 5.62 s | 4.69 s | 2.37 to 1.49 s |

These edits reduced wall time by 17-35% and compiler time by 37-79%. Every sampled
edit compiled exactly one object and reused the PCH and third-party objects.

Rebuilding all application objects with eight compiler jobs took a median of
5.03 s in layer mode versus 6.00 s in monolithic mode, including linking. The
layer source list starts larger units first; the earlier ordering took 6.39 s.
This measures application recompilation with an existing PCH and third-party
objects, rather than a complete clean build or dependency installation. Results
will vary with hardware, linker, compiler, and build configuration.

## Verification

For changes to layer ownership or headers, build the layer and monolithic modes
with matching settings, then run the relevant tests on Windows and Linux. Use
the [test commands](../README.md#development-and-verification) and inspect the build
output to check which objects were rebuilt. The benchmark script checks that
each sampled implementation edit rebuilds exactly one object.

The historical measurements above have not been rerun for this documentation
review and do not establish current build times or platform test results.
