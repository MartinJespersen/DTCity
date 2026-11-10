#pragma once
#include "simulation/transport.hpp"
#include "simulation/source_replay.hpp"
namespace simulation
{
enum class PlaybackStatus : U32 { Idle, LoadingNetwork, Buffering, Ready, Finished, Failed };
struct PlaybackSettings
{
    F64 queue_spacing_m = 0; // Zero resolves to 7.5 metres.
    std::string server_url = "http://127.0.0.1:8080";
};
// Elapsed frame time is an input, not a requested absolute simulation time.
struct PlaybackInput
{
    std::string scenario;
    F64 delta_seconds = {};
    F64 fetch_period = 0.5;
    B32 playing = {};
};
struct PlaybackClock
{
    F64 time, start, end, waiting_until;
    B32 have_range, have_frame;
};
struct EventBatch
{
    Allocator allocator;
    Buffer<SimulationEvent> events;
    U64 cursor = {};
    EventBatch() noexcept;
};
class SimulationClient
{
    Transport transport;
    SimulationMetadata metadata;
    PlaybackSettings settings;
    PlaybackStatus status = {};
    PlaybackClock clock = {};
    async::ThreadPool* pool = {};
    std::shared_ptr<const Network> network;
    std::unique_ptr<SnapshotGenerator> generator;
    std::unique_ptr<EventBatch> incoming, pending, future;
    std::string scenario, error;
    U64 generation = {}, scenario_generation = {}, request_id = {};
    F64 covered_until = {}, requested_until = {};
    B32 awaiting_events = {}, have_coverage = {};
  public:
    SimulationClient() noexcept;
    ~SimulationClient() noexcept;
    SimulationError start(async::ThreadPool* pool, const PlaybackSettings& settings = {}) noexcept;
    void stop() noexcept;
    SimulationFrame update(Arena* arena, const PlaybackInput& input) noexcept;
    const SimulationMetadata& get_metadata() const noexcept;
    const std::string& get_error() const noexcept;
    NetworkGeometrySnapshot network_geometry() const noexcept;
    LinkOccupancyFrame link_occupancy(Arena* arena) const noexcept;
    PlaybackStatus get_status() const noexcept;
  private:
    friend struct SimulationClientTestAccess;
    SimulationFrame _advance(Arena* arena, F64 delta_seconds, B32 playing) noexcept;
};
}
