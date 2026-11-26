#include "diagnostics.hpp"
#include "base/base_inc.hpp"
#include "simulation/protocol.hpp"

namespace simulation
{
using namespace simdjson;

error_code
simulation_server_update_from_json(ondemand::document& doc, ServerUpdate* out_update, U64* out_request_id)
{
    prof_scope_marker;
    ServerUpdate update = {};
    std::string_view name;
    U64 request_id = 0;
    error_code error = doc["name"].get_string().get(name);
    if (error) return error;
    update.name.assign(name.data(), name.size());
    error = doc["playback"].get_double().get(update.playback);
    if (error) return error;
    error = doc["period"].get_double().get(update.period);
    if (error) return error;
    error = doc["request_id"].get_uint64().get(request_id);
    if (error) return error;
    std::string_view revision;
    error = doc["network_revision"].get_string().get(revision);
    if (error != simdjson::NO_SUCH_FIELD && error) return error;
    if (!error) update.network_revision.assign(revision);
    error = doc["replay_from_start"].get_bool().get(update.replay_from_start);
    if (error != simdjson::NO_SUCH_FIELD && error) return error;
    if (update.period < 0) return simdjson::NUMBER_ERROR;
    *out_update = std::move(update);
    *out_request_id = request_id;
    return simdjson::SUCCESS;
}

simdjson::error_code
simulation_prepare_json_doc(Arena* arena, String8 msg, simdjson::ondemand::parser& parser,
                           simdjson::ondemand::document& out_doc)
{
    prof_scope_marker;
    U64 capacity = msg.size + simdjson::SIMDJSON_PADDING;
    U8* json_data = PushArray(arena, U8, capacity);
    MemoryCopy(json_data, msg.str, msg.size);

    simdjson::padded_string_view json((const char*)json_data, msg.size, capacity);

    simdjson::error_code json_error;
    json_error = parser.iterate(json).get(out_doc);

    return json_error;
}
SimulationError::SimulationError(SimulationErrorType type) noexcept : type(type), error_code(0)
{
}

SimulationError::SimulationError(SimulationErrorType type, U64 error_code) noexcept
    : type(type), error_code(error_code)
{
}

} // namespace simulation
