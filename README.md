# About

DTCity is an application for visualizing city data in 3D. 
The visualization is able to receive bounding box coordinates as input through the command line. Information about roads and buildings are fetched from OpenStreetMap. The information is either visualized in 3D or shown as text in a pop up window, when the object is hovered over.
A basic simulation of cars are also provided that show support for visualizing mesh data provided through a .gltf or .glb file.

# Usage
Binary executables for Linux and Windows along with dependencies are attached to each version of the application released on Github. 
The [usage-guide.pdf](docs/usage-guide.pdf) explains how to use the application after launch. 

# Build instructions

City uses independent layer unity translation units for incremental compilation.
See [incremental builds](docs/incremental_builds.md) for the layout, build-time
comparison mode, and benchmark script.

## Windows Prerequisites
* Install the Microsoft C/C++ Build Tools to install the MSVC compiler, CMake and vcpkg.
* Setup environment by running the script: ```vcvarsall.bat x64``` or ```use the x64 Native Tools Command Prompt``` that will automatically run the script when started.

## Linux Prerequisites (Ubuntu/Debian based)
A docker file is provided showing how to setup a ubuntu based build environment. 
The required packages can be installed with the following command: 
```bash
apt-get update && apt-get install -y \
    python3 \
    build-essential \
    git \
    curl \
    zip \
	unzip \
    tar \
    cmake clang lld patchelf \
    libvulkan1 \
    libgl1-mesa-dev xorg-dev libwayland-dev libxkbcommon-dev wayland-protocols extra-cmake-modules
```
To test the application for linux with WSL2 with docker, run the following commands inside WSL2. Make sure to enable WSL integration from the settings inside Docker Desktop with the distro you run the commands from.
```bash
docker compose up -d --build
docker compose exec city
apt update && apt install -y libvulkan1
./City
```

## Configure and build

All presets use Ninja. The shared toolchain defaults to MSVC on Windows and
Clang on Linux. On Windows, use an x64 Developer Command Prompt. On Ubuntu,
install `clang`, `lld`, and `ninja-build` along with the prerequisites above.
Set `VCPKG_ROOT` before configuring. Presets require CMake 3.21 or newer.

The client executable is `City` (`City.exe` on Windows). Its CMake target is `city`.

| Configure/build preset | Application | Configuration |
| --- | --- | --- |
| `debug-no-asan` | City | Debug, tests enabled, ASan disabled |
| `debug-asan` | City | Debug, tests and ASan enabled |
| `profile` | City | RelWithDebInfo, Tracy enabled |
| `release` | City | Release |
| `debug-simulator` | Simulator | Debug, ASan enabled |
| `profile-simulator` | Simulator | RelWithDebInfo, Tracy enabled |
| `release-simulator` | Simulator | Release |
| `release-static-windows` | Both | Windows release with the static MSVC runtime |

Configure and build with the same preset name on Windows and Linux:

```sh
cmake --preset debug-no-asan
cmake --build --preset debug-no-asan
```

City output is in `build/<Windows|Linux>/<preset>/`. Simulator-only output is in
`simulator/build/<Windows|Linux>/<preset>/`. Debug and profile builds have
separate directories. Old platform-specific and Windows Clang presets are
removed; existing build directories are not moved or deleted. Configure the new
preset before using it rather than reusing an old Clang compiler cache.

To build the main test executable:

```sh
cmake --build --preset debug-no-asan --target city_tests
```

The launch scripts select the executable and working directory for the current
OS. For example:

```sh
cmake -Dcity_preset=profile -P cmake/RunCity.cmake
cmake -Dsimulator_preset=profile-simulator -P cmake/RunSimulator.cmake
```
### Windows release with static dependencies

Build both DTCity and the simulator with static libraries and the static MSVC runtime:

```powershell
cmake --preset release-static-windows
cmake --build --preset release-static-windows
```

The executables are `build/Windows/release-static-windows/City.exe` and
`build/Windows/release-static-windows/Simulator.exe`. The preset disables debug instrumentation,
AddressSanitizer, and Tracy. It uses `x64-windows-static` instead of
`x64-windows-static-md`, which still depends on the shared MSVC runtime.

