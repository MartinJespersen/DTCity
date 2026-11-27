#pragma once
#include "simulation/transport.hpp"
#include "simulation/source_replay.hpp"
namespace simulation
{
enum class PlaybackStatus : U32 { Idle, LoadingNetwork, Buffering, Seeking, Ready, Finished, Failed };
struct PlaybackSettings
{
    F64 queue_spacing_m = 0; // Zero resolves to 7.5 metres.
    std::string server_url = "http://127.0.0.1:8080";
};
// Elapsed frame time advances playback. A seek requests an absolute simulation time.
struct PlaybackInput
{
    std::string scenario;
    F64 delta_seconds = {};
    F64 fetch_period = 0.5;
    F64 seek_time = {};
    B32 playing = {};
    B32 seek = {};
};
struct PlaybackClock
{
    F64 time, start, end, waiting_until, seek_target;
    B32 have_range, have_frame, seeking;
};
struct EventBatch
{
    Allocator allocator;
    Span<SimulationEvent> events;
    U64 cursor = {};
    EventBatch() noexcept;
};
// A worker owns the replay state and the event windows while a seek applies events.
struct SeekTask
{
    std::shared_ptr<const Network> network;
    std::unique_ptr<SnapshotGenerator> generator;
    std::unique_ptr<EventBatch> pending, future;
    F64 spacing = {};
    F64 target = {};
    ReplayError error = {}; // The generator owns the text.
    B32 rebuild = {};
    std::atomic<B32> cancelled;
};
class SimulationClient
{
    Transport transport;
    SimulationMetadata metadata;
    PlaybackSettings settings;
    PlaybackStatus status = {};
    PlaybackClock clock = {};
    async::ThreadPool* pool = {};
    async::AsyncTaskStatus<SeekTask>* seek_task = {};
    std::shared_ptr<const Network> network;
    std::unique_ptr<SnapshotGenerator> generator;
    std::unique_ptr<EventBatch> incoming, pending, future;
    std::string scenario, error;
    U64 generation = {}, scenario_generation = {}, request_id = {};
    F64 covered_until = {}, requested_until = {};
    B32 awaiting_events = {}, have_coverage = {}, rebuild_pending = {};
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
    void _seek_update(Arena* arena, const PlaybackInput& input) noexcept;
    void _replay_reset() noexcept;
    void _replay_fail(Arena* arena, const ReplayError& failure) noexcept;
};
// MATSim clock text: [-]HH:MM:SS with whole seconds. Hours continue past 24.
String8 simulation_time_format(Arena* arena, F64 seconds) noexcept;
// Accepts the MATSim forms [-]S, [-]H:MM, and [-]H:MM:SS. Only seconds can have a fraction.
B32 simulation_time_parse(String8 text, F64* out_seconds) noexcept;

g_internal ReplayError
_simulation_events_apply(SnapshotGenerator* generator, std::unique_ptr<EventBatch>* pending,
                         std::unique_ptr<EventBatch>* future, F64 target, U64* budget) noexcept;
g_internal async::AsyncTaskContinuation<SeekTask>
_simulation_seek_step(async::ThreadInfo info, async::AsyncTaskStatus<SeekTask>* task);
}
