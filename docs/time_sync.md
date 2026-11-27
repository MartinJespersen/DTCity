# Playback timing

This is a short guide to the current clock and event-window behavior. The
[streaming design](simulation_network_streaming.md) defines the full storage,
transport, movement, and error contracts.

`simulation::SimulationClient` owns the playback clock, transport, event buffers,
and contiguous coverage. `update(frame_arena, PlaybackInput)` accepts elapsed
frame seconds and play/pause controls. A seek in the same input requests an
absolute time. Playback starts at the first source event with empty
person/vehicle state.

Setup downloads the complete ECEF network and builds lookup maps on a worker.
The importer owns coordinate conversion. `SnapshotGenerator` retains a fixed
immutable network reference and owns `ReplayState`, including the applied-event
cursor. Playback applies events on the scenario owner thread. A seek moves the
generator to a worker, which has sole ownership until it returns the generator.
A backward seek replays from the first event. See
[Seeking](simulation_network_streaming.md#seeking).

After the initial history request, event windows start at the previous exclusive
end. Each request has a distinct ID; only one is outstanding. Two owned buffers
allow prefetch while future events
remain in the current window. Empty replies advance coverage. All events through
the evaluated time, including equal-time events, are applied in `(time,event_id)`
order before poses are published. The last event is applied at the scenario's
final timestamp, then the clock stops.

If a long frame exceeds both buffered windows, playback consumes the covered
prefix and stops immediately before its exclusive end. This frees the prefetch
slot without applying an incomplete group of events at the boundary.

`SnapshotGenerator::evaluate()` is const and computes positions in frame storage
from original event anchors, link free-flow speed, declared length, and queue
spacing. It does not integrate positions from previous frames. Only
positioned vehicles produce poses; people remain replay records.

Missing coverage freezes the clock and returns unavailable output. Resumption
discards elapsed buffering time. Unknown types, missing required network state,
and invalid supplied values stop advancement and report event ID, type, and
reason. No partial frame or occupancy is published after an event failure.

City copies complete frames into its visual cache and keeps drawing those copies
during buffering or errors within the same generation. A generation change clears
old visuals. City retains no frame-arena pointers. A valid empty ready frame
clears the scene. Terrain adjustment never changes replay state.
Camera and UI updates continue independently of event delivery.

## Application frame timing

The main loop calls `render::render_frame_wait()` before `dt_time_update()` and
the simulation update. This waits for a reusable render frame slot. The time
update reads the OS clock and clamps the frame duration to 4-100 ms before it
is supplied to playback in seconds. These limits are application behavior;
`SimulationClient` itself accepts any finite, nonnegative elapsed duration.

`SimulationFrame::evaluated_time` is the simulation time represented by its
poses. It is not the time at which those poses reach the display. Swapchain
image acquisition, GPU execution, and presentation occur later. The current
code does not predict a presentation timestamp or compensate for that delay.

## Relevant code

- [Playback clock and event buffers](../src/simulation/simulation_client.cpp)
- [Event application and pose evaluation](../src/simulation/source_replay.cpp)
- [Application frame loop](../src/entrypoint.cpp)
- [Render frame wait, submission, and presentation](../src/render/vulkan/vulkan_if.cpp)