To build and collect both executables and their runtime files into a portable folder:

```powershell
cmake --build --preset package-release-static-windows
```

This creates `build/Windows/release-static-windows/dist` containing both executables, `usage-guide.pdf`, `data/`
(models, textures, fonts, and compiled shaders), plus `simulator/fonts/`,
`simulator/scripts/`, and empty `simulator/input/` and `simulator/output/` folders.
The scripts folder includes the scenario importer and its `requirements.txt`.
Databases, local scenario inputs, generated outputs, downloaded caches, and shader
source files are excluded. The legacy `simulator/database/` directory is not installed.
Resource lookup prefers files beside the executables, so the folder can be moved
and launched from another working directory. Development builds still fall back
to the source-tree resource paths.

Override the output folder with `-DDTCITY_PACKAGE_DIR=C:/path/to/dist` when configuring.
Packaging updates existing files without deleting the output folder; use a fresh
output folder for a clean release. Existing scenario files are preserved on reinstall.

To import scenarios in the installed bundle, put each pair of `events.xml` and
`network.xml` in `simulator/input/<scenario>/`. With Python installed, run these
commands from the bundle root (`python3` can be used on Linux):

```powershell
python -m pip install -r simulator/scripts/requirements.txt
python simulator/scripts/import_playback_sqlite.py
```

