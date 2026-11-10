#pragma once
#include "simulation/simulation_client.hpp"
namespace simulation
{
struct SimulationClientTestAccess
{
    static void setup(SimulationClient& client, F64 start, F64 end) noexcept;
    static void setup_transport(SimulationClient& client, async::ThreadPool* pool, String8 url) noexcept;
    static void queue(SimulationClient& client, Buffer<const SimulationEvent> events, F64 covered_until) noexcept;
    static SimulationFrame advance(SimulationClient& client, Arena* arena, F64 delta, B32 playing = true) noexcept;
    static const ReplayState& state(const SimulationClient& client) noexcept;
    static bool buffers_drained(const SimulationClient& client) noexcept;
};
}
