#include "diagnostics.hpp"
#include "base/base_inc.hpp"
#include "async/async_inc.hpp"
#include "transport.hpp"

using namespace simdjson;
namespace simulation
{

Transport::~Transport()
{
    disconnect();
}

void
Transport::setup(async::ThreadPool* pool, String8 scenario, String8 server_url) noexcept
{
    prof_scope_marker;
    this->_network_load_retire();
    ++this->setup_generation;
    this->selected_scenario.assign((char*)scenario.str, scenario.size);
    this->network_revision.clear();
    this->msg_send_queue.clear();
    this->request_started = false;
    this->history_pending = false;
    this->expected_request_id = 0;
    this->setup_state = scenario.size ? SetupState::Loading : SetupState::None;
    if (!scenario.size) return;
    this->network_load_task = simulation_network_download_start(pool, scenario, this->setup_generation, server_url);
}

SimulationError
Transport::connect(String8 websocket_url)
{
    prof_scope_marker;
    disconnect();

    async::WebsocketConnection ws_task_result = async::async_websocket_start(websocket_url);
    if (ws_task_result.has_error())
    {
        return SimulationError(SimulationErrorType::Connection, ws_task_result.async_result.error_code
                                                                    ? (U64)ws_task_result.async_result.error_code
                                                                    : (U64)ws_task_result.async_result.result);
    }
    connection = std::move(ws_task_result);
    connected = true;
    return {};
}

void
Transport::disconnect()
{
    prof_scope_marker;
    this->_network_load_retire();
    ++this->setup_generation;
    this->setup_state = SetupState::None;
    this->selected_scenario.clear();
    this->network_revision.clear();
    this->request_started = false;
    this->history_pending = false;
    connection = async::WebsocketConnection{};
    connected = false;
    msg_send_queue.clear();
}

void
Transport::server_update_send(const ServerUpdate& update, U64 request_id)
{
    prof_scope_marker;
    ScratchScope scratch = ScratchScope(0, 0);
    if (this->setup_state != SetupState::Ready || update.name != this->selected_scenario) return;
    ServerUpdate request = update;
    request.network_revision = this->network_revision;
    if (!this->request_started || request_id != this->expected_request_id)
    {
        ++this->wire_request_id;
        this->history_pending = !this->request_started || update.replay_from_start;
    }
    if (update.replay_from_start) this->history_pending = true;
    request.replay_from_start = this->history_pending;
    String8 message = simulation_server_update_to_json(scratch.arena, request, this->wire_request_id);
    this->request_started = true;
    expected_request_id = request_id;
    DEBUG_LOG("Simulation request: id=%llu scenario=\"%s\" playback=%.17g period=%.17g",
              request_id, update.name.c_str(), update.playback, update.period);
    _simulation_message_push(&msg_send_queue, message);
}

void
Transport::metadata_request()
{
    prof_scope_marker;
    if (!this->connected)
    {
        return;
    }
    ScratchScope scratch = ScratchScope(0, 0);
    String8 request = push_str8f(scratch.arena, "{\"msg_id\":%u}", (U32)SimulationMessageKind::MetadataRequest);
    _simulation_message_push(&this->msg_send_queue, request);
}

Transport::StreamUpdate
Transport::update(Arena* arena)
{
    prof_scope_marker;
    StreamUpdate update = {};
    if (this->network_load_task)
    {
        if (auto completed = async::async_task_take_completed(this->network_load_task))
        {
            this->network_load_task = {};
            if (completed->user_data->generation == this->setup_generation)
            {
                update.setup_generation = this->setup_generation;
                if (completed->error || !completed->user_data->result)
                {
                    this->setup_state = SetupState::Failed;
                    update.update_type |= UpdateType::SetupFailure;
                    update.error = push_str8_copy(arena,
                        completed->error_message.size ? completed->error_message : S("Network load failed"));
                }
                else
                {
                    this->setup_state = SetupState::Ready;
                    update.network = std::move(completed->user_data->result);
                    this->network_revision.assign(update.network->revision);
                    update.update_type |= UpdateType::Network;
                }
            }
        }
    }
    if (!this->connected) return update;

    SimulationError error = _update(arena, &update);
    if (error.type != SimulationErrorType::Success)
    {
        switch (error.type)
        {
            case SimulationErrorType::Json:
            {
                ERROR_LOG("Simulation JSON error: %s (code %llu)",
                          simdjson::error_message((simdjson::error_code)error.error_code), error.error_code);
                if (!update.error.size) update.error = push_str8_copy(arena, S("WebSocket update failed"));
                update.update_type |= UpdateType::StreamError;
                return update;
            };

            case SimulationErrorType::Connection:
            {
                ERROR_LOG("Connection error code: %llu\n", error.error_code);
                if (!update.error.size) update.error = push_str8_copy(arena, S("WebSocket update failed"));
                update.update_type |= UpdateType::StreamError;
                return update;
            };
            default:
            {
                ERROR_LOG("Unknown simulation layer error\n");
            };
        }
    }

    // Return only the updates received during this poll.
    return update;
}

SimulationError
Transport::_update(Arena* arena, StreamUpdate* out_stream_update)
{
    prof_scope_marker;
    SimulationError simulation_error = {};
    ScratchScope scratch = ScratchScope(&arena, 1);
    String8List msg_list = {};
    String8List send_list = {};
    for (std::string& message : msg_send_queue)
    {
        String8 view = str8((U8*)message.data(), message.size());
        str8_list_push(scratch.arena, &send_list, view);
    }
    // The websocket copies the payloads before returning.
    bool connection_established = connection.try_send_resv(scratch.arena, &send_list, &msg_list);
    msg_send_queue.clear();
    // Failed handshakes discard queued sends. Request discovery after each
    // successful handshake, including reconnects, instead of only at startup.
    if (connection_established) this->metadata_request();
    if (connection.has_error())
    {
        U64 error_code = connection.async_result.error_code ? (U64)connection.async_result.error_code
                                                           : (U64)connection.async_result.result;
        return SimulationError(SimulationErrorType::Connection, error_code);
    }
    if (msg_list.node_count)
    {
        simdjson::ondemand::parser parser;
        simdjson::error_code json_error = {};
        for (String8Node* msg_node = msg_list.first; msg_node; msg_node = msg_node->next)
        {
            String8 msg = msg_node->string;

            simdjson::ondemand::document doc;
            json_error = simulation_prepare_json_doc(scratch.arena, msg, parser, doc);
            if (json_error)
            {
                return SimulationError(SimulationErrorType::Json, json_error);
            }
            U64 msg_id = {};
            ondemand::object object;
            json_error = doc.get_object().get(object);
            if (json_error)
            {
                return SimulationError(SimulationErrorType::Json, json_error);
            }
            String8 msg_id_name = SIMULATION_FIELD_NAME(MsgId);
            auto msg_id_field = object[(const char*)msg_id_name.str];
            json_error = msg_id_field.get_uint64().get(msg_id);
            if (json_error)
            {
                return SimulationError(SimulationErrorType::Json, json_error);
            }

            DEBUG_LOG("Simulation received: message=%llu bytes=%llu", msg_id, msg.size);
            switch ((SimulationMessageKind)msg_id)
            {
                case SimulationMessageKind::MetadataRequest:
                {
                    SimulationMetadata received_metadata = {};
                    json_error = simulation_metadata_from_json(object, &received_metadata);
                    if (json_error)
                    {
                        return SimulationError(SimulationErrorType::Json, json_error);
                    }
                    out_stream_update->update_type |= UpdateType::Metadata;
                    DEBUG_LOG("Simulation metadata: scenarios=%llu", (U64)received_metadata.scenarios.size());
                    out_stream_update->metadata = std::move(received_metadata);
                };
                break;
                case SimulationMessageKind::EventStream:
                {
                    U64 request_id = 0;
                    std::string_view scenario, revision, error_text;
                    json_error = object["request_id"].get_uint64().get(request_id);
                    if (json_error) return SimulationError(SimulationErrorType::Json, json_error);
                    json_error = object["scenario"].get_string().get(scenario);
                    if (json_error) return SimulationError(SimulationErrorType::Json, json_error);
                    if (!this->request_started || this->setup_state != SetupState::Ready ||
                        request_id != this->wire_request_id || scenario != this->selected_scenario) break;
                    json_error = object["error"].get_string().get(error_text);
                    if (!json_error)
                    {
                        out_stream_update->update_type |= UpdateType::StreamError;
                        out_stream_update->error = push_str8_copy(arena, str8((U8*)error_text.data(), error_text.size()));
                        break;
                    }
                    if (json_error != simdjson::NO_SUCH_FIELD)
                        return SimulationError(SimulationErrorType::Json, json_error);
                    json_error = object["network_revision"].get_string().get(revision);
                    if (json_error) return SimulationError(SimulationErrorType::Json, json_error);
                    if (revision != this->network_revision)
                    {
                        out_stream_update->update_type |= UpdateType::StreamError;
                        out_stream_update->error = push_str8_copy(arena, S("Network revision mismatch"));
                        break;
                    }
                    bool replay = false;
                    json_error = object["replay_from_start"].get_bool().get(replay);
                    if (json_error) return SimulationError(SimulationErrorType::Json, json_error);
                    ondemand::array array;
                    json_error = object["stream"].get_array().get(array);
                    if (json_error) return SimulationError(SimulationErrorType::Json, json_error);
                    Buffer<SimulationEvent> incoming = {};
                    json_error = simulation_stream_events_from_json(arena, array, &incoming, &out_stream_update->error);
                    if (json_error) return SimulationError(SimulationErrorType::Json, json_error);
                    if (replay) this->history_pending = false;
                    out_stream_update->events = incoming;
                    out_stream_update->scenario = push_str8_copy(arena, str8((U8*)scenario.data(), scenario.size()));
                    out_stream_update->network_revision = push_str8_copy(arena, str8((U8*)revision.data(), revision.size()));
                    out_stream_update->request_id = this->expected_request_id;
                    out_stream_update->setup_generation = this->setup_generation;
                    out_stream_update->replay_from_start = replay;
                    out_stream_update->update_type |= UpdateType::Events;
                };
                break;
                default:
                {
                    simulation_error = SimulationError(SimulationErrorType::UnknowMsgId);
                };
            }
        }
    }

    return simulation_error;
}

void
Transport::_network_load_retire() noexcept
{
    prof_scope_marker;
    if (this->network_load_task)
    {
        this->network_load_task->user_data->cancelled.store(true, std::memory_order_relaxed);
        async::async_task_retire(this->network_load_task);
        this->network_load_task = {};
    }
}

g_internal void
_simulation_message_push(std::vector<std::string>* queue, String8 message)
{
    prof_scope_marker;
    String8Node part = {};
    String8List parts = {};
    str8_list_push_node_set_string(&parts, &part, message);
    StringJoin join = {};
    _simulation_message_push(queue, &parts, &join);
}

g_internal void
_simulation_message_push(std::vector<std::string>* queue, String8List* parts, StringJoin* join)
{
    prof_scope_marker;
    // Build the joined message once; the queue owns its string independently of the input.
    U64 separator_count = parts->node_count ? parts->node_count - 1 : 0;
    U64 message_size = join->pre.size + parts->total_size + separator_count * join->sep.size + join->post.size;
    std::string message(message_size, '\0');
    U8* cursor = (U8*)message.data();
    MemoryCopy(cursor, join->pre.str, join->pre.size);
    cursor += join->pre.size;
    for (String8Node* part = parts->first; part; part = part->next)
    {
        MemoryCopy(cursor, part->string.str, part->string.size);
        cursor += part->string.size;
        if (part->next)
        {
            MemoryCopy(cursor, join->sep.str, join->sep.size);
            cursor += join->sep.size;
        }
    }
    MemoryCopy(cursor, join->post.str, join->post.size);
    cursor += join->post.size;
    queue->push_back(std::move(message));
}

} // namespace simulation