The importer writes each database and its diagnostics to `simulator/output/`,
which is also the simulator's scenario directory. Input and output defaults are
relative to the installed script, so invoking it by absolute path also works from
another working directory. Use a writable bundle location. Python and its
dependencies are not bundled. See [Simulator scenario import](#simulator-scenario-import)
for CRS settings and explicit input/output options.

Windows and graphics driver components (including Vulkan/OpenGL) are still required
on the destination machine. Cesium ion credentials and network access are not bundled.

### Linux bundle and CI artifacts

On Ubuntu, install `patchelf` along with the build dependencies, then build both
applications and collect their runtime files:

```bash
cmake --preset release -DBUILD_SIMULATOR=ON \
    -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld \
    -DDTCITY_PACKAGE_DIR="$PWD/dist/DTCity"
cmake --build --preset release --target package-runtime
cmake -Dbundle_dir="$PWD/dist/DTCity" -P cmake/VerifyRuntime.cmake
```

The Linux bundle has the same layout, with `City` and `Simulator` executables.
Required shared libraries outside the system library directories are installed
in `lib/`, with relative library search paths. System libraries and graphics
drivers remain required on the destination machine. The CI build targets Ubuntu
24.04; it does not establish compatibility with older distributions.

The [publish workflow](.github/workflows/publish.yml) builds a Windows ZIP and an
Ubuntu 24.04 tar.gz archive. Each archive contains a top-level `DTCity/` folder.
It runs on pushes to `releases`, pushes of `v*` tags, and manual workflow runs.
Download the archives from the workflow run's **Artifacts** section, then create
the GitHub release and attach the archives manually. The workflow does not
create, publish, or modify GitHub releases, including when triggered by a tag.

### Linux crash reports

Fatal signals print a stack report to `stderr` before the process terminates with
the original signal. Put `llvm-symbolizer` on `PATH` to include function names,
source files, and line numbers. Keep debug symbols in the executable (`Debug` or
`RelWithDebInfo`) for source locations. Without the tool, reports include module
paths and addresses that can be resolved later with GDB.

Symbolization uses local debug files and has a three-second time limit. Reporting
is best effort if the process state is damaged. Core dumps remain subject to the
system's core-dump configuration. Existing AddressSanitizer signal handlers are
preserved in sanitizer builds.

### C Macros
The following application specific macros are used to enable address sanitization, build tools and profiling:
* -DBUILD_DEBUG (Additional debug information e.g vulkan validation layer support)
* -DASAN_ENABLED=ON (enable address sanitizer support)
* -DTRACY_PROFILE_ENABLE (Enable tracy profiling)
* -DSHADER_DEBUG=ON (Shader debug information; requires BUILD_DEBUG=ON)

`VK_KHR_shader_relaxed_extended_instruction` is required only when both
`BUILD_DEBUG` and `SHADER_DEBUG` are enabled. Compiled shaders are kept in each
build directory under `shaders/bin`, so debug and release builds cannot overwrite
each other's shaders. Packaging copies the selected build's shaders into `data/shaders/bin`.

CMake presets define these macros based on what type of build configuration is used - debug, release or profile. These defaults can be changed e.g. you might want to enable address sanitization in a profile build.

### Simulator scenario import

Use one folder per scenario:

```text
simulator/input/<scenario>/events.xml
simulator/input/<scenario>/network.xml
```

Run `python simulator/scripts/import_playback_sqlite.py` from the repository
or installed bundle root. The script creates `simulator/output/<scenario>.sqlite` and
`<scenario>.import.jsonl`. Defaults are relative to the script, independent of
the working directory. Scenario folders discover `events.xml` recursively.
Pass a single events file to import only that scenario:

```powershell
python simulator/scripts/import_playback_sqlite.py --events simulator/input/1_scenario/events.xml
```

`--events` accepts multiple paths. Use `--network` for an explicit shared network;
with that override, a flat folder of named events XML files is supported.
For `city.day 1.xml`, the output name is `city.day 1.sqlite`.
`--output` changes the destination folder. A shared network is parsed once and
copied into each scenario database.

The importer writes four application tables:

| Table | Contents |
| --- | --- |
| `nodes` | One row per node, with original XML attributes as columns and `id` as primary key. |
| `links` | One row per link, with original XML attributes as columns and `id` as primary key. |
| `network` | Root and container attributes only, distinguished by `record_type`. |
| `events` | Every event: sequence, time, original type name, optional vehicle/person/link IDs, and movement fields. |

Network records include unused links and isolated nodes. Source IDs remain
strings. The importer replaces node `x/y/z` with WGS84 ECEF metres
(`EPSG:4978`). Supplied longitude/latitude attributes remain source values.
The simulator and client read ECEF directly; neither converts coordinates.
All network attributes become TEXT columns with their original names, including
`id`, `from`, `to`, `freespeed`, and `permlanes`. Nested named attributes become
columns on their owner, such as `origid` and `averageElevation`. Unknown
attributes are retained. Except for converted `x/y/z` and normalized CRS metadata,
values keep their original spelling and precision;
missing values are NULL. Only the metadata table uses the structural
`record_type` column; node and link rows are identified by `id`. There are no derived OSM IDs, renamed coordinate fields, or import JSON.

All nodes require coordinates; all links require valid endpoints and finite,
non-negative length and free-flow speed. Install the conversion dependency with:

```powershell
py -m pip install -r simulator/scripts/requirements.txt
```

For projected `x/y`, pass `--network-crs EPSG:3006` if the source is SWEREF 99 TM,
or use the source `coordinateReferenceSystem` in XML. No source CRS is guessed.
Explicit `lon/lat` uses WGS84. Source `z` is passed through the CRS transformation;
for a 2D source CRS it is ellipsoid height in metres, defaulting to zero if absent.
No vertical datum is inferred. Stored network CRS metadata is normalized to
`EPSG:4978`. Coordinate conversion runs in bounded batches before publication.
Regenerate databases imported before this ECEF contract; source-coordinate
`x/y/z` databases are no longer compatible.
Duplicate attribute names, metadata names colliding with `record_type`, or names
within one table differing only in ASCII case fail instead of losing data. XML formatting and
nested attribute Java class descriptors are not stored.

Every event type is imported, including activities, person departures/arrivals,
boarding, money, and custom events. `event_type` stores the exact source
name. Only the explicit event columns are stored; additional event attributes
are not serialized into a JSON column.
`vehicle_id` stores the source `vehicle` attribute; `person_id` is separate. Either can be null.

All event types use their source names in the same TEXT `event_type` column;
there is no numeric whitelist or separate type-name column. For every event
type, a supplied `link` must identify a network link and a supplied
`relativePosition` must be finite and between 0 and 1. Omitted attributes remain
NULL. Missing vehicle IDs do not cause events to be dropped.
Link validation runs in the importer; no database triggers are installed.

All events require a type and finite timestamp. Equal-time order uses the
original `event_id`. `--limit-events` counts all source events per file and
keeps the full network; `--batch-size` controls inserts. The diagnostic sidecar
is retained for publication compatibility and is empty on successful imports.

Before parsing XML, the importer checks every output database and diagnostics
destination. It rejects active journal files and busy destinations early.
Windows also checks for idle handles that prevent replacement. These checks
are repeated before publication because availability can change during import.
Progress output reports node/link counts, event counts and simulation time,
then the indexing, validation, and publication stages.

Each database is built and validated in temporary storage on the destination
filesystem. Publication replaces the database after its connections close.
An import or replacement failure preserves the previous database. Close SQLite
users before replacing a database with an active WAL or journal; the importer
does not delete those recovery files. Other scenario databases are unchanged.

Verify the importer with:

```powershell
python -m unittest discover -s tests/simulator -p "test_import_*.py"
```

### Simulator network and event transport

The simulator reads the `nodes`, `links`, `network`, and `events` tables from
scenario databases in `simulator/output/`. Regenerate older databases from XML.
Network revisions are derived from stored contents; no version tables are added
to the database.

`GET /scenarios/{encoded_name}/network` returns a FlatBuffers `NetworkSnapshot`
with file identifier `DTNW`, `format_version = 1`, and content type
`application/vnd.dtcity.network+flatbuffers`. It includes complete ECEF node
positions, directed links, accessibility, exact source IDs, scenario, and revision.
Source column tables preserve every original attribute name and TEXT value,
including unknown attributes and the distinction between NULL and empty text.
There is no JSON serialization or coordinate conversion in the network path.

The simulator retains one read-only connection and one immutable binary snapshot
for the active scenario. The first network request builds the snapshot; later
requests reuse it until a database change, replacement, reload, or scenario switch
invalidates the cache. In-flight replies retain shared ownership of their bytes.
The client verifies the response and constructs its runtime network once on the
HTTP worker, retaining its own aligned snapshot storage for source attributes
and string views. Event and metadata messages remain JSON.

The shared schema is `src/simulation/network_snapshot.fbs`. CMake uses the
FlatBuffers package from vcpkg to generate the C++ accessors before building the
client, simulator, or tests. Update both applications together; the network
endpoint has no JSON fallback. See the
[network transport design](docs/simulation_network_streaming.md#http-network-contract).

WebSocket metadata contains a name and its own time range for each scenario.
Event requests carry `name`, `playback`, `period`, `request_id`,
`network_revision`, and `replay_from_start`. Normal requests return all events
in `[playback, playback + period)`. History requests return all events before
`playback + period`. The client starts at the first event and then requests
contiguous intervals; each interval has a distinct request ID.

`EventStream` replies carry exact source type names, `event_id`, `time`,
optional `vehicle_id`/`person_id`/`link_id`, optional `relative_position`,
and `freeflow_speed` joined from the link on the server. Missing links have
null speed. Equal-time order uses `event_id`. No geometry is repeated in events.
Revision mismatches and invalid scenarios/databases return explicit errors.

`simulation::SimulationClient` now owns playback. Call `start(pool, settings)`,
then `update(frame_arena, PlaybackInput)` to receive a complete `SimulationFrame`.
`PlaybackInput` supplies the scenario, elapsed frame seconds, play/pause flag,
and fetch period. The client owns the playback clock; it starts at the first
source event and pauses when event coverage is missing. Seeks are not supported.
Metadata, status/errors, and link occupancy are separate APIs. Workers build the
immutable ECEF network. `SnapshotGenerator` owns person/vehicle replay state,
applies events on the owner thread, and evaluates vehicle poses without changing
that state. City owns terrain adjustment, culling, and retained visual data.

Unknown event types, missing required links, and invalid supplied values stop
playback with the event ID, type, and reason. Registered `personMoney`,
`personScore`, and `travelled` events are accepted without spatial changes.
`travelled` requires a person ID; separate arrival/activity events update the
person's location and activity state. An optional missing
traffic-entry fraction keeps the vehicle unpositioned until a later event.
During buffering or failure, city continues to draw the last complete scene;
camera and UI remain responsive.

`PlaybackSettings` configures the server URL and queue spacing (zero selects
7.5 m). Node `x/y/z` must contain finite ECEF metres. Source CRS interpretation
and conversion belong entirely to the importer.
See the [streaming design](docs/simulation_network_streaming.md).

Scenario metadata is requested after each successful WebSocket handshake,
including reconnects. The server accepts one WebSocket client at a time; close
other application copies or the browser viewer before connecting. Development
servers discover databases under this checkout's `simulator/output` directory.

Test discovery across a rejected connection and a subsequent disconnect with
an isolated loopback server (no running Simulator is needed):

```powershell
py tests/simulator/test_metadata_reconnect.py build/Windows/debug-no-asan/tests/city_tests.exe
```

Exercise playback startup, contiguous event windows, stale reply rejection,
and retained scenes on failure through the real HTTP/WebSocket client:

```powershell
py tests/simulator/test_playback_stream.py build/Windows/debug-no-asan/tests/city_tests.exe
```


### Mimalloc and AddressSanitizer

The application, Simulator, and base-layer tests replace global C++ `new`/`delete`
with mimalloc, including ASan builds. All use mimalloc 3.5.3 from the
[`vcpkg-ports/mimalloc`](vcpkg-ports/mimalloc/README.md) overlay. Set `VCPKG_ROOT`
before configuring. Simulator-only presets use the smaller manifest in
`simulator/`; other presets use the root manifest. Detailed allocator statistics
are disabled.

With `ASAN_ENABLED=ON`, use `x64-windows-static-md-asan` for MSVC or
`x64-linux-asan` for Clang on Linux. The `debug-asan` and `debug-simulator` presets select these variants
through the shared host toolchain. CMake rejects mismatched allocator and application
ASan settings. Use a fresh build directory when changing the toolchain or triplet.

The ASan dependency includes a small patch that restores poisoning of unused bytes
at the end of rounded allocation blocks. Without it, the overflow probe misses a
one-byte write past a 64-byte allocation. The overlay's `asan.patch` applies
this correction and supplies MSVC-compatible ASan build flags. CRT `malloc`/`free` are not overridden.
This integration does not provide all the diagnostics or quarantine behavior of
ASan's own heap allocator; mimalloc reports poisoned-memory accesses through ASan.

With `BUILD_TESTS=ON`, build `city_tests`, `arena_debug_tests`, `utm_tests`, and
`mimalloc_counter_probe`. The counter probe checks sustained allocation with
allocator statistics disabled.
ASan configurations also provide `mimalloc_asan_probe`. Run
`ctest --test-dir <build-directory>/tests -R "^(city_tests|arena_debug|utm_tests|mimalloc_counter|mimalloc_asan_.*)$" --output-on-failure`.
The ASan probes
check allocation ownership and poisoned boundaries, and run deliberate overflow
and use-after-free accesses in separate processes, requiring an ASan error report.


With Vulkan headers, a loader, and `glslangValidator` installed, `BUILD_TESTS=ON`
also provides `model_lod_compute_test`. Build it and run
`ctest --test-dir <build-directory>/tests -R model_lod_compute --output-on-failure`.
It runs the production agent LOD compute shader on a hardware or software Vulkan
device and checks indirect commands, instance offsets, dispatch boundaries, and
buffer reuse, plus transfer-write visibility through the production upload barrier. It skips when no suitable compute device is available. Vulkan
validation, including synchronization validation, is enabled when installed.
The shader layout and graphics interface checks can be run separately with
`python3 tests/render/test_shader_layouts.py --glslang <glslangValidator> --glm-include <include-directory>`.

With GLFW available, `swapchain_sync_test` checks 128 acquire/render/present cycles
with synchronization validation. It skips if the display, validation layer, or a
suitable Vulkan device is unavailable. On Linux, a headless software run is:
`VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json xvfb-run -a <build-directory>/tests/swapchain_sync_test`.
The optional `--legacy-scopes` argument reproduces the old presentation hazards;
`model_lod_compute_test <shader.spv> --legacy-upload-sync` omits the upload barrier
to check that synchronization validation detects the transfer hazard.
