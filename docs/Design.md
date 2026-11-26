# Design

The application uses layers with separate responsibilities and memory lifetimes.
This document describes the implemented architecture. Detailed playback contracts
and [remaining work](simulation_network_streaming.md#unimplemented-design) are in
[Scenario network loading and event streaming](simulation_network_streaming.md).

## Implemented architecture

The application entry point owns `simulation::SimulationClient` and passes its
completed frames, network geometry, and link counts to city. Simulation calculates
movement from the scenario network. City builds roads and inspection data from
that same immutable network. The unused Overpass and MobilityAPI integrations
have been removed; existing cache files are not used or deleted.

The diagram shows dependencies in the active scenario path. Shared base and OS services
are omitted.

```mermaid
flowchart TD
    app["Application entry point"] --> city
    app --> simulation
    app --> render
    city --> simulation
    city --> render
    city --> cesium
    city --> gltfw
    simulation --> async
    render --> async
```

| Layer or component | Responsibility |
| --- | --- |
| Application entry point | Main loop, command-line input, simulation client lifetime, and delivery of frames, network snapshots, and link counts to city. |
| `simulation` | Scenario network, transport, event buffers, playback clock, replay state, and evaluated vehicle poses. It has no city, Cesium, or GPU dependency. |
| `city` | Road geometry, vehicle visuals, terrain height adjustment, selection, pipelines, and draw calls. |
| `render` | Vulkan resources, render scheduling, and batched draw submission. |
| `cesium` | Surface tiles and terrain data used by city. |
| `async` | Worker tasks, delayed work, HTTP/WebSocket operations, completion polling, and task retirement. |
| `http` | Shared HTTP definitions; asynchronous requests run through the async layer. |
| `gltfw` | Loading glTF and GLB assets. |

## Simulation playback

`SimulationClient::update()` returns a `SimulationFrame` with evaluated vehicle
poses. Status, metadata, network geometry, and link occupancy have separate accessors.
`SnapshotGenerator` owns replay state and reads an immutable scenario network.
City copies poses into its visual cache and handles terrain adjustment, culling,
and drawing. It does not apply source events or advance simulation time.

Each scenario database contains `nodes`, `links`, `network`, and `events`.
The importer converts node coordinates to ECEF. Setup downloads the complete
network before event playback begins. The simulator serializes it as FlatBuffers
once per cached database revision and reuses the immutable bytes for subsequent
requests. The HTTP completion worker verifies the binary response once, validates
its scenario and revision, and builds the immutable runtime network. That network
owns the aligned response bytes, including all source attribute text and nulls.
The owner thread accepts only the current setup generation. Network transport
uses no JSON; event and metadata messages continue to use JSON.
Streamed events carry IDs and free-flow
speed; the generator uses the loaded endpoints and per-link queues to calculate
positions. See the [playback design](simulation_network_streaming.md) for storage,
wire, ownership, and movement contracts.

## Memory ownership

Each layer owns memory with a defined lifetime. Arenas group allocations that
can be released together, such as scenario data, task results, or one frame.
Reuse an arena when its lifetime matches the data; do not create an arena per
entity or link.

`Allocator` and `ArenaResource` connect these lifetimes to library containers.
A `std::pmr` container uses its supplied memory resource for its allocations;
the resource must outlive the container. A view into task or frame memory must
not survive that memory. City therefore keeps its own visual cache instead of
retaining pointers into a previous simulation frame.

Background tasks retain their inputs until completion or retirement. The frame
loop polls network, terrain, road-build, and upload completion. Rendering still
waits for a reusable frame slot and a swapchain image, and swapchain recreation
waits for device idle. See [playback timing](time_sync.md) for the distinction
between evaluated simulation time and display time.

Further reading:

- [Arena allocation presentation](https://www.youtube.com/watch?v=TZ5a3gCCZYo&t=4s)
- [Untangling Lifetimes: The Arena Allocator](https://www.rfleury.com/p/untangling-lifetimes-the-arena-allocator)
- [RAD Debugger source](https://github.com/EpicGamesExt/raddebugger)

## Scenario roads and accessibility

Status: implemented from the design agreed on 2026-11-06. The implementation uses
the [fixed width and directed-link count defaults](#implementation-defaults)
stated when implementation began.

The road path reads the scenario network through simulation. City retains
road construction and all rendering work. The scenario network is the only
road and accessibility source.

```mermaid
flowchart TD
    app["Application entry point"] --> simulation
    app --> city
    simulation --> async
    simulation -->|"Immutable network and evaluated poses"| city
    city --> render
    city --> cesium
    city --> gltfw
    render --> async
```

### Network and score authority

The selected scenario supplies both road geometry and accessibility. Build each
road segment between the link's `from` and `to` nodes using their supplied ECEF
positions. The inspected scenario has no intermediate points or polylines;
straight segments match the existing replay path. Curved links require more
geometry in the scenario data. No OSM segment matching is needed.

`simulation::NetworkLink` stores `F64 accessibility` and
`B32 has_accessibility`. The name remains `accessibility` in storage and client
code, with **Accessibility** in the overlay and legend. Import, transport, the
typed client view, and road display preserve and consume this attribute.

Accessibility is fixed for the lifetime of the loaded scenario network. Vehicle
events, queue occupancy, camera changes, and playback speed do not change it.
Use the supplied value directly; there is no additional bikeability calculation
or downloaded-score fallback.

Valid values are finite numbers in the inclusive range `[0, 1]`. A valid zero
sets `has_accessibility` and must remain visible. A missing value clears the flag
and leaves the link usable for replay. Report missing values. Report nonnumeric,
nonfinite, or out-of-range values as data errors and mark their scores
unavailable; these optional-score errors do not invalidate the replay link.
Retain the original source attribute for diagnosis. This does not relax replay
errors for unknown event types or missing required network state.

Use the same fixed 0-1 color scale across scenarios. Show unavailable values in
gray and label them **Unavailable**. Score-dependent opacity must not hide valid
zero values.

### Directed road geometry and inspection

Keep every directed scenario link's identity. When a reverse counterpart exists,
show two adjacent strips with independent accessibility colors and selection
identities. Otherwise show one strip. A reverse pair still has two strips when
its scores are equal or unavailable. Do not average the two scores.

Detect reverse counterparts from swapped endpoint IDs, using `origid` to
distinguish parallel roads. A shared `origid` alone does not establish a reverse
pair. For the audited scenario, unordered endpoints plus `origid` identify all
reverse pairs uniquely, and paired links also have matching `modes`. Validate
uniqueness for each loaded network rather than arbitrarily pairing ambiguous
records. Pairing affects presentation only; replay links and queues stay
separate.

Road inspection resolves the selected scenario link and shows its link ID,
endpoints, accessibility or unavailable state, and available scenario attributes.
It no longer requires an OSM edge lookup or downloaded OSM tags. `origid` remains
source metadata and can be used for reverse-pair matching without an OSM request.

The read-only audit of `simulator/output/1_scenario.sqlite` on 2026-11-06 found:

| Finding | Count |
| --- | ---: |
| Directed link records, all with `oneway="1"` | 611,441 |
| Unambiguous reverse-link pairs | 301,611 |
| Links without a reverse counterpart | 8,219 |
| Reverse pairs with two numeric, different accessibility values | 572 |
| Endpoint pairs containing two parallel reverse pairs | 5 |

For example, links `101638` and `101637` connect nodes `5769133136` and
`5769133139` in opposite directions, with accessibility `0.4296` and `0.7366`.
Both have `origid="609039916"`. All inspected records are directed; two-way
travel is represented by separate records. These counts cover the imported
`1_scenario` only, not every scenario file.

The five parallel cases retain separate road identities. Matching by `origid`
resolves their reverse counterparts, but does not recover missing lateral
geometry: their straight segments can still overlap.

### Ownership and loading

`SimulationClient::network_geometry()` returns a `NetworkGeometrySnapshot` with
an immutable owner and this minimal view:

```cpp
struct NetworkLinkView
{
    U32 from_node, to_node;
    F64 accessibility;
    B32 has_accessibility;
    std::string_view origid;
};
struct NetworkGeometryView
{
    U64 generation;
    Span<const glm::dvec3> node_positions;
    Span<const NetworkLinkView> links;
};
```

These projections are materialized once in the scenario arena, not each frame.
Link indices retain simulation order. The snapshot retains the owner for
asynchronous builds and source-ID inspection; it does not borrow frame memory.
City builds local-plane strips, BVHs, GPU buffers, and picking mappings. Picking
ranges are unique to each build, including revisits to the same scenario.

Simulation owns the immutable network and its scenario-lifetime allocator. City
reads the completed network and owns road meshes, selection mappings, styles,
and GPU resources in its existing road lifetime. Do not add render state to
`NetworkLink` or the snapshot generator, or create an arena per link.

Roads are built asynchronously from the published scenario network. Road availability does not
depend on agents becoming visible or playback advancing. Retain the existing
Cesium surface rendering and height sampling independently of OSM.

Associate road builds and selection mappings with the scenario/network
generation. Discard stale results on a scenario change, and retain task inputs
until completion or retirement. The frame loop polls completed work and never
waits for road building, network requests, or GPU uploads. Switching scenarios
must not combine old road identities with new scores or agent state.

The unused OSM and MobilityAPI request, cache-loading, and score-matching code
has been removed. Downloaded bikeability and walkability scores are not overlay
choices. Existing cache files are left on disk.

City accepts only its current road-build request. A network generation alone is
not sufficient when an area is left and revisited with the same network.
Inactive cities still collect completed jobs on the main thread, because Road
results can own GPU handles. Road processing of surface tiles uses tracked jobs
that retain their BVH. Tile revisions reject stale GPU replacements; until a
current replacement is ready, old road mesh parts draw as ordinary surface.
Agents clear on a generation change even if the next frame is unavailable;
same-generation buffering or failure retains the last complete visuals.

### Implementation defaults

The implementation uses these defaults:

- Keep the fixed 2-metre total display width. A reverse pair divides that width
  into two strips; an unpaired link uses one full-width strip. Do not derive
  width from `permlanes` or `effectivelanewidth` in this first change.
- Retain the existing vehicle-count overlay and hover count, with counts keyed
  by directed scenario link rather than aggregated by OSM way. Keep domain
  counts separate from visual poses and accessibility.

### Verification

Regression fixtures cover missing, zero, invalid, and valid accessibility values; reverse links
with equal and different scores; parallel roads sharing endpoints; and unpaired
links. They also cover picking identities, retained snapshot lifetime, generation
changes, per-link counts during buffering, and stale tile replacement rejection.
Client and shader builds validate the integrated path. Full on-screen behavior
requires a running scenario server and a usable Cesium tileset.
