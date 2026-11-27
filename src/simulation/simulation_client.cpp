#include "diagnostics.hpp"
#include "async/async_inc.hpp"
#include "simulation/simulation_client.hpp"
#include <cmath>

namespace simulation
{
// A seek worker step applies at most this many events. Between steps it checks for cancellation and lets other tasks run.
static constexpr U64 seek_event_budget = 1 << 16;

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
    this->_replay_reset();
    this->generator.reset();
    this->network.reset();
    this->metadata = {};
    this->clock = {};
    this->scenario.clear();
    this->error.clear();
    this->status = PlaybackStatus::Idle;
    ++this->generation;
    ++this->scenario_generation;
}
SimulationFrame
SimulationClient::update(Arena* arena, const PlaybackInput& input) noexcept
{
    if (input.scenario != this->scenario)
    {
        this->_replay_reset();
        this->generator.reset();
        this->network.reset();
        this->clock = {};
        ++this->generation;
        ++this->scenario_generation;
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
                else
                    this->clock = {.time = selected.timestamp_start, .start = selected.timestamp_start,
                                   .end = selected.timestamp_end, .waiting_until = selected.timestamp_start,
                                   .have_range = true};
                break;
            }
    // A seek task or a pending rebuild owns the replacement of the generator.
    if (this->network && !this->generator && !this->seek_task && !this->rebuild_pending &&
        this->status != PlaybackStatus::Failed)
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
    this->_seek_update(arena, input);
    SimulationFrame frame = this->_advance(arena, input.delta_seconds, input.playing);

    // A seek extends one request through its target. Playback prefetches before coverage runs out.
    // The generator is absent while a seek task owns it, so no request starts during that task.
    F64 needed_time = this->clock.seeking ? this->clock.seek_target : this->clock.time;
    if ((this->generator || this->rebuild_pending) && this->clock.have_range && !this->awaiting_events &&
        !this->future && this->status != PlaybackStatus::Failed && this->status != PlaybackStatus::Finished &&
        (!this->have_coverage || needed_time >= this->covered_until - input.fetch_period * 0.5 ||
         this->status == PlaybackStatus::Buffering))
    {
        ServerUpdate request = {};
        request.name = this->scenario;
        request.playback = this->have_coverage ? this->covered_until : this->clock.start;
        request.period = Max(input.fetch_period, needed_time + input.fetch_period - request.playback);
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
String8
simulation_time_format(Arena* arena, F64 seconds) noexcept
{
    if (!std::isfinite(seconds)) return push_str8f(arena, "undefined");
    F64 magnitude = std::fabs(seconds);
    F64 rest = std::fmod(magnitude, 3600.0);
    return push_str8f(arena, "%s%02lld:%02d:%02d", seconds < 0 ? "-" : "", (long long)(magnitude / 3600.0),
                      (int)(rest / 60.0), (int)std::fmod(rest, 60.0));
}
B32
simulation_time_parse(String8 text, F64* out_seconds) noexcept
{
    while (text.size && char_is_space(text.str[0])) text = str8_skip(text, 1);
    while (text.size && char_is_space(text.str[text.size - 1])) text = str8_chop(text, 1);
    B32 negative = text.size && text.str[0] == '-';
    if (negative) text = str8_skip(text, 1);

    // Split at colons. Each field holds digits and not more than one decimal point.
    F64 fields[3] = {};
    U32 field_count = 0;
    S32 fraction_field = -1;
    U64 field_start = 0;
    for (U64 i = 0; i <= text.size; ++i)
    {
        if (i < text.size && text.str[i] != ':') continue;
        if (field_count == ArrayCount(fields)) return false;
        String8 field = str8(text.str + field_start, i - field_start);
        U64 digit_count = 0;
        for (U64 c = 0; c < field.size; ++c)
        {
            if (char_is_digit(field.str[c], 10)) ++digit_count;
            else if (field.str[c] == '.' && fraction_field < 0) fraction_field = (S32)field_count;
            else return false;
        }
        if (!digit_count) return false;
        fields[field_count++] = f64_from_str8(field);
        field_start = i + 1;
    }

    // Hours and minutes are whole numbers. Minutes and seconds stay below 60.
    if (fraction_field >= 0 && (fraction_field != (S32)field_count - 1 || field_count == 2)) return false;
    if ((field_count > 1 && fields[1] >= 60) || (field_count > 2 && fields[2] >= 60)) return false;
    F64 seconds = field_count == 1 ? fields[0] : fields[0] * 3600 + fields[1] * 60 + fields[2];
    *out_seconds = negative ? -seconds : seconds;
    return true;
}
SimulationFrame
SimulationClient::_advance(Arena* arena, F64 delta_seconds, B32 playing) noexcept
{
    SimulationFrame unavailable = {this->generation, this->clock.time, FrameAvailability::Unavailable, {}};
    if (!this->generator || !this->clock.have_range || this->clock.seeking || this->status == PlaybackStatus::Failed)
        return unavailable;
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
    U64 budget = max_U64;
    ReplayError failure = _simulation_events_apply(this->generator.get(), &this->pending, &this->future, target, &budget);
    if (failure.failed)
    {
        this->_replay_fail(arena, failure);
        return unavailable;
    }
    this->clock.time = target;
    this->clock.have_frame = true;
    this->status = target == this->clock.end ? PlaybackStatus::Finished : PlaybackStatus::Ready;
    return {this->generation, target, FrameAvailability::Ready, this->generator->evaluate(arena, target)};
}
void
SimulationClient::_seek_update(Arena* arena, const PlaybackInput& input) noexcept
{
    prof_scope_marker;

    // Get back the replay state from a completed worker step.
    if (this->seek_task)
        if (auto completed = async::async_task_take_completed(this->seek_task))
        {
            this->seek_task = {};
            SeekTask* task = completed->user_data.get();
            Assert(!this->pending && !this->future);
            this->generator = std::move(task->generator);
            this->pending = std::move(task->pending);
            this->future = std::move(task->future);
            this->rebuild_pending = task->rebuild;
            // A failure that occurred during the step is terminal and keeps its message.
            if (this->status == PlaybackStatus::Failed) return;
            if (completed->error)
            {
                this->error.assign((char*)completed->error_message.str, completed->error_message.size);
                this->status = PlaybackStatus::Failed;
            }
            else if (task->error.failed)
                this->_replay_fail(arena, task->error);
            else
            {
                this->clock.time = task->target;
                if (task->target == this->clock.seek_target)
                {
                    // _advance publishes the target frame without elapsed time.
                    this->clock.seeking = false;
                    this->clock.waiting_until = task->target;
                    this->status = PlaybackStatus::Buffering;
                }
            }
        }

    // Begin a seek. Replay state only moves forward, so an earlier target rebuilds it from the first event.
    // The previous generator stays here until a worker replaces it. Thus the frame thread does not release it.
    if (input.seek && this->network && this->clock.have_range && this->status != PlaybackStatus::Failed &&
        std::isfinite(input.seek_time))
    {
        F64 target = Clamp(this->clock.start, input.seek_time, this->clock.end);
        F64 replay_time = this->seek_task ? this->seek_task->user_data->target : this->clock.time;
        if (target < replay_time)
        {
            this->_replay_reset();
            this->rebuild_pending = true;
            this->clock.time = this->clock.start;
        }
        this->clock.seek_target = target;
        this->clock.seeking = true;
        this->clock.have_frame = false;
        this->status = PlaybackStatus::Seeking;
    }

    // Start a worker step when coverage includes the target, or when both windows are full.
    // A step that cannot reach the target stops before the exclusive coverage boundary.
    if (this->clock.seeking && !this->seek_task && (this->generator || this->rebuild_pending) &&
        !this->awaiting_events && this->have_coverage && this->status != PlaybackStatus::Failed &&
        (this->covered_until > this->clock.seek_target || this->future))
    {
        auto task = std::make_unique<SeekTask>();
        task->network = this->network;
        task->generator = std::move(this->generator);
        task->pending = std::move(this->pending);
        task->future = std::move(this->future);
        task->spacing = this->settings.queue_spacing_m;
        task->target = this->covered_until > this->clock.seek_target
                           ? this->clock.seek_target
                           : std::nextafter(this->covered_until, this->clock.time);
        task->rebuild = this->rebuild_pending;
        this->rebuild_pending = false;
        this->seek_task = async::async_task_run(this->pool, _simulation_seek_step, std::move(task), "Simulation seek");
    }
}
void
SimulationClient::_replay_reset() noexcept
{
    // The pool collector releases the state that a cancelled seek task owns.
    if (this->seek_task)
    {
        this->seek_task->user_data->cancelled.store(true, std::memory_order_relaxed);
        async::async_task_retire(this->seek_task);
        this->seek_task = {};
    }
    this->pending.reset();
    this->future.reset();
    this->have_coverage = this->awaiting_events = this->rebuild_pending = false;
    ++this->request_id;
}
void
SimulationClient::_replay_fail(Arena* arena, const ReplayError& failure) noexcept
{
    ScratchScope scratch = ScratchScope(&arena, 1);
    String8 message = push_str8f(scratch.arena, "Event %lld (%.*s): %.*s", (long long)failure.event_id,
                                 str8_varg(failure.event_type), str8_varg(failure.reason));
    this->error.assign((char*)message.str, message.size);
    this->status = PlaybackStatus::Failed;
}
g_internal ReplayError
_simulation_events_apply(SnapshotGenerator* generator, std::unique_ptr<EventBatch>* pending,
                         std::unique_ptr<EventBatch>* future, F64 target, U64* budget) noexcept
{
    // Apply events through the target in (time,event_id) order. Release each batch when it is empty.
    // The budget can stop between equal-time events. Callers publish only after they reach the target.
    while (*pending)
    {
        EventBatch* batch = pending->get();
        U64 begin = batch->cursor;
        U64 end = begin;
        while (end < batch->events.size && end - begin < *budget &&
               (!std::isfinite(batch->events[end].time) || batch->events[end].time <= target))
            ++end;
        ReplayError failure = {};
        if (end != begin) failure = generator->apply_events({batch->events.data + begin, end - begin});
        if (failure.failed) return failure;
        batch->cursor = end;
        *budget -= end - begin;
        if (end < batch->events.size) break;
        *pending = std::move(*future);
    }
    return {};
}
g_internal async::AsyncTaskContinuation<SeekTask>
_simulation_seek_step(async::ThreadInfo info, async::AsyncTaskStatus<SeekTask>* task)
{
    prof_scope_marker;
    (void)info;
    SeekTask* seek = task->user_data.get();
    if (seek->cancelled.load(std::memory_order_relaxed)) return {};
    // Create the empty generator here. The assignment also releases the previous one on this thread.
    if (seek->rebuild)
    {
        seek->generator = std::make_unique<SnapshotGenerator>(seek->network, seek->spacing);
        seek->rebuild = false;
    }
    U64 budget = seek_event_budget;
    seek->error = _simulation_events_apply(seek->generator.get(), &seek->pending, &seek->future, seek->target, &budget);
    if (seek->error.failed || budget) return {};
    return {.func = _simulation_seek_step};
}
} // namespace simulation
