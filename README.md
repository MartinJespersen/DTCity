# DTCity

DTCity visualizes MATSim scenario replays in a 3D city view. It has two desktop applications:

- **City** renders the map, scenario roads, and agents with Vulkan. It owns the playback clock and controls.
- **Simulator** reads scenario databases and serves their networks and events over HTTP and WebSocket. Its window shows the connection and request status. It replays existing MATSim output; it does not run MATSim itself.

Road geometry comes from each scenario's network. The `accessibility` link attribute supplies the road score. Map terrain and 3D tiles are loaded through Cesium Native.

```text
MATSim scenario folder          Importer                 Simulator                 City
  network.xml          ->  import_playback_sqlite.py  ->  scenario.sqlite  ->  roads and agent replay
  events.xml                                              HTTP + WebSocket
```

The normal workflow is to build both applications, import at least one scenario, start Simulator, and then select that scenario in City. If you already have a packaged build, start with [creating scenario databases](#create-scenario-databases).

## Build both applications

Run the build commands from the repository root. The supported presets target x64 Windows and Linux. All presets use Ninja; the default compilers are MSVC on Windows and Clang on Linux.

### Windows

Install:

- Visual Studio C++ Build Tools with the x64 compiler and Windows SDK.
- CMake 3.21 or newer, Ninja, and Git, available on `PATH`.
- A bootstrapped vcpkg checkout.

Use a **Developer PowerShell for Visual Studio** configured for x64. Set `VCPKG_ROOT` to your vcpkg checkout, then configure and build:

```powershell
$env:VCPKG_ROOT = 'C:\path\to\vcpkg'
$env:VCPKG_MAX_CONCURRENCY = '4'
cmake --preset release-static-windows "-DVCPKG_INSTALL_OPTIONS=--x-buildtrees-root=$PWD/build/vcpkg-blds-static"
if ($LASTEXITCODE -ne 0) { throw 'CMake configuration failed; fix the error above before building.' }
cmake --build --preset release-static-windows --parallel 4
```

The shorter vcpkg build directory avoids Windows compiler path-length failures
in dependencies such as Draco when this repository is inside a nested worktree.
`VCPKG_MAX_CONCURRENCY` limits dependency builds during configuration;
`--parallel 4` controls the later application build. Both settings can be adjusted
for your machine. Configuration must finish successfully before building.

This builds both applications with static dependencies and the static MSVC runtime:

```text
build/Windows/release-static-windows/City.exe
build/Windows/release-static-windows/Simulator.exe
```

### Linux (Ubuntu 24.04)

Install the build tools and system development packages:

```bash
sudo apt-get update
sudo apt-get install -y \
    build-essential clang lld cmake ninja-build git curl zip unzip tar \
    pkg-config autoconf automake libtool patchelf \
    python3 python3-venv \
    libvulkan1 libgl1-mesa-dev xorg-dev libwayland-dev \
    libxkbcommon-dev wayland-protocols extra-cmake-modules
```

Set `VCPKG_ROOT` to a bootstrapped vcpkg checkout, then configure and build:

```bash
export VCPKG_ROOT="$HOME/vcpkg"
cmake --preset release -DBUILD_SIMULATOR=ON -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld
cmake --build --preset release --target city Simulator --parallel 4
```

This creates:

```text
build/Linux/release/City
build/Linux/release/Simulator
```

The `release` preset normally enables and builds only City. `BUILD_SIMULATOR=ON` enables Simulator, and `--target city Simulator` builds both. The City executable starts with a capital letter; its CMake target remains `city`.

CMake installs the project dependencies through vcpkg during configuration, including Cesium Native, FlatBuffers, and the shader compiler. The first configure can take substantially longer than subsequent builds.

### Other build configurations

[CMakePresets.json](CMakePresets.json) defines these configure/build preset pairs:

| Preset | Default application | Configuration |
| --- | --- | --- |
| `debug-no-asan` | City | Debug, tests enabled, AddressSanitizer off |
| `debug-asan` | City | Debug, tests and AddressSanitizer enabled |
| `profile` | City | RelWithDebInfo, Tracy enabled |
| `release` | City | Release |
| `debug-simulator` | Simulator | Debug, AddressSanitizer enabled |
| `profile-simulator` | Simulator | RelWithDebInfo, Tracy enabled |
| `release-simulator` | Simulator | Release |
| `release-static-windows` | Both | Windows Release, static MSVC runtime |

For a shared debug build of both applications on either OS:

```sh
cmake --preset debug-no-asan -DBUILD_SIMULATOR=ON
cmake --build --preset debug-no-asan --target city Simulator --parallel 4
```

Both executables then reside in `build/<Windows|Linux>/debug-no-asan/`. Simulator-only presets use `simulator/build/<Windows|Linux>/<preset>/` instead.

Configure and build with the same preset. Use a fresh build directory when changing the compiler or dependency triplet. See [incremental builds](docs/incremental_builds.md) for the layer build layout and build-time tools.

If `cmake --build` reports a blank build-tool command such as `-j 4 package-runtime`,
or reports that `build.ninja` is missing, configuration did not produce a usable
build tree. Check the earlier configure error and
`<build-directory>/vcpkg-manifest-install.log`, then rerun the configure command.
A `CMakeCache.txt` file alone does not mean configuration succeeded. If Draco
reports missing headers that exist at long paths, use the shorter vcpkg build
directory in the Windows command above. Keep the existing dependency installation;
deleting it is not required to retry configuration.

## Create scenario databases

The Simulator reads SQLite databases, not the XML files directly. Use the included [importer](simulator/scripts/import_playback_sqlite.py) to create one database per scenario. The same process works in the repository and in an installed bundle.

### 1. Prepare the input folders

Place each matched pair of MATSim files in its own folder:

```text
simulator/
  input/
    1_scenario/
      events.xml
      network.xml
    2_scenario/
      events.xml
      network.xml
  output/
  scripts/
    import_playback_sqlite.py
    requirements.txt
```

The scenario folder name becomes the database name and the name shown in City. Use unique folder names, including when nesting folders. The directory scan looks recursively for files named `events.xml`, with a `network.xml` beside each one. Decompress `.xml.gz` files before importing.

### 2. Install the Python dependency

Install Python 3 and create an environment from the repository or bundle root.

Windows:

```powershell
py -3 -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r simulator/scripts/requirements.txt
```

Linux:

```bash
python3 -m venv .venv
.venv/bin/python -m pip install -r simulator/scripts/requirements.txt
```

The importer uses `pyproj` to convert network coordinates. SQLite support is included with Python; a separate SQLite command-line tool is not required.

### 3. Import the scenarios

If the network declares its coordinate reference system, or its nodes have explicit WGS84 `lon` and `lat` attributes, import all scenarios with:

Windows:

```powershell
.\.venv\Scripts\python.exe simulator/scripts/import_playback_sqlite.py
```

Linux:

```bash
.venv/bin/python simulator/scripts/import_playback_sqlite.py
```

For projected `x` and `y` coordinates without CRS metadata, supply the source CRS. For example, **only if the source coordinates use SWEREF 99 TM**, import one scenario with:

```powershell
.\.venv\Scripts\python.exe simulator/scripts/import_playback_sqlite.py --events simulator/input/1_scenario --network-crs EPSG:3006
```

On Linux, use `.venv/bin/python` in place of `.\.venv\Scripts\python.exe`. `--events` also accepts an individual events XML file or multiple files/folders. The importer does not guess the source CRS. A supplied `--network-crs` overrides the XML CRS declaration for `x/y`; explicit `lon/lat` coordinates use WGS84.

The resulting files are:

```text
simulator/output/
  1_scenario.sqlite
  1_scenario.import.jsonl
  2_scenario.sqlite
  2_scenario.import.jsonl
```

Each `.sqlite` file contains everything Simulator needs for that scenario. The `.import.jsonl` file is a diagnostic sidecar, is currently empty after a successful import, and is not used for playback.

The default input and output paths are relative to the script, so they also work when the script is invoked from another directory. Explicit relative `--output` paths are relative to your current working directory.

### Import options and stored data

| Option | Purpose |
| --- | --- |
| `--events PATH [PATH ...]` | Import selected event files or scenario folders; defaults to `simulator/input/`. |
| `--network FILE` | Use one shared network for all selected event files instead of adjacent `network.xml` files. |
| `--network-crs CRS` | Specify the source CRS for node `x/y`, such as `EPSG:3006`. |
| `--output DIRECTORY` | Change the output folder; defaults to `simulator/output/`. |
| `--limit-events N` | Import at most N source events per file while keeping the complete network; `0` means all events. |
| `--batch-size N` | Set the number of events per database insert batch; defaults to `50000`. |

Simulator discovers databases directly inside `simulator/output/`. If you use a different output folder, copy the finished `.sqlite` files into that directory before starting Simulator. The legacy `simulator/database/` directory is not used.

The importer creates four tables:

| Table | Contents |
| --- | --- |
| `nodes` | All network nodes, with IDs and ECEF `x/y/z` coordinates in metres (`EPSG:4978`). |
| `links` | All directed links, endpoints, length, free-flow speed, and source attributes such as `accessibility`. |
| `network` | Network and container metadata, including the stored CRS. |
| `events` | Event ID, time, original type name, vehicle/person/link IDs, and relative position. |

Network XML attributes, including nested named attributes, become columns. Raw XML and its formatting are not stored. All event types are imported, but only the explicit event fields above are retained; arbitrary extra event attributes are not stored.

The importer validates coordinates, link endpoints, event timestamps, and supplied event link references. It builds indexes and checks database integrity before replacing the destination. A failed import preserves that scenario's previous database. Close Simulator and other programs using a database before importing a replacement. Do not delete active SQLite journal or WAL files to bypass a busy-database error.

A successful import does not imply every event type has a City replay handler. Unknown types stop playback with an error. The current handlers cover link entry/exit, traffic entry/exit, boarding/alighting, departure/arrival, activity start/end, and `stuckAndAbort`. `personMoney`, `personScore`, and `travelled` are accepted without a spatial update.

## Run City and Simulator together

### Runtime requirements and map configuration

Both applications require a graphical desktop. City requests Vulkan 1.3 and the renderer's required GPU features; Simulator uses OpenGL 3.3. Install a suitable graphics driver. City currently rejects CPU Vulkan devices such as `llvmpipe`, including when that is the only device exposed by WSL.

The default map area uses Cesium ion terrain. Create a `.env` file in the repository root, or in the bundle root for an installed build:

```dotenv
CESIUM_ION_ACCESS_TOKEN=your_access_token_here
```

Use a token with access to the required ion assets and allow network access for tile downloads. Enter the value without shell syntax or surrounding quotes. City searches for `.env` from its working directory through its parents; start it from the repository or bundle root for the commands below. Credentials are not included in packages.

The optional `CESIUM_ION_TERRAIN_ASSET_ID` changes the default terrain asset (otherwise asset `1`). `CESIUM_ION_RASTER_OVERLAY_ASSET_ID` enables an ion raster overlay.

### Start the two applications

Import at least one scenario first. Open two terminals in the repository root. Start **Simulator in terminal 1**, leave it running, and then start **City in terminal 2**:

| Build | Terminal 1 | Terminal 2 |
| --- | --- | --- |
| Windows release | `.\build\Windows\release-static-windows\Simulator.exe` | `.\build\Windows\release-static-windows\City.exe` |
| Linux release | `./build/Linux/release/Simulator` | `./build/Linux/release/City` |
| Windows shared debug | `.\build\Windows\debug-no-asan\Simulator.exe` | `.\build\Windows\debug-no-asan\City.exe` |
| Linux shared debug | `./build/Linux/debug-no-asan/Simulator` | `./build/Linux/debug-no-asan/City` |

For an installed bundle, open both terminals in the extracted bundle root:

| OS | Terminal 1 | Terminal 2 |
| --- | --- | --- |
| Windows | `.\Simulator.exe` | `.\City.exe` |
| Linux | `./Simulator` | `./City` |

Simulator starts its server automatically on port `8080`. City connects to `http://127.0.0.1:8080` and `ws://127.0.0.1:8080/ws` automatically. Keep both applications running. Only one WebSocket client can connect at a time.

### Select and play a scenario

In City's **Interaction** panel:

1. Under **Area**, select the map area that matches the scenario. The default is **Eskiltuna**.
2. Under **Scenarios**, select the imported scenario. The initial **None** selection does not load a network or replay agents.
3. Wait for the network and initial events to load. **Play** is checked by default; clear it to pause and check it to resume.
4. Use **Road overlay** to show accessibility. Values in `[0, 1]` are valid scores; links with missing or invalid scores remain usable and are shown without a score.

Playback starts at the first event. The **Fetch period (seconds)** control changes the requested event-window size, not the playback speed. Playback pauses while waiting for event coverage.

To seek, drag the **Time** slider and release it, or type a time in **Go to (HH:MM:SS)** and press Enter. Times use the MATSim forms `HH:MM:SS`, `HH:MM`, or seconds, and hours can be more than 24. A forward seek keeps the current replay state. A backward seek replays every event from the scenario start. In both cases, a worker thread applies the events while the last scene stays on screen.

Area and scenario selection are separate. Areas are currently defined in [src/entrypoint.cpp](src/entrypoint.cpp); selecting a scenario does not automatically move the map to its location. The **Aarhus** option refers to a local tileset path, and **Aarhus (ion)** requires access to its configured ion asset. To add another map area or change the local tileset path, update the area definitions and rebuild. Bounding-box command-line arguments from older usage guides are not applied by the current implementation.

The Simulator's **Playback DB** field and **Load DB** button load the database used for its status/timeline display and invalidate cached playback data. They do not register arbitrary files as scenarios. City discovers scenario names from the files in `simulator/output/`; select the scenario in City to control playback. Simulator also attempts to open `1_scenario.sqlite` for this display at startup. A message that this default file is missing does not prevent other valid scenario files from being discovered.

### Troubleshooting

| Symptom | Check |
| --- | --- |
| City has no scenarios | Start Simulator first, check port `8080`, and put databases directly in `simulator/output/`. Restart City after importing new files so it requests metadata again. |
| Connection fails or is rejected | Close other City instances or WebSocket clients. Check Simulator's status. `http://127.0.0.1:8080/health` should return `ok`. |
| Roads or agents are outside the view | Check the selected **Area**, the source CRS used during import, and that the selected scenario contains movement events for that area. |
| Map loading fails | Check `.env`, ion asset access, and network connectivity. Check the local tileset path if using **Aarhus**. |
| Import reports a missing source CRS | Supply the network's actual CRS with `--network-crs`; do not choose a CRS solely to make the import pass. |
| Import cannot replace a database | Close Simulator and SQLite tools that have it open, and recover any outstanding SQLite journal normally. |
| Playback stops with an event error | Read the error in City. Unknown event types, missing required IDs/links, or invalid state need to be corrected or supported in the replay code. |
| Vulkan device selection fails under WSL | Check the exposed device and driver support. The current client skips software CPU devices. |

In debug builds, detailed asset and HTTP logs are written under `debug/` relative to the working directory. Linux fatal-signal reports go to `stderr`; `llvm-symbolizer` on `PATH` and a Debug/RelWithDebInfo build provide source locations.

## Package a build

Packaging requires both `BUILD_CITY` and `BUILD_SIMULATOR` to be enabled.

Windows, after configuring the release build above:

```powershell
cmake --build --preset package-release-static-windows --parallel 4
cmake -Dbundle_dir=build/Windows/release-static-windows/dist -P cmake/VerifyRuntime.cmake
```

Linux, after configuring the release build above:

```bash
cmake --build --preset release --target package-runtime --parallel 4
cmake -Dbundle_dir=build/Linux/release/dist -P cmake/VerifyRuntime.cmake
```

The commands above assume the default destination, `<build-directory>/dist`.
If `DTCITY_PACKAGE_DIR` was set during an earlier configure, `package-runtime`
still uses that cached destination. Pass the same directory as `bundle_dir`
when verifying; the verifier does not read the CMake cache. On Windows, inspect
the selected destination with:

```powershell
Select-String -Path build/Windows/release-static-windows/CMakeCache.txt -Pattern '^DTCITY_PACKAGE_DIR:'
```

Run verification only after the packaging build succeeds.

### Set a custom package directory

After configuring the release build above, set `DTCITY_PACKAGE_DIR` to the
absolute directory where you want the bundle. Configure, build, and verify using
the same path:

Windows (PowerShell):

```powershell
$package_dir = 'C:/Apps/DTCity'
cmake --preset release-static-windows "-DDTCITY_PACKAGE_DIR=$package_dir"
cmake --build --preset package-release-static-windows --parallel 4
cmake "-Dbundle_dir=$package_dir" -P cmake/VerifyRuntime.cmake
```

Linux:

```bash
package_dir="$HOME/apps/DTCity"
cmake --preset release -DBUILD_SIMULATOR=ON -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld \
    "-DDTCITY_PACKAGE_DIR=$package_dir"
cmake --build --preset release --target package-runtime --parallel 4
cmake "-Dbundle_dir=$package_dir" -P cmake/VerifyRuntime.cmake
```

Replace `package_dir` with your preferred writable location. Keep the quotes to
support paths with spaces. CMake saves `DTCITY_PACKAGE_DIR` in that build's
`CMakeCache.txt`; later package builds use it until you change it. Setting this
option changes the bundle destination, not the build directory.

To restore the default destination, configure again with the default path:

```powershell
# Windows
cmake --preset release-static-windows "-DDTCITY_PACKAGE_DIR=$PWD/build/Windows/release-static-windows/dist"
```

```bash
# Linux
cmake --preset release -DBUILD_SIMULATOR=ON -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld \
    "-DDTCITY_PACKAGE_DIR=$PWD/build/Linux/release/dist"
```

Then use the default packaging and verification commands at the start of this
section. Changing the destination does not move or delete an existing bundle.

### Install to a chosen directory

After building both applications, use `cmake --install` with `--prefix` to choose an installation directory. This installs both executables, their runtime resources, and the scenario importer. It does not build the applications, so complete the build first.

Windows (PowerShell):

```powershell
$install_dir = "$env:LOCALAPPDATA/DTCity"
cmake --install build/Windows/release-static-windows --prefix "$install_dir" --component Runtime
cmake "-Dbundle_dir=$install_dir" -P cmake/VerifyRuntime.cmake
```

Linux:

```bash
install_dir="$HOME/apps/DTCity"
cmake --install build/Linux/release --prefix "$install_dir" --component Runtime
cmake "-Dbundle_dir=$install_dir" -P cmake/VerifyRuntime.cmake
```

Set `install_dir` to your preferred absolute path. Quoting the path allows directory names with spaces. Use a directory you can write to, because imports and caches also write inside the installation. Create `.env` in this directory, import scenarios into its `simulator/output/`, and launch both applications from here using the [installed-bundle commands](#start-the-two-applications).

`--prefix` applies to that installation command only. To change the destination
used by future package builds, [set a custom package directory](#set-a-custom-package-directory).

### Installed contents

The bundle contains:

```text
City / City.exe
Simulator / Simulator.exe
README.md                   build, import, and run instructions
data/                       models, fonts, textures, and compiled shaders
lib/                        non-system shared libraries on Linux
simulator/
  fonts/
  scripts/                  importer and requirements.txt
  input/                    empty; add scenario XML here
  output/                   empty; imported databases go here
```

Local scenarios, databases, caches, Python, Python dependencies, and credentials are not bundled. Use a writable location for imports and caches. System libraries and graphics drivers are still required on the destination machine. Linux packaging uses `patchelf` to make bundled library paths relative; the CI build targets Ubuntu 24.04.

Installation updates existing files without clearing the destination, preserving scenario files already there. Use a new destination for a clean package. The bundled README contains the current scenario workflow; links to repository source files and developer documentation require a source checkout.

The [publish workflow](.github/workflows/publish.yml) produces Windows ZIP and Ubuntu 24.04 tar.gz artifacts, each containing a `DTCity/` directory. It runs on pushes to `releases`, `v*` tags, and manual runs. Download artifacts from the workflow run; attaching them to a GitHub release is a separate manual step.

## Development and verification

Run the importer tests after installing its Python dependency:

```powershell
.\.venv\Scripts\python.exe -m unittest discover -s tests/simulator -p "test_import_*.py"
```

On Linux, replace the interpreter with `.venv/bin/python`.

Build and run the main C++ tests:

```sh
cmake --preset debug-no-asan
cmake --build --preset debug-no-asan --target city_tests
ctest --test-dir build/Windows/debug-no-asan -R '^city_tests$' --output-on-failure
```

Use `build/Linux/debug-no-asan` for the Linux test directory. The build preset targets City by default, so test executables must be requested explicitly. Additional tests in [tests/CMakeLists.txt](tests/CMakeLists.txt) cover arenas, network loading, coordinates, allocator behavior, and Vulkan rendering.

`BUILD_DEBUG`, `ASAN_ENABLED`, `TRACY_PROFILE_ENABLE`, and `SHADER_DEBUG` are CMake options. `SHADER_DEBUG` requires `BUILD_DEBUG` and adds a GPU extension requirement. Shaders are compiled into each build directory and copied into the bundle during packaging. The ASan presets select matching dependency triplets; see the [mimalloc overlay](vcpkg-ports/mimalloc/README.md) for allocator integration.

The client downloads an immutable network through FlatBuffers over HTTP. Simulator caches that snapshot for the active scenario; events and metadata use JSON over WebSocket. City applies the events and constructs the visible replay state. Build the two applications from the same revision so their protocol and network schema agree.

Further reading:

- [Documentation index](docs/README.md)
- [Layer design](docs/Design.md)
- [Scenario network and event streaming](docs/simulation_network_streaming.md)
- [Incremental builds](docs/incremental_builds.md)
- [GPU height sampling](docs/gpu_height_sampling.md)
