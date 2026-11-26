#include "diagnostics.hpp"
#include "async/async_inc.hpp"
#include "simulation/simulation_client.hpp"
#include <cmath>

namespace simulation
{
EventBatch::EventBatch() noexcept : allocator(Allocator::create())
{
}
SimulationClient::SimulationClient() noexcept : incoming(std::make_unique<EventBatch>())
{
}
SimulationClient::~SimulationClient() noexcept
{
    this->stop();
}
SimulationError
SimulationClient::start(async::ThreadPool* pool, const PlaybackSettings& settings) noexcept
{
    this->stop();
    this->pool = pool;
    this->settings = settings;
    while (this->settings.server_url.size() > 8 && this->settings.server_url.back() == '/')
        this->settings.server_url.pop_back();
    if (this->settings.queue_spacing_m == 0) this->settings.queue_spacing_m = 7.5;
    if (!std::isfinite(this->settings.queue_spacing_m) || this->settings.queue_spacing_m <= 0)
    {
        this->error = "Queue spacing must be finite and positive";
        this->status = PlaybackStatus::Failed;
        return SimulationError(SimulationErrorType::Json);
    }
    std::string websocket_url = this->settings.server_url;
    if (websocket_url.starts_with("https://")) websocket_url.replace(0, 8, "wss://");
    else if (websocket_url.starts_with("http://")) websocket_url.replace(0, 7, "ws://");
    while (!websocket_url.empty() && websocket_url.back() == '/')
        websocket_url.pop_back();
    websocket_url += "/ws";
    auto result = this->transport.connect(str8((U8*)websocket_url.data(), websocket_url.size()));
    if (result.type != SimulationErrorType::Success)
    {
        this->error = "Could not connect to the simulation server";
        this->status = PlaybackStatus::Failed;
    }
    return result;
}
void
SimulationClient::stop() noexcept
{
    this->transport.disconnect();
    this->generator.reset();
    this->network.reset();
    this->pending.reset();
    this->future.reset();
    this->metadata = {};
    this->clock = {};
    this->scenario.clear();
    this->error.clear();
    this->awaiting_events = this->have_coverage = false;
    this->status = PlaybackStatus::Idle;
    ++this->generation;
    ++this->scenario_generation;
}
SimulationFrame
SimulationClient::update(Arena* arena, const PlaybackInput& input) noexcept
{
    if (input.scenario != this->scenario)
    {
        this->generator.reset();
        this->network.reset();
        this->pending.reset();
        this->future.reset();
        this->clock = {};
        this->have_coverage = this->awaiting_events = false;
        ++this->generation;
        ++this->scenario_generation;
        ++this->request_id;
        this->error.clear();
        this->scenario = input.scenario;
        this->transport.setup(this->pool, str8((U8*)this->scenario.data(), this->scenario.size()),
                              str8((U8*)this->settings.server_url.data(), this->settings.server_url.size()));
        this->status = this->scenario.empty() ? PlaybackStatus::Idle : PlaybackStatus::LoadingNetwork;
    }
    if (this->status != PlaybackStatus::Failed &&
        (!std::isfinite(input.delta_seconds) || input.delta_seconds < 0 ||
         !std::isfinite(input.fetch_period) || input.fetch_period <= 0))
    {
        this->error = "Frame duration must be finite and nonnegative; fetch period must be finite and positive";
        this->status = PlaybackStatus::Failed;
    }

    // Transport publishes only fully built networks for the current setup generation.
    auto received = this->transport.update(this->incoming->allocator.arena);
    if (has_flag(received.update_type, Transport::UpdateType::Metadata)) this->metadata = std::move(received.metadata);
    if (this->status != PlaybackStatus::Failed &&
        (has_flag(received.update_type, Transport::UpdateType::SetupFailure) ||
         has_flag(received.update_type, Transport::UpdateType::StreamError)))
    {
        this->error.assign((char*)received.error.str, received.error.size);
        this->status = PlaybackStatus::Failed;
        this->awaiting_events = false;
    }
    if (received.network && !this->scenario.empty() && this->status != PlaybackStatus::Failed)
        this->network = std::move(received.network);
    if (!this->clock.have_range && !this->scenario.empty() && this->status != PlaybackStatus::Failed)
        for (const Scenario& selected : this->metadata.scenarios)
            if (selected.name == this->scenario)
            {
                if (!selected.error.empty() || !std::isfinite(selected.timestamp_start) ||
                    !std::isfinite(selected.timestamp_end) || selected.timestamp_end < selected.timestamp_start)
                {
                    this->error = selected.error.empty() ? "Invalid scenario time range" : selected.error;
                    this->status = PlaybackStatus::Failed;
                }
                else this->clock = {selected.timestamp_start, selected.timestamp_start, selected.timestamp_end, selected.timestamp_start, true, false};
                break;
            }
    if (this->network && !this->generator && this->status != PlaybackStatus::Failed)
    {
        this->generator = std::make_unique<SnapshotGenerator>(this->network, this->settings.queue_spacing_m);
        this->status = PlaybackStatus::Buffering;
    }

    // Two owned windows allow prefetch while the current window still has future
    // events. Accept only the outstanding request; coverage includes empty replies.
    if (has_flag(received.update_type, Transport::UpdateType::Events) &&
        received.request_id == this->request_id && this->awaiting_events && this->status != PlaybackStatus::Failed)
    {
        this->awaiting_events = false;
        this->incoming->events = received.events;
        this->incoming->cursor = 0;
        if (!this->pending || this->pending->cursor == this->pending->events.size)
            this->pending = std::move(this->incoming);
        else
        {
            Assert(!this->future);
            this->future = std::move(this->incoming);
        }
        this->covered_until = this->requested_until;
        this->have_coverage = true;
        this->incoming = std::make_unique<EventBatch>();
    }
    arena_clear(this->incoming->allocator.arena);
    SimulationFrame frame = this->_advance(arena, input.delta_seconds, input.playing);
    if (this->generator && this->clock.have_range && !this->awaiting_events && !this->future &&
        this->status != PlaybackStatus::Failed && this->status != PlaybackStatus::Finished &&
        (!this->have_coverage || this->clock.time >= this->covered_until - input.fetch_period * 0.5 ||
         this->status == PlaybackStatus::Buffering))
    {
        ServerUpdate request = {};
        request.name = this->scenario;
        request.playback = this->have_coverage ? this->covered_until : this->clock.start;
        request.period = input.fetch_period;
        request.replay_from_start = !this->have_coverage;
        this->requested_until = request.playback + request.period;
        if (!std::isfinite(this->requested_until) || this->requested_until <= request.playback)
        {
            this->error = "Fetch period cannot advance the event window";
            this->status = PlaybackStatus::Failed;
        }
        else
        {
            this->transport.server_update_send(request, ++this->request_id);
            this->awaiting_events = true;
        }
    }
    // Selecting None clears the prior scene. Buffering/failure preserves it.
    if (this->scenario.empty() && this->status == PlaybackStatus::Idle)
        frame = {this->generation, 0, FrameAvailability::Ready, {}};
    return frame;
}
const SimulationMetadata&
SimulationClient::get_metadata() const noexcept
{
    return this->metadata;
}
const std::string&
SimulationClient::get_error() const noexcept
{
    return this->error;
}
PlaybackStatus
SimulationClient::get_status() const noexcept
{
    return this->status;
}
NetworkGeometrySnapshot
SimulationClient::network_geometry() const noexcept
{
    NetworkGeometrySnapshot result = {};
    result.view.generation = this->scenario_generation;
    result.owner = this->network;
    if (result.owner)
    {
        result.view.node_positions = {this->network->geometry_positions.data, this->network->geometry_positions.size};
        result.view.links = {this->network->geometry_links.data, this->network->geometry_links.size};
    }
    return result;
}
LinkOccupancyFrame
SimulationClient::link_occupancy(Arena* arena) const noexcept
{
    prof_scope_marker;

    LinkOccupancyFrame frame = {this->scenario_generation, this->clock.time, FrameAvailability::Unavailable, {}};
    if (!this->generator || !this->network ||
        (this->status != PlaybackStatus::Ready && this->status != PlaybackStatus::Finished)) return frame;
    ScratchScope scratch = ScratchScope(&arena, 1);
    Span<U32> counts = span_alloc<U32>(scratch.arena, this->network->links.size());
    for (U32 index : this->generator->get_state().active)
    {
        const SourceVehicle& vehicle = this->generator->get_state().vehicles[index];
        if (vehicle.positioned && vehicle.link) ++counts[vehicle.link - 1];
    }
    U64 size = 0;
    for (U64 i = 0; i < counts.size; ++i)
        if (counts[i]) ++size;
    Span<LinkOccupancy> result = span_alloc<LinkOccupancy>(arena, size);
    U64 output = 0;
    for (U64 i = 0; i < counts.size; ++i)
    {
        if (counts[i]) result[output++] = {(U32)i, counts[i]};
    }
    frame.availability = FrameAvailability::Ready;
    frame.links = {result.data, result.size};
    return frame;
}
SimulationFrame
SimulationClient::_advance(Arena* arena, F64 delta_seconds, B32 playing) noexcept
{
    SimulationFrame unavailable = {this->generation, this->clock.time, FrameAvailability::Unavailable, {}};
    if (!this->generator || !this->clock.have_range || this->status == PlaybackStatus::Failed) return unavailable;
    F64 target = this->clock.time;
    if (playing && this->clock.have_frame && this->status == PlaybackStatus::Ready)
        target = Min(this->clock.end, target + delta_seconds);
    // With both windows occupied, waiting for a third would deadlock prefetch.
    // Drain the covered prefix after a long frame, stopping before the exclusive
    // boundary so all events at that timestamp still arrive before publication.
    if (this->future && this->clock.time < this->covered_until && target >= this->covered_until)
        target = std::nextafter(this->covered_until, this->clock.time);
    F64 required_time = this->status == PlaybackStatus::Buffering ? Max(target, this->clock.waiting_until) : target;
    if (!this->have_coverage || required_time >= this->covered_until)
    {
        this->clock.waiting_until = this->have_coverage ? this->covered_until : target;
        this->status = PlaybackStatus::Buffering;
        return unavailable;
    }
    // All equal-time events are applied before publication, even across windows.
    // A failure is terminal: neither poses, time, nor occupancy expose partial state.
    while (this->pending)
    {
        U64 begin = this->pending->cursor;
        U64 end = begin;
        while (end < this->pending->events.size &&
               (!std::isfinite(this->pending->events[end].time) || this->pending->events[end].time <= target))
            ++end;
        ReplayError failure = {};
        if (end != begin) failure = this->generator->apply_events({this->pending->events.data + begin, end - begin});
        if (failure.failed)
        {
            ScratchScope scratch = ScratchScope(&arena, 1);
            String8 message = push_str8f(scratch.arena, "Event %lld (%.*s): %.*s", failure.event_id,
                                         (int)failure.event_type.size, failure.event_type.str, (int)failure.reason.size, failure.reason.str);
            this->error.assign((char*)message.str, message.size);
            this->status = PlaybackStatus::Failed;
            return unavailable;
        }
        this->pending->cursor = end;
        if (end < this->pending->events.size) break;
        this->pending = std::move(this->future);
    }
    this->clock.time = target;
    this->clock.have_frame = true;
    this->status = target == this->clock.end ? PlaybackStatus::Finished : PlaybackStatus::Ready;
    return {this->generation, target, FrameAvailability::Ready, this->generator->evaluate(arena, target)};
}
} // namespace simulation
