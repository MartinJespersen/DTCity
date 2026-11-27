#pragma once
#include "simulation/simulation_client.hpp"
namespace simulation
{
struct SimulationClientTestAccess
{
    static void setup(SimulationClient& client, F64 start, F64 end) noexcept;
    static void setup_transport(SimulationClient& client, async::ThreadPool* pool, String8 url) noexcept;
    static void queue(SimulationClient& client, Span<const SimulationEvent> events, F64 covered_until) noexcept;
    static SimulationFrame advance(SimulationClient& client, Arena* arena, F64 delta, B32 playing = true) noexcept;
    // Returns true while a seek task runs.
    static B32 seek_update(SimulationClient& client, Arena* arena, const PlaybackInput& input) noexcept;
    static const PlaybackClock& clock(const SimulationClient& client) noexcept;
    static const ReplayState& state(const SimulationClient& client) noexcept;
    static bool buffers_drained(const SimulationClient& client) noexcept;
};
}
