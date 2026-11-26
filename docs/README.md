# Documentation

Use the [repository README](../README.md) for current build presets, scenario
import, application startup, packaging, and test commands. Runtime bundles
include that README as their usage instructions.

## Architecture and playback

| Document | Purpose |
| --- | --- |
| [Design.md](Design.md) | Layer responsibilities and dependencies, memory lifetimes, scenario roads, accessibility, and picking. |
| [simulation_network_streaming.md](simulation_network_streaming.md) | Detailed import, network transport, event, replay, and queue contracts. Remaining work is separated under **Unimplemented design**. |
| [time_sync.md](time_sync.md) | Short reference for the playback clock, event buffering, and the difference between evaluated simulation time and display time. |

## Rendering and builds

| Document | Purpose |
| --- | --- |
| [gpu_height_sampling.md](gpu_height_sampling.md) | BVH construction, height queries, GPU readback, resource retirement, and focused verification. |
| [meshlet_lod.md](meshlet_lod.md) | Model LOD construction, packed meshlet layout, and shader selection. |
| [model_draws_buffer.md](model_draws_buffer.md) | Compute fallback indirect-command format, buffer lifetime, and synchronization. |
| [incremental_builds.md](incremental_builds.md) | Layer compilation, benchmark procedure, and clearly labelled historical measurements. |

## Remaining work

[TODO.md](TODO.md) tracks open development and release work. Detailed playback
extensions remain in the streaming document's
[unimplemented design](simulation_network_streaming.md#unimplemented-design).
Historical benchmark and scenario-audit results are evidence for their stated
versions and inputs, not a report of current validation.
