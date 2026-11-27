# Scenario network loading and event streaming design

This document describes the implemented import, transport, and playback
contracts. [Unimplemented design](#unimplemented-design) lists the remaining
work separately. The application layer overview and scenario road implementation are
in [Design.md](Design.md). [Playback timing](time_sync.md) gives a shorter
overview of clock advancement, buffering, and the application frame loop.

Each scenario has one SQLite database with `nodes`, `links`, `network`, and
`events`. The importer preserves network attributes as columns and replaces node
coordinates with ECEF metres. Setup downloads the complete selected network as
a FlatBuffers snapshot; network transport does not serialize or parse JSON.
Playback then streams ordered source events with IDs and link free-flow speed.

`simulation::SimulationClient` owns loading, transport, event buffers, coverage,
and the playback clock. Its `SnapshotGenerator` owns replay state and evaluates
vehicle poses against the immutable network. City owns visual caches, terrain
sampling, pipelines, and drawing. Playback starts with empty state at the first
source event and proceeds forward.

Queue placement is a deterministic display approximation between recorded
events. It does not generate traffic events or replace MATSim's simulation.

## Implemented design

### Design overview

The importer creates the scenario database. The server supplies its complete
network during setup and ordered event snapshots during playback. The client
publishes a completed network before requesting events, then uses that network
to resolve links and place agents in queues on the simulation owner thread.

```mermaid
flowchart TD
    subgraph Import[Scenario import]
        network_xml["network.xml<br/>All nodes and links"]
        events_xml["events.xml<br/>All event types in source order"]
        importer["import_playback_sqlite.py"]
        network_xml --> importer
        events_xml --> importer
        subgraph Database[One SQLite database per scenario]
            network_table[(network: root and containers)]
            nodes_table[(nodes)]
            links_table[(links)]
            events_table[(events)]
        end
        importer --> network_table
        importer --> nodes_table
        importer --> links_table
        importer --> events_table
    end

    subgraph Server[Simulator server workers]
        network_http["HTTP network endpoint<br/>Cached FlatBuffers network and revision"]
        event_query["Event query<br/>Ordered source events and time coverage"]
        network_table --> network_http
        nodes_table --> network_http
        links_table --> network_http
        links_table -->|Source freespeed| event_query
        events_table --> event_query
    end

    subgraph Client[Simulation layer]
        setup["Select scenario and start setup"]
        load_task["Async HTTP load task<br/>Verify FlatBuffers once, validate, build network"]
        publish["Poll worker completion<br/>Publish validated runtime network"]
        network_state["Immutable simulation::Network<br/>Nodes, links, typed values, and source attributes"]
        request["Request snapshot after network is ready<br/>Scenario, revision, playback, period, request ID"]
        event_buffer["Accept matching reply<br/>Retain future events"]
        apply["Apply each event once through covered playback time<br/>Stop on an event error"]
        queues["SnapshotGenerator-owned ReplayState<br/>Stable link queue order and spacing"]
        positions["Read state and evaluate vehicle poses<br/>Free-flow progress limited by predecessor"]

        setup --> load_task
        load_task -->|HTTP GET| network_http
        network_http -->|Network response| load_task
        load_task -->|Completed immutable network| publish
        publish -->|Transfer ownership| network_state
        network_state --> request
        request -->|WebSocket request| event_query
        event_query -->|"event_id, time, event_type, optional IDs, freeflow_speed"| event_buffer
        event_buffer --> apply
        network_state -->|Resolve link IDs| apply
        apply --> queues
        queues --> positions
        network_state -->|Endpoints and link length| positions
    end
    positions --> render["City layer<br/>Height adjustment, pipelines, and draw calls"]
    network_state -->|"Read-only geometry snapshot"| roads["City road build worker<br/>Directed strips and accessibility"]
    roads --> render
```

HTTP, database work, and network verification and construction run on workers. The simulation owner
thread polls completed work, applies events, and evaluates positions without
waiting. Vehicle leave events release road queue membership; person events
update their own memberships. Missing event coverage pauses the playback clock.
Replay errors stop advancement and retain the last complete scene. Scenario
changes invalidate pending results and restart setup with empty replay state.

### Simulation layer and rendering boundary

The application entry point owns `simulation::SimulationClient` and passes its
frames to city. The client is the public playback interface; `Transport` is its
internal HTTP/WebSocket interface. The dependency is `city -> simulation`.
Simulation does not include city, rendering, GPU, or tileset types.

#### Namespaces, classes, and records

The diagram uses the current class and record names. `entrypoint.cpp` is shown
as a module, not as a C++ class. Classes own stateful services; structs hold
network, replay, frame, and visual records.

```mermaid
classDiagram
    direction LR
    class EntryPoint["entrypoint.cpp"] {
        <<module>>
    }
    namespace simulation {
        class SimulationClient {
            +start(pool, settings)
            +update(frame_arena, input) SimulationFrame
            +get_status()
            +get_error()
            +get_metadata()
            +link_occupancy(arena) LinkOccupancyFrame
            +network_geometry() NetworkGeometrySnapshot
        }
        class Transport {
            +setup(pool, scenario, server_url)
            +server_update_send(update, request_id)
            +update(arena) StreamUpdate
        }
        class Network {
            <<struct>>
            source_snapshot
            nodes
            links
            node_ids
            link_ids
        }
        class NetworkNode {
            <<struct>>
            id
            position
        }
        class NetworkLink {
            <<struct>>
            id
            from
            to
            length
            speed
            display_length
            origid
        }
        class ReplayState {
            <<struct>>
            vehicles
            people
            residents
            occupied
            active
            last_event_time
            last_event_id
        }
        class SnapshotGenerator {
            +apply_events(events) ReplayError
            +evaluate(frame_arena, time) EntityPose[]
        }
        class SimulationFrame {
            <<struct>>
            generation
            evaluated_time
            availability
            entity_poses
        }
        class EntityPose {
            <<struct>>
            handle
            vehicle_type
            ecef_coord_cur
            ecef_dir
        }
    }
    namespace city {
        class City {
            <<struct>>
        }
        class AgentSystem {
            +update(visual_state, frame, render_inputs)
        }
        class AgentVisualState {
            <<struct>>
            visuals
            frame_generation
            height_requests
            +accept_frame(frame)
        }
        class AgentVisual {
            <<struct>>
            entity_handle
            pose
            height
            model_matrix
            world_bounds
        }
        class AgentRenderResources {
            <<struct>>
            agent_config
            models
        }
        class TileHeightSampler
    }
    EntryPoint *-- SimulationClient : owns
    EntryPoint ..> City : supplies frames
    City *-- AgentSystem : owns
    SimulationClient *-- Transport : owns
    SimulationClient o-- Network : retains shared ownership
    SimulationClient *-- SnapshotGenerator : owns
    SimulationClient ..> SimulationFrame : produces
    Network *-- NetworkNode : stores
    Network *-- NetworkLink : stores
    SnapshotGenerator o-- Network : retains immutable reference
    SnapshotGenerator *-- ReplayState : owns
    SnapshotGenerator ..> EntityPose : evaluates
    SimulationFrame *-- EntityPose : contains
    AgentSystem ..> SimulationFrame : reads
    AgentSystem *-- AgentVisualState : manages
    AgentSystem *-- AgentRenderResources : owns
    AgentVisualState *-- AgentVisual : caches by handle
    AgentVisualState --> TileHeightSampler : uses
```

| Responsibility | Source location |
| --- | --- |
| Shared wire enums and request parsing | `src/simulation/protocol.*` |
| Metadata, events, JSON parsing, and request serialization | `src/simulation/messages.*` |
| FlatBuffers network schema and generated accessor build | `src/simulation/network_snapshot.fbs`, `cmake/NetworkWire.cmake` |
| HTTP/WebSocket scheduling and network load completion | `src/simulation/transport.*`, `src/simulation/simulation_network_download.*` |
| Setup, clock, event buffers, coverage, and request generations | `src/simulation/simulation_client.*` |
| Runtime ECEF network, validation, and exact-ID maps | `src/simulation/network.*` |
| Event dispatch, person/vehicle state, queues, and pose evaluation | `src/simulation/source_replay.*` |
| Frame values and availability | `src/simulation/frame.hpp` |
| Visual cache, terrain queries, transforms, culling, and drawing | `src/city/agent.*` and other city rendering components |

`Transport` returns completed immutable networks and events separately. The server joins
an event to its link only to supply free-flow speed. Transport does not join
nodes, links, and events. `SnapshotGenerator` resolves event link IDs against the
loaded network when it applies events.

#### Frame contract and memory ownership

`update(frame_arena, PlaybackInput)` accepts a scenario, elapsed frame time,
fetch period, and playing flag. It returns a complete `SimulationFrame` for the
time actually evaluated, independent of event batch boundaries.

Each `EntityPose` contains a generation-checked handle, vehicle type, and
double-precision ECEF position and heading. The frame carries the playback
generation, evaluated time, and availability. It contains no GPU handles,
model transforms, source ID strings, or pointers into mutable replay records.
Unpositioned vehicles and people remain in replay state but have no output pose.
City selects vehicle models and performs camera culling.

Status, errors, and scenario metadata use separate accessors.
`network_geometry()` returns a retained immutable snapshot with a network
generation, ECEF node positions, directed endpoints, accessibility/validity, and
source `origid`. City builds roads from that view; no OSM join is needed.
`link_occupancy()` returns a `LinkOccupancyFrame` with the network generation,
evaluated time, availability, and counts keyed by zero-based directed link index.
A ready empty count frame clears counts; an unavailable frame preserves the last
complete counts. These data are independent of pose visibility.

| Memory | Owner and lifetime |
| --- | --- |
| HTTP response and task inputs | Owned by the load task until completion or retirement. The worker copies the binary body into aligned network-owned storage before retaining views. |
| Immutable network | `Network` owns its allocator, aligned FlatBuffers `source_snapshot`, scenario and revision views, PMR containers, exact-ID maps, and once-built geometry projections. Road snapshots retain this owner until their work and inspection references are released. |
| Mutable replay | `SnapshotGenerator` owns its allocator and `ReplayState`, and retains a shared immutable network reference. |
| Retained event batches | `SimulationClient` owns batches independently of each transport polling arena. |
| Pose array and occupancy entries | The caller's frame arena; valid only until that arena resets. City retains its own values. |
| Visual cache and height requests | City-owned storage, independent of replay and frame memory. |

A worker builds a private network. The owner thread publishes only a completed
result for the current generation. Live event mutation and pose evaluation run
on that owner thread. `ArenaResource` supplies the owning allocator to PMR
containers; there is no arena or mutex per node, link, or entity.

City copies frame values into its visual cache and never retains frame pointers.
A ready empty frame clears the scene. Unavailable output during same-generation
buffering or failure preserves the last complete scene. A new generation clears
old visuals even before a ready frame arrives. Generation and handle checks
reject stale height results and obsolete visual state. A failed event
group publishes neither partial poses nor partial link statistics.

Terrain height adjustment changes presentation only. Camera, UI, and terrain
work continue while playback is paused or failed. The frame loop polls task
results without waiting. Transforms change only when a pose or another visual
property changes. Camera zoom and model scale do not change queue spacing,
event timing, or occupancy.

### Movement model

MATSim's default QSim speed calculator uses the minimum of vehicle maximum speed
and link free-flow speed when no custom speed calculator applies. QSim uses
link length and that speed to calculate an earliest exit time, adjusted to its
timestep. Capacity and downstream conditions can delay the actual exit. See
[DefaultLinkSpeedCalculator](https://github.com/matsim-org/matsim-libs/blob/main/matsim/src/main/java/org/matsim/core/mobsim/qsim/qnetsimengine/DefaultLinkSpeedCalculator.java),
[QueueWithBuffer](https://github.com/matsim-org/matsim-libs/blob/main/matsim/src/main/java/org/matsim/core/mobsim/qsim/qnetsimengine/QueueWithBuffer.java),
and [QNodeImpl](https://github.com/matsim-org/matsim-libs/blob/main/matsim/src/main/java/org/matsim/core/mobsim/qsim/qnetsimengine/QNodeImpl.java).

MATSim's documented event snapshot queue mode estimates progress from free-flow
travel time and positions waiting agents back from the link end. It limits
following agents against the queue and the preceding vehicle, with spacing
derived from its visualization and storage settings. See
[SnapshotGenerator queue positioning](https://matsim.org/doxygen/classorg_1_1matsim_1_1core_1_1events_1_1algorithms_1_1_snapshot_generator_1_1_event_link.html).
This design adopts that placement principle with an explicit spacing parameter
and consistent link-distance units. It does not reproduce QSim's timestep rules
or its exact buffer placement. The client state follows the collections in
[Snapshot generator design](#snapshot-generator-design).

For an agent on a link of positive length, first calculate its desired position
without other traffic. The queue pass below then determines its displayed
position:

```text
elapsed = max(playback_time - event_time, 0)
desired_distance = clamp(start_fraction * length + elapsed * freeflow_speed, 0, length)
```

`length` is the MATSim link length in metres. `freeflow_speed` is metres per
second. Time is simulation time in seconds. ECEF endpoints use double precision.
The geometric distance between endpoints can differ from `length`; use the
declared length for timing and the endpoints for display. Keep the existing
terrain height adjustment after this horizontal movement calculation.

The transmitted `freeflow_speed` means the link's imported `freespeed`. It is
neither an observed average speed nor a claim about an individual vehicle's
maximum speed. The current inputs do not establish vehicle speed limits or
custom MATSim speed rules. An effective per-vehicle speed would require those
additional inputs and an explicit contract change. Static `network.xml` also
does not describe later speed changes from a separate network change source.

For an otherwise empty 100 m link at 10 m/s, an entry at time 0 reaches the
endpoint at time 10.
If the leave event occurs at time 25, the agent stays at the endpoint for the
remaining 15 seconds. A leave event received at time 8 takes precedence and
places the agent at the endpoint at time 8. This correction is possible because
the displayed trajectory is an approximation between recorded events.

#### Event behavior

| Source event | Client behavior |
| --- | --- |
| `entered link` | Join the link queue in source order, set `start_fraction = 0`, and start movement. |
| `left link` | Unlink from the queue, set position to the endpoint, and stop movement until the next event. |
| `vehicle enters traffic` | Join the link queue when position is known; use `relativePosition` as the desired starting fraction. |
| `vehicle leaves traffic` | Unlink from any queue and remove the agent, including when no position is available. |

Event types remain their exact source strings. At equal times, source order
decides the final state. An arrival followed by a new departure at the same time
produces a new active trip. A `left link` event releases the queue slot but keeps
the vehicle visible at the endpoint until its next event. That vehicle does not
block residents still on the link.

`relativePosition` is necessary for a departure partway along a link. Preserve
it as optional `relative_position` in the database and message. If it is absent
on an entry into traffic, retain the event state but keep the agent unpositioned
until a subsequent event supplies a known position. The client does not assume
the value is zero. An explicitly supplied link that does not exist is an error,
even if the optional fraction is absent.
An unpositioned agent has no queue membership. For a known partial departure,
the recorded fraction determines desired progress; an occupied queue can place
the new agent behind an earlier entrant. This is a visual correction, not a
change to the source fraction or event time.

For `length == 0`, move to the endpoint immediately. For positive length and
`freeflow_speed == 0`, remain at the starting fraction until another event.
Reject negative or non-finite playback lengths and speeds. Missing required
network values fail import or setup; invalid values encountered during replay
stop playback with event ID, type, and reason. They are not zero defaults.
A coincident pair of endpoints with positive declared length has fixed display position and normal
event timing. Keep the last valid heading when no direction can be calculated.

#### Link queues

Maintain one logical FIFO queue per directed link. Normal and positioned
partial entries join in `(entry_time, source_event_order)`. Queue order is
stable until an event removes an agent; a faster follower cannot pass a leader
through position calculation alone. An event may remove any member, including
a non-head member, because recorded events remain authoritative.

Use one logical queue even when the source has several lanes. This follows the
single ordered placement principle without inventing lane assignments from
link events. Lane, capacity, and effective cell-size attributes remain in the
stored source columns and retained FlatBuffers snapshot; they are not typed runtime
fields or queue inputs. Flow capacity is not interpreted as a vehicle count.

Define `queue_spacing_m` as finite positive spacing between agent reference
positions in displayed road metres. Use an explicit playback setting, with
7.5 m as the default for all vehicles. This is a display parameter, not a value
recovered from the event stream. Apply it consistently to the scenario; it does
not change automatically with queue occupancy or vehicle type.
Resolve a zero-initialized configuration to the default during setup; the queue
pass receives the resolved positive spacing.

Let `display_length` be the distance between the ECEF endpoints. Convert spacing
to the same link-distance units as `desired_distance`:

```text
spacing_on_link = queue_spacing_m * length / display_length
```

This conversion keeps visual spacing in metres when declared link length and
endpoint distance differ. The current `simulation_queue_distance()` calculates
this conversion during evaluation. If either length is zero, retain ordering
and event handling but place residents at the available point; longitudinal
separation is impossible on that geometry.

For a positive-length link with distinct endpoints, visit residents from head
to tail once per position update:

```text
position_limit = length
for each agent in entry order:
    elapsed = max(playback_time - agent.event_time, 0)
    desired_distance = clamp(agent.start_fraction * length
                             + elapsed * agent.freeflow_speed, 0, length)
    distance_on_link = min(desired_distance, position_limit)
    fraction = distance_on_link / length
    ecef_position = position_from + fraction * (position_to - position_from)
    position_limit = max(0, distance_on_link - spacing_on_link)
```

The first agent can reach the endpoint. Following agents stop at the available
space behind it. A moving leader also limits following positions. Distinguish
being constrained by a predecessor from being stationary: a constrained agent
can move when its predecessor moves. `freeflow_speed` remains the desired
speed; do not replace it with zero when an agent becomes constrained.

For example, let both link and display length be 100 m and spacing be 7.5 m.
Three agents whose desired distances have reached the endpoint are placed as
follows. Entries are ordered A, B, C:

| State | A | B | C |
| --- | --- | --- | --- |
| All three remain on the link | 100 m | 92.5 m | 85 m |
| A receives `left link` | Out of queue | 100 m | 92.5 m |

Evaluate all ready events before placing queues. Thus an equal-time leave and
entry release and acquire membership in source order without drawing an
intermediate frame. An early leave removes its agent even when the display
has not reached the endpoint. Every new entry first removes any previous queue
membership, including on the same link, so an agent belongs to at most one
queue. Person arrivals update person memberships; they do not imply a vehicle
leave event.

Recalculate layout from current residents, their original entry data, and
playback time. Do not integrate spacing from the previous rendered frame.
When a leader leaves, followers can advance immediately to the newly available
positions in the example. This is snapshot placement, without acceleration or
a discharge-rate simulation. Keeping it independent of frame history makes
pause, repeated evaluation, variable frame rate, and different event batch
boundaries consistent. Write calculated positions only to frame storage, not
back into the vehicle records.

If spacing would put an agent before the link start, clamp it to zero. Additional
agents can coincide at the start when the link is full or several enter at once.
No agents are dropped, moved to another link, or delayed in the event stream.
There is no overflow counter yet. The overlap is a limitation of this bounded
queue, also relevant for zero-length and coincident-endpoint links.

Queue membership belongs to the generator-owned `simulation::ReplayState`, not
to the immutable network. A `LinkResidents` array is indexed by resolved link
index, with collection heads, tails, and counts as defined in
[Snapshot generator design](#snapshot-generator-design). Vehicle records store
previous and next indices plus membership state. Zero indices represent empty
lists; published entity handles also carry a generation. The generator uses its
own allocator and maintains a list of occupied links. Queue edits run on the
owner thread and require no per-link locks or arenas.

Append and removal are constant-time operations. The layout pass is linear in
positioned residents and occupied links; it does not scan every network link or
sort residents each frame. Initialize membership empty and update it by applying
ordered events exactly once. The pure `simulation_queue_distance()` helper
calculates bounded progress; generator tests also exercise complete queue layout.

### Database format

Use four application tables: `nodes`, `links`, `network`, and `events`.
There is no schema version tracking. Diagnostics use a sidecar output rather
than another application table.

#### Store network attributes as columns

The `nodes` table holds one row per node, including isolated nodes. The `links`
table holds one row per link, including unused links. Each table uses the source
`id` as its TEXT primary key. Nodes and links can have identical IDs.

The `network` table holds only the root network, nodes-container, and
links-container attributes. Its structural `record_type` primary key identifies
the owning XML element. This holds normalized CRS and container settings without
mixing metadata into topology rows.

All source attributes, including nested named attributes, become original-name
TEXT columns in the owning table. Columns are discovered independently for each
table during import, so unknown attributes are retained without a code change.

Examples include `id`, `from`, `to`, `x`, `y`, `z`, `lon`, `lat`, `length`,
`freespeed`, `capacity`, `permlanes`, `modes`, and `oneway`. Container attributes
such as `capperiod` remain on their container row. A nested MATSim
`<attribute name="origid">00042</attribute>` becomes an `origid` column on its
owner, with the text value `00042`. The same rule applies to root, container,
node, and link custom attributes, including `coordinateReferenceSystem`.

Except for converted coordinates and CRS metadata, XML values use SQLite TEXT
affinity to preserve their spelling, leading
zeros, and precision. Missing values are NULL; explicitly empty values are
empty strings. Consumers parse numeric values when needed. XML entity escapes
are decoded by the XML parser. Namespace-qualified names use ElementTree's
`{namespace URI}local_name` form. This is an attribute-value representation,
not a byte-for-byte XML archive: formatting, comments, and nested attribute
Java class descriptors are not stored.

Do not add `osm_way_id`, `source_x`, renamed IDs, or `import_info_json`.
The importer replaces node `x/y/z` with ECEF metres and writes all three
components even for a 2D or `lon/lat` source. These columns retain TEXT affinity
with round-trip double-precision decimal values. Source `lon/lat` attributes
remain unchanged, but playback always uses `x/y/z`. The `network` root row's
`coordinateReferenceSystem` is set to `EPSG:4978`; existing container CRS
metadata is normalized too. There are no duplicate source-coordinate columns.
When source `lon/lat` is present, it supplies longitude/latitude directly.
Otherwise `--network-crs` overrides `coordinateReferenceSystem` for source
`x/y`. Missing source CRS requires an explicit override; it is not guessed.
For geographic or projected inputs, height is treated as ellipsoidal height and
defaults to zero when absent. Already-geocentric inputs require all three
coordinates. The importer does not infer a vertical datum.

The separate primary keys allow node and link IDs to overlap. Endpoint
validation checks `links.from` and `links.to` against `nodes.id`. Event link
validation checks `links.id` during import. There are no database triggers or derived identifiers.
The database is published as an immutable scenario, not an editable topology.

Duplicate names within a row, metadata collisions with `record_type`, and column
names within one table differing only in ASCII case fail the import rather than discard values.
Nested attributes must have scalar text values. SQLite column-count and
identifier limits also apply; import failure leaves the previous database intact.

#### Store compact events

| Column | Type | Purpose |
| --- | --- | --- |
| `event_id` | INTEGER PRIMARY KEY | Original event sequence, used to order equal-time events. |
| `time` | REAL NOT NULL | Original finite simulation timestamp. |
| `event_type` | TEXT NOT NULL | Exact source type for every event, including custom types; no numeric whitelist. |
| `person_id` | TEXT, nullable | Exact source person ID, separate from vehicle identity. |
| `vehicle_id` | TEXT, nullable | Exact source `vehicle` attribute. |
| `link_id` | TEXT, nullable | Source link ID; validated against network link rows whenever supplied. |
| `relative_position` | REAL, nullable | Source fraction when supplied; must be finite and in `[0, 1]`. |

Every event type is imported, but only the fields above are retained. Other
event attributes are not stored, and there is no `attributes_json` column.
Indexes cover `(time, event_id)` and `(vehicle_id, time, event_id)`. Import does
not require matching entry/exit pairs and preserves the original event sequence.

#### Import sequence

1. Resolve every scenario's input and output paths and detect naming conflicts.
   Check all existing output databases and diagnostics for replacement
   availability before parsing XML; reject journals and busy destinations.
2. Create a temporary database beside the intended output. Enable foreign keys.
3. Parse network, container, node, and link attributes. Add original-name TEXT
   columns as needed and flatten nested named attributes onto their owner.
4. Validate source coordinates, link endpoints, and required playback values.
   After XML parsing (so late CRS metadata is available), transform nodes to
   ECEF with `pyproj` in bounded batches. Replace `x/y/z`, normalize CRS metadata,
   and report progress. Conversion failure leaves the previous database intact.
5. Import every event type in batches, retaining the documented event fields. Validate
   supplied link IDs for every event type. Validate supplied relativePosition
   values as finite fractions in [0, 1], regardless of type. Missing optional
   attributes remain NULL; do not drop records without vehicle/person/link IDs.
6. Create indexes and verify references and counts. The server generates the
   network revision from stored values; no revision column is added to the tables.
7. Close the database and recheck destination availability before replacing the output. On failure, retain the
   previous complete database. A Windows sharing violation reports the locked
   output and leaves it intact.

`--limit-events` limits events only; it must not truncate the network. Network
reuse through `--network` may avoid repeated parsing, but each scenario database
still contains its own complete copy. Progress messages cover network parsing,
coordinate conversion, event batches, and publication. The importer calculates
no movement vectors or entry/exit pairs.

### HTTP network contract

Implemented endpoint: `GET /scenarios/{encoded_name}/network`. The decoded name
must match a discovered scenario; it is never used directly as a filesystem path.
HTTP and event workers use `SimulatorScenarioDatabase`, which retains one read-only
connection for the loaded scenario. Access is serialized on the workers; the frame
loop never takes this database lock. Each response uses its own read transaction.

Responses use `Content-Type: application/vnd.dtcity.network+flatbuffers` and the
schema in `src/simulation/network_snapshot.fbs`. The root is
`simulation.wire.NetworkSnapshot`, with file identifier `DTNW` and
`format_version = 1`. The success payload contains:

| Fields | Contents |
| --- | --- |
| `scenario`, `revision` | Exact scenario name and the network change-detection token used by event requests. |
| `node_positions`, `node_ids` | Parallel arrays of double-precision ECEF `x/y/z` and exact source IDs. |
| `links`, `link_ids`, `origids` | Parallel arrays of typed directed links, exact IDs, and source `origid`. A link contains endpoint indices, length, free-flow speed, accessibility, and its missing/valid/invalid state. |
| `nodes_source`, `links_source`, `network_source` | Complete source column tables for nodes, links, and root/container metadata. Node and link rows follow the typed array order. |

An `AttributeTable` stores its row count and named columns. Each `AttributeColumn`
stores string `values` and byte `present` arrays with one entry per row.
`present[row] == 0` represents SQL NULL; `present[row] == 1` with an empty string
represents non-null empty text. These tables retain every stored column and its
original text, including numeric spelling, Unicode, and arbitrary nested source
attributes. Typed numeric fields serve runtime construction; the source column
tables preserve the complete import. IDs are never converted to numbers.

The metadata source table carries `EPSG:4978` and container settings. The server
reads the imported ECEF values without CRS conversion. The client uses those
typed coordinates and endpoint indices to build runtime topology. Missing or
invalid accessibility remains distinct from a valid score of zero and does not
make an otherwise valid link unusable.

A deterministic 64-bit FNV-1a token over length-delimited source column names
and values identifies the network contents. It is a change-detection token,
not an authentication checksum or schema version. HTTP and event queries use
the same cached token. Setup validates and hashes the network once. Event windows
reuse that result. Selecting another database, replacing its file, an explicit
reload, or a change reported by SQLite's connection-local `PRAGMA data_version`
invalidates the cache. The change check opens the same read snapshot used by the
response, including when another connection writes through WAL. No version or
cache metadata is added to the scenario database.

`SimulatorScenarioDatabase` retains one immutable serialized snapshot for the
active scenario. The first network request builds it from the read snapshot;
later requests reuse those bytes instead of serializing again. Revision
invalidation also clears the cached snapshot. A reply retains shared ownership,
so a reload or scenario switch cannot release bytes still being sent. This is
one serialization per cache lifetime, not a persistent file or a cache of every
scenario. Network responses never pass through a JSON DOM or JSON writer.

Unknown scenarios return 404, unavailable databases 503, invalid topology 422,
and serialization failures 500. Error responses use the same FlatBuffers root
with an explicit `error` field rather than a successful empty network.
Serving a valid empty topology remains supported.

`cmake/NetworkWire.cmake` generates C++ accessors and builders using the installed
FlatBuffers package's `flatc`. Client, simulator, and tests share the schema and
generated include path through `dtcity_network_wire`. Each build tree owns its
generated `simulation/network_snapshot_generated.h`; no object API or runtime
schema parser is used. Event requests, event replies, and metadata remain JSON.

### Event stream contract

All source event types are preserved as strings. The server does not reduce
person/vehicle history to one latest event per identity. Import and transport
retain even types without a replay handler; the generator reports those types
as errors when encountered.

Requests use `ServerUpdate` with `name`, `playback`, positive `period`,
`request_id`, `network_revision`, and `replay_from_start`:

- False: return every event in `[playback, playback + period)`.
- True: return every event before `playback + period`, including the full prefix.
- Both paths order by `(time,event_id)` and use a left join to links for speed.
- The revision check and query run in one SQLite read transaction.
- Normal windows use both time index bounds; the history query uses a separate
  prefix predicate so it cannot force normal windows to scan earlier events.

The simulator UI shows request status and the reply count. It does not retain,
format, or draw a JSON preview of requests or responses.

Replies use `SimulationMessageKind::EventStream` and include scenario, request
ID, revision, history flag, and a `stream` array. Each event contains:

```json
{
  "event_id": 123,
  "time": 22765.125,
  "event_type": "entered link",
  "vehicle_id": "22180_bicycle",
  "person_id": null,
  "link_id": "road",
  "relative_position": null,
  "freeflow_speed": 10.0
}
```

Missing IDs, fractions, or speeds are null. An event with a link receives that
link's finite nonnegative freespeed for every event type, including leave events.
An event without a link receives no speed. Position, direction, endpoint IDs,
and repeated network attributes are not sent.

Unknown scenarios, malformed rows, and revision mismatches return an error
envelope with scenario and request ID. The client rejects stale request epochs,
scenarios, and revisions. Transport request IDs remain distinct across setup
attempts even if the caller reuses its own request ID.

`Transport` parses source IDs without numeric conversion and returns
arena-owned `SimulationEvent` records through `StreamUpdate::events` with the
`Events` flag. It does not join them to nodes or links. `SimulationClient` owns
retained event buffers and contiguous time coverage. It feeds events to the
generator exactly once, preserving equal-time source order across replies.
The unused geometry-event decoder, replay owner, and OSM way-count cache have
been removed. The retired wire message ID remains reserved so the active
message IDs do not change.

### Client ownership and setup

#### Internal transport setup

Network setup uses one HTTP load task. Its completion callback calls
`Network::load` on the worker to verify the FlatBuffers response once, validate the envelope,
and build the runtime network. The facade publishes only the completed result
for the current generation; there is no second network-construction task.

```mermaid
sequenceDiagram
    participant S as SimulationClient / owner thread
    participant C as Transport
    participant T as HTTP load task
    participant H as Simulator HTTP worker
    S->>C: setup selected scenario
    C->>T: Start SimulationNetworkLoadTask
    T->>H: GET scenario network
    H-->>T: Cached FlatBuffers network and revision
    T->>T: Verify once; validate envelope, topology, and ECEF values
    T->>T: Build owned Network, ID maps, and geometry projections
    S->>C: Poll update without waiting
    C-->>S: Completed immutable Network for matching setup generation
    S->>S: Publish network
    Note over S: Create SnapshotGenerator with empty ReplayState
    S->>C: Request events from beginning of file
    C-->>S: Ordered events and coverage
    S->>S: Apply events through covered time
    S->>S: Evaluate and publish complete poses
```

`Transport::setup(pool, scenario, server_url)` stores the running handle in its
private `AsyncTaskStatus<SimulationNetworkLoadTask>* network_load_task`, alongside
`setup_generation`. State progresses from zero-initialized `None` to `Loading`,
then `Ready` or `Failed`.

`Transport::update()` polls completion even while WebSocket is disconnected.
A completed result transfers a `shared_ptr<const Network>` through
`StreamUpdate::network` with the `Network` flag. `Ready` means envelope and
topology validation and runtime construction have all completed. Failed loads
preserve the specific worker error and do not publish a partial network.
Event batches use the caller's update arena, so the facade retains or copies
them before clearing that memory.

The HTTP completion callback delegates verification and construction to `network.cpp`.
`Network::load(body, error, expected_scenario)` retains one aligned copy of the
FlatBuffers body in `source_snapshot`. It verifies buffer structure and checks
the format version, scenario, nonempty revision, parallel array lengths, and
source column layout before publishing a result. Generated accessors read the
buffer directly; no JSON parser or unpacked FlatBuffers object tree is created.
Scenario, revision, ID, and source attribute views borrow only network-owned bytes.
The loader reads finite ECEF `x/y/z`, validates link endpoint indices and required
lengths and speeds, and builds exact-string ID maps and geometry projections once.
It does not project coordinates or use retained source `lon/lat` for playback.
No published views point into HTTP or scratch memory.

| Record | Current contents |
| --- | --- |
| `NetworkNode` | Exact source ID and ECEF position. |
| `NetworkLink` | Exact source ID, endpoint indices, declared length, free-flow speed, display length, source `origid`, accessibility, and a validity flag. |
| `Network` | Allocator, memory resource, aligned `source_snapshot`, scenario and revision, typed nodes/links, ID maps, minimal geometry projections, and accessibility diagnostics. Unconsumed source attributes remain in the FlatBuffers column tables. |
| `SimulationNetworkLoadTask` | Scenario, setup generation, cancellation flag, and shared immutable network result. The enclosing task status owns HTTP inputs and error state. |

The facade retains the selected scenario; transport retains the loaded network
revision for event requests. IDs use string equality, not numeric conversion or
hash equality alone. Simulation IDs are independent of OSM IDs.

A scenario switch invalidates outstanding network and event work, retires the
old generator before releasing its network, and starts with empty person,
vehicle, and queue state. Tasks retain their inputs until completion or
retirement. Superseded tasks use cooperative cancellation and `async_task_retire`;
a pool-owned collector releases completed work, and shutdown drains collectors.
No worker dereferences a destroyed client and no frame waits for retirement.
Cancellation is checked before loading and before publishing the worker result.
Generation checks discard stale results.

Event requests begin only after runtime network publication. The first request
uses the history flag; later requests use distinct IDs and contiguous intervals.
The facade starts at the first source event time. Only one event request is
outstanding. Pending and future owned batches retain unapplied events, including
equal-time groups split across replies. Polling cannot replace an unfulfilled
history request with an interval-only request.

#### Seeking

`PlaybackInput::seek` with `seek_time` requests an absolute time, clamped to
the scenario range. Replay state only moves forward:

- A forward seek keeps the generator and the received windows.
- A backward seek discards the windows and invalidates the outstanding request.
  It then sends one history request through `seek_time + fetch_period` and
  replays from an empty generator.
- A seek request extends its window through `seek_time + fetch_period`, so a
  far forward seek needs one round trip.

`SeekTask` moves the generator and both windows to a worker. The worker applies
at most `seek_event_budget` events per step. It checks cancellation between
steps and yields the thread. For a rebuild, the worker creates the empty
generator and releases the previous one, so neither runs on the frame thread.
No request starts while a step owns the generator. If coverage does not reach
the target while both windows are full, the step stops before the exclusive
coverage boundary, and the next window continues the seek. A completed step
returns the state to the client. When the state reaches the target, `_advance()`
publishes that frame without elapsed time. A later seek to an earlier time
retires the running step, and the pool collector releases its state.

During a seek, the status is `Seeking`, frames are unavailable, and City keeps
the last scene of the same generation. Seeks do not change the frame generation.

#### Snapshot generator design

`SnapshotGenerator` owns one `ReplayState` in `source_replay.*`. MATSim's
separation of event state, link collections, and position output is the structural
reference. The reference reviewed is
[`SnapshotGenerator` at revision `0f60e5f4`](https://github.com/matsim-org/matsim-libs/blob/0f60e5f4dfc7e30a477b4e998a0a9e6bddbb2d55/matsim/src/main/java/org/matsim/core/events/algorithms/SnapshotGenerator.java).
Its `EventLink` keeps driving, traffic-entry buffer, waiting, and parking
collections; its `EventAgent` stores identity, event time, and current link.
Here, city consumes frame poses directly, without a movie file or fixed snapshot
interval. Recorded events determine transitions; intermediate poses are visual
approximations.

A server event batch contains ordered source events. A display snapshot contains
positions evaluated from the resulting state. Receiving a batch does not replace
replay state. Preserve all event types in import and transport; the replay
handler registry determines which types the client supports.

| Client type | Responsibility and stored data |
| --- | --- |
| `simulation::SimulationClient` class | Owns the selected network, generator, transport, pending event buffers, time coverage, playback clock, seek task, request/scenario generations, and public status. Assembles and publishes `SimulationFrame`. |
| `SnapshotGenerator` class | Retains a fixed immutable reference to the selected `Network` and resolved display settings. Owns `ReplayState`. Applies events and evaluates poses; it does not request events or advance the clock. |
| `Network` | Immutable nodes, links, parsed attributes, and exact-ID lookup maps. Its lifetime covers all generator access. |
| `ReplayState` | The single authoritative person/vehicle registry, per-link memberships, and last applied `(time,event_id)` cursor. No transport buffers or rendering state. |
| `LinkResidents` | One record per resolved link: driving queue, traffic-entry buffer, waiting-person list, and parked-person list, with list endpoints and vehicle/waiting/parked counts. |
| Vehicle replay record | Exact identity, resolved link, movement state, original entry time/order/fraction, free-flow speed, event-established heading/endpoint anchors, driver mapping, and membership handles. No per-frame position cache. |
| `SourcePerson` | Exact identity, activity/travel state, optional link, boarded vehicle, and person-list indices. Activity transitions are tracked, but activity metadata is not retained by the event contract. |
| `ReplayError` | Success when zero; otherwise the offending event ID, exact source type, and reason. Retained diagnostic text must outlive the input event buffer. |
| `EntityPose` / `SimulationFrame` | Frame-lifetime values: vehicle handle and kind, ECEF position and heading, evaluated time, availability, and generation. No event-parser or replay-state pointers. |

The generator separates event mutation from pose evaluation:

| Operation | Inputs | Effect and output |
| --- | --- | --- |
| `apply_events(events) noexcept` | Borrowed source-event records ordered by `(time,event_id)`, selected by the client for the covered playback time. | Validates and dispatches each event, updates owned replay state and the applied-event cursor, and returns `ReplayError`. Copies any identity or other data that must survive the input buffer. |
| `evaluate(frame_arena, time) const noexcept` | The requested covered simulation time and caller-owned frame arena. Network, settings, and replay state are already owned or referenced by the generator. | Reads state and returns all positioned vehicle poses in frame storage. Does not change memberships, event timestamps, cached positions, headings, or the event cursor. |

The registry uses separate person and vehicle maps and indexed PMR vectors.
Person `7` and vehicle `7` are distinct entities. Track driver relationships
separately from passenger boarding. A passenger does not add another road queue
resident or another vehicle count. Output contains vehicle poses only; person
activities, waiting, boarding, and driver state remain available internally.

Initialize person and vehicle state empty and begin at the first source event
in the file. Do not infer entities that have not yet appeared in an event. The
client buffers future events and submits each event exactly once. Apply every
event at or before the evaluation time in `(time,event_id)` order, including all
events with the same timestamp, before publishing poses for that time. A new
person or vehicle ID can create a record; this is not missing network state.

Do not compact the stream to one latest event per identity. An activity, a
boarding relationship, and a vehicle link entry can all remain relevant at once.
Known nonspatial events must not reset movement anchors or queue entry order.

Event handlers perform the following transitions. Each registered handler
defines its required fields and state; optional fields remain optional.

| Event meaning | Client transition |
| --- | --- |
| Person departure | End parked membership and enter the departure link's waiting-person list when a valid link is available. |
| Vehicle enters traffic | Register its driver when supplied, release that person's waiting membership, and add the vehicle to the traffic-entry buffer when its position is known. Preserve the recorded relative position. |
| Link enter | Remove prior vehicle membership and append to the link's driving queue with original entry time and event order. |
| Link leave | Release vehicle membership and retain an endpoint anchor until the next movement event. |
| Vehicle leaves traffic | Release and deactivate the vehicle; clear its driver mapping. Do not infer person arrival or end all boarding relationships. |
| Person arrival / activity start | Update the person's travel/activity state and place them in the valid link's parked-person list when available. Repeated transitions do not duplicate membership. |
| Activity end | End the activity and parked membership; wait for departure to establish the next trip. |
| Person enters/leaves vehicle | Set/clear the person's boarding relationship using exact IDs. Do not create a second moving vehicle. |
| Person stuck | Clear the person's active travel memberships and mark them stuck; do not infer vehicle removal. |
| `travelled` (teleported-leg summary) | Require a nonempty person ID and accept without changing spatial state. No vehicle, link, or free-flow speed is required. Separate arrival/activity events establish person location and activity state. Distance and mode are not retained by the current event contract. |
| Registered nonspatial event, such as a money event | Accept through an explicit handler without changing spatial state. |
| Unknown or unregistered event type | Report an error and stop playback advancement. No catch-all ignore handler. |

Waiting and parked people do not constrain the road queue. Each person belongs
to at most one of those lists, and each vehicle belongs to at most one driving
queue or traffic-entry buffer. When optional position data is absent, retain the
entity state but omit its pose and road queue membership until a later event
establishes position. For example, a traffic entry with a valid link but no
`relative_position` is unpositioned; do not substitute zero.

Missing required network state is an error. An explicitly supplied link ID that
does not resolve must not be treated as an absent optional link. Validate
supplied movement values: negative or non-finite speeds/lengths and invalid
relative positions are errors. A present relative position must be finite and
within `[0,1]`. Invalid network data found at setup fails setup; a replay failure
reports the offending event ID, exact type, and reason through the client's
error accessor. The UI shows that diagnostic and retains the last complete
scene. Do not skip the event and continue playback.

Driving and traffic-entry residents form one logical FIFO queue per directed
link, even on a multilane link. Merge the two ordered lists by
`(entry_time,event_id)` during placement without sorting every frame. Use the
[link queue calculation](#link-queues): progress follows declared link length
and free-flow speed, limited by the preceding resident and endpoint. Partial
entries use their recorded fraction with the same predecessor constraint. The
initial spacing is 7.5 m for every vehicle, configurable for the scenario.
Excess residents clamp and may overlap at the start. Only recorded events
release residents; layout generates no discharge events or spillback.

`evaluate()` calculates positions from event-established anchors and the requested
time. It may use local variables and frame scratch storage, but it must not write
calculated positions or headings back to replay records. Keep any last valid
heading needed for degenerate geometry as event-established state. Two calls
with the same state, settings, and time produce the same poses regardless of
previous evaluations, frame rate, camera position, or event batch boundaries.
Include off-camera vehicles in the complete output; city performs culling.

The client evaluates only times with complete event coverage and with all events
through that time applied. A half-open interval `[start,end)` does not establish
coverage for events at `end`; obtain the next interval or an explicit end-of-file
condition before evaluating that boundary. A valid empty interval advances
coverage. A missing reply does not. When coverage is missing, pause the playback
clock and retain the last complete scene while transport, camera, and UI keep
running. Resume from the paused time when coverage is available; do not count
buffering wall time as playback time.

If a long frame would cross the end of both retained event windows, advance only
to the last representable time before the covered interval's exclusive end.
Consume those buffered events to free the prefetch slot. Otherwise the client
would wait for a third window while its full buffer prevents another request.
Events at the boundary still require the next window before publication.

If event application fails, do not advance the published time or emit a partial
frame from the failing event group. Stop further application and expose the
error. City retains copied poses and visual state from the last complete frame,
not pointers into an expired frame arena. No partial state is published through
poses or link statistics. Automatic skipping or recovery is outside this error
policy.

Output uses generation-checked handles and exact string-ID equality. Empty list
indices and `None` states are zero. Per-link records, an occupied-link list, and
an active-vehicle list avoid full-network scans. Vehicle deactivation clears its
membership before later reuse. All live state mutations run on the owner
thread. Reuse allocations with the scenario lifetime and frame storage for pose
output; do not allocate an arena or mutex per link. Placement visits occupied
links and residents once, and never waits for tasks or transport.

The MATSim implementation is a structural reference, not the position oracle.
Use this document's distance calculation, units, and event-before-frame rule;
do not copy timestep offsets, ID-based lane placement, or generation of a
snapshot before applying the event that triggered it.

### Input compatibility

The server requires the four-table scenario format and finite ECEF node
coordinates. Layout and value checks report incompatible input explicitly.
Older geometry-only databases cannot recover the full source network; recreate
them from XML. There is no in-place reconstruction or dual-format playback path.
`EventStream` is distinct from legacy geometry messages.

The HTTP network endpoint accepts the `DTNW` version 1 FlatBuffers contract only;
there is no JSON network fallback. Upgrade the simulator and client together.
This transport change does not require reimporting an otherwise compatible ECEF
scenario database or change the JSON metadata and event message contracts.

Scenario discovery derives each scenario's time range from its own `events`
table. Database discovery, network reads, and event queries run outside the
application frame loop.

### Verification and acceptance

These are regression requirements for the implemented contracts. Small fixtures
cover edge cases before a large scenario is used for performance checks. They
are not a report that every platform or measurement was rerun for this document.

- Import two scenarios with different networks and verify independent databases.
  Verify exactly `nodes`, `links`, `network`, and `events` as application tables and preservation of
  unused links and isolated nodes, including when `--limit-events` is used.
- Compare all source attributes with their original-name columns, including
  unknown attributes, nested values, containers, Unicode, and exact IDs.
  Verify empty values and absent values remain distinct, numeric spelling is
  preserved, and name collisions fail without replacing the previous database.
- Verify geographic, projected, and already-ECEF inputs produce ECEF `x/y/z`;
  cover axis order, source height, missing height, late CRS metadata, overrides,
  missing/invalid source CRS, and preserving an existing database on failure.
  Verify the server rejects missing/non-finite ECEF components and the client
  reads them unchanged. Cover overlapping IDs, invalid endpoints, and speed/length.
- Check the FlatBuffers HTTP response includes metadata and all stored node and
  link columns, without XML records. Cover NULL versus empty text, exact numeric
  spelling, typed accessibility states, and source-to-typed row correspondence.
  Reject truncated buffers, wrong identifiers or versions, invalid endpoint
  indices, and inconsistent array lengths. Release HTTP and scratch memory before
  reading the published result to expose dangling views. Test failed setup and
  stale completion after a switch.
- Verify unchanged network requests reuse the same serialized snapshot. Cover
  writes through WAL, database replacement, explicit reload, and scenario switches;
  retained replies must remain valid after cache invalidation. Check that event
  queries and the cached network use the same revision.
- Check event interval ordering, equal timestamps, long gaps without
  exits, arrivals, repeated trips, and speed joins. Ensure
  `7` and `7_bicycle` remain different agents and a wrong revision is rejected.
- Test a pure link-progress function at entry, halfway, endpoint, and after the
  nominal traversal; test zero speed, zero length, partial starts, and early
  leave events. Test real event application from the beginning of the file.
- Test the queue-distance helper and generator with one agent, moving leaders, a stopped
  leader, and three agents waiting at the endpoint. Check the 100/92.5/85 m
  example, release of the head and a non-head member, no overtaking, and stable
  equal-time entry order. Use a 200 m declared length with 100 m display length
  to verify that 7.5 m display spacing becomes 15 m of link distance.
- Check partial entries constrained by a queue, unpositioned agents excluded
  from membership, zero-speed residents, overflow at the start, zero-length
  links, coincident endpoints, and FIFO behavior on links with multiple lanes.
  Ensure the queue does not synthesize events or enforce a new discharge rate.
- Compare layout after continuous playback, repeated evaluation, different
  event batch sizes, and different frame rates at the same simulation time.
  A culled leader must still constrain visible followers. Vehicle removal, link
  changes, slot reuse, and scenario reset must leave no stale queue handles.
- Compare full person/vehicle state across different forward event batch sizes.
  Cover parked/waiting transitions, boarding, driver changes, repeated activities,
  identical person and vehicle ID strings, optional absent links, stuck events,
  and registered nonspatial events between a link entry and exit. Verify no
  duplicate membership or vehicle counting for passengers, and no person poses.
- Start from empty state at the first source event, including a file whose first
  time is not zero. Do not invent entities before their first event. Verify each
  event is applied exactly once and a timestamp split across batches produces
  no frame until all events through that time are available and applied.
- Compare replay state before and after `evaluate()`: memberships, movement
  anchors, stored positions/headings, and the event cursor must not change.
  Repeat the same evaluation and vary earlier frame times to expose hidden
  integration or caching dependencies. Output must contain all positioned
  vehicles, including those outside the camera view.
- Verify an absent optional traffic-entry fraction leaves a valid-link vehicle
  tracked but invisible and outside the queue until position becomes known.
  An explicitly nonexistent link must instead fail, even without that fraction.
- Verify unknown types, missing required network state, negative/non-finite
  movement values, and invalid supplied fractions stop playback with the event
  ID, exact type, and reason. No later event is applied automatically. Preserve
  the last complete scene and published time even when the error follows valid
  events at the same timestamp; expose no partial frame or link statistics.
- Distinguish explicit registered nonspatial handlers from the unknown-type
  error path. Confirm import and transport still preserve unsupported types.
- Delay an event reply and verify the playback clock pauses, the last complete
  scene remains visible, and camera/UI updates continue. Empty covered windows
  allow advancement; missing windows do not. Cover the exclusive interval end,
  end of file, and resumption without adding buffering wall time to playback.
- Reset the frame arena after city copies a frame. Buffering or failure must
  still display the cached scene without reading old frame pointers. A valid
  empty ready frame must clear the scene.
- Verify network readiness gates event requests while connection progress
  continues. Test scenario changes during HTTP loading, event receipt, and
  agent rendering; no stale result may change the selected simulation.
- Build and run the relevant importer, message, scenario, and agent tests on
  Windows 11 and Ubuntu 24.04. Resolve clangd findings when changing code.

Measure database size, network response size, initial load time, peak task and
published-network memory, event response size, and frame time during setup and
scenario switches. Measure queue placement time against resident count and
confirm that it visits only occupied links without per-frame sorting or new
arenas. Explicit network records avoid XML container and attribute rows, while
compact events remove repeated geometry from the larger event dataset. Measure
the implemented FlatBuffers path and cache before choosing further optimizations.

Relevant fixtures are in `tests/simulator`: `test_import_playback_sqlite.py`,
`test_import_source_coordinates.py`, `test_transport.cpp`,
`test_scenario_database.cpp`, `test_source_replay.cpp`, `test_playback_tasks.cpp`,
`test_scenarios.cpp`, and `test_playback_stream.py`.

### Scenario roads and accessibility

[Design.md](Design.md#scenario-roads-and-accessibility) records the implemented
road path and the reverse-link data audit. City builds straight strips from the
scenario geometry snapshot, uses accessibility as its sole score source, and
has no OSM/MobilityAPI loading dependency. The unused integration code has been
removed; existing cache files are left on disk. Missing and invalid scores remain
usable for replay and display as unavailable; valid zero remains visible.
Reverse pairs have separate strips and picking identities. The total display
width is fixed at two metres, and vehicle counts use directed link indices.

Road jobs retain immutable network ownership and publish only for the current
city request. Tracked tile reprocessing keeps road BVHs alive; tile revisions
prevent old segment indices from being used with a new road buffer. Abandoned
Road results are collected on the main thread so GPU deletion remains safe.

## Unimplemented design

### Remaining queue and inspection details

These details were described in the design but are not implemented:

| Detail | Current behavior and remaining work |
| --- | --- |
| Queue overflow diagnostics | Residents clamp to the link start and may overlap. Add an overflow count or diagnostic without dropping residents or changing recorded events. |
| Spacing conversion cache | `simulation_queue_distance()` computes display-to-link spacing during evaluation. Caching it per link and spacing setting remains a performance refinement, subject to measurement. |
| Typed lane and capacity metadata | Original lane, capacity, and effective cell-size attributes are preserved in database columns and FlatBuffers source column tables. They are not typed runtime fields and do not affect the single FIFO queue. |
| Source identity lookup for vehicle inspection | Frames expose handles and vehicle types. A read-only lookup from a handle to exact source identity remains a possible extension; no such public accessor exists. |

### Deferred scope

The following capabilities are outside the implemented contract and require
additional design or input data before implementation:

- Replay-state checkpoints that shorten backward seeks.
- Person pose output or retention of additional activity metadata.
- Multiple visual lanes, lane changes, spillback, or a discharge-rate model.
- Curved movement paths when intermediate geometry becomes available.
- Vehicle-specific speed limits, custom MATSim speed rules, or time-varying
  network speeds beyond imported static link `freespeed`.
- Delta pose output, if measurements justify it.
