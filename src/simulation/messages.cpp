#include "diagnostics.hpp"
#include "base/base_inc.hpp"
#include <cmath>
#include "simulation/protocol.hpp"
#include "simulation/messages.hpp"

namespace simulation
{

simdjson::error_code
simulation_metadata_from_json(simdjson::ondemand::object& object, SimulationMetadata* out)
{
    prof_scope_marker;
    SimulationMetadata metadata = {};
    simdjson::ondemand::array scenarios;
    String8 scenarios_name = SIMULATION_FIELD_NAME(Scenarios);
    JSON_TRY(object[(const char*)scenarios_name.str].get_array().get(scenarios));
    U64 count = 0;
    JSON_TRY(scenarios.count_elements().get(count));
    metadata.scenarios.reserve(count);
    for (auto scenario : scenarios)
    {
        simdjson::ondemand::object entry;
        JSON_TRY(scenario.get_object().get(entry));
        std::string_view name;
        JSON_TRY(entry["name"].get_string().get(name));
        Scenario parsed = {};
        parsed.name.assign(name);
        JSON_TRY(entry["timestamp_start"].get_double().get(parsed.timestamp_start));
        JSON_TRY(entry["timestamp_end"].get_double().get(parsed.timestamp_end));
        std::string_view error_text;
        auto error = entry["error"].get_string().get(error_text);
        if (error && error != simdjson::NO_SUCH_FIELD) return error;
        if (!error) parsed.error.assign(error_text);
        metadata.scenarios.push_back(std::move(parsed));
    }

    *out = std::move(metadata);
    return simdjson::SUCCESS;
}

String8
simulation_server_update_to_json(Arena* arena, const ServerUpdate& update, U64 request_id)
{
    prof_scope_marker;
    // JSON strings escape quotes, backslashes, and every control byte.
    U64 name_capacity = update.name.size() * 6;
    U8* escaped_data = PushArray(arena, U8, name_capacity + 1);
    U64 escaped_size = 0;
    const char hex_digits[] = "0123456789abcdef";
    for (U8 byte : update.name)
    {
        if (byte < 0x20)
        {
            escaped_data[escaped_size++] = '\\';
            escaped_data[escaped_size++] = 'u';
            escaped_data[escaped_size++] = '0';
            escaped_data[escaped_size++] = '0';
            escaped_data[escaped_size++] = hex_digits[byte >> 4];
            escaped_data[escaped_size++] = hex_digits[byte & 0xf];
        }
        else
        {
            if (byte == '"' || byte == '\\')
            {
                escaped_data[escaped_size++] = '\\';
            }
            escaped_data[escaped_size++] = byte;
        }
    }
    String8 escaped_name = str8(escaped_data, escaped_size);
    String8 msg_id_name = SIMULATION_FIELD_NAME(MsgId);
    for (char c : update.network_revision)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return {};
    String8 message = push_str8f(arena, "{\"%.*s\":%u,\"name\":\"%.*s\",\"playback\":%.17g,\"period\":%.17g,"
                                "\"request_id\":%llu,\"network_revision\":\"%s\",\"replay_from_start\":%s}",
                                str8_varg(msg_id_name), (U32)SimulationMessageKind::ServerUpdate,
                                str8_varg(escaped_name), update.playback, update.period, request_id,
                                update.network_revision.c_str(), update.replay_from_start ? "true" : "false");
    return message;
}

simdjson::error_code
simulation_stream_events_from_json(Arena* arena, simdjson::ondemand::array& array, Buffer<SimulationEvent>* out,
                                   String8* out_error)
{
    prof_scope_marker;
    U64 count = 0;
    JSON_TRY(array.count_elements().get(count));
    Buffer<SimulationEvent> events = buffer_alloc<SimulationEvent>(arena, count);
    U64 index = 0;
    for (auto value : array)
    {
        simdjson::ondemand::object object;
        JSON_TRY(value.get_object().get(object));
        SimulationEvent* event = &events[index++];
        bool decoded = false;
        String8 reason = S("Invalid event fields or values");
        defer(if (!decoded && out_error) *out_error = push_str8f(arena,
            "Event %lld (%.*s): %.*s", event->event_id, (int)event->event_type.size,
            event->event_type.str, (int)reason.size, reason.str));
        JSON_TRY(object["event_id"].get_int64().get(event->event_id));
        std::string_view type;
        JSON_TRY(object["event_type"].get_string().get(type));
        event->event_type = push_str8_copy(arena, str8((U8*)type.data(), type.size()));
        JSON_TRY(object["time"].get_double().get(event->time));
        if (type.empty() || !std::isfinite(event->time)) return simdjson::NUMBER_ERROR;
        const char* strings[] = {"vehicle_id", "person_id", "link_id"};
        String8* outputs[] = {&event->vehicle_id, &event->person_id, &event->link_id};
        B32* present[] = {&event->has_vehicle_id, &event->has_person_id, &event->has_link_id};
        for (U32 field = 0; field < ArrayCount(strings); ++field)
        {
            simdjson::ondemand::value entry;
            auto error = object[strings[field]].get(entry);
            if (error == simdjson::NO_SUCH_FIELD) continue;
            if (error) return error;
            bool missing = false;
            JSON_TRY(entry.is_null().get(missing));
            if (missing) continue;
            std::string_view text;
            JSON_TRY(entry.get_string().get(text));
            *outputs[field] = push_str8_copy(arena, str8((U8*)text.data(), text.size()));
            *present[field] = true;
        }
        const char* numbers[] = {"relative_position", "freeflow_speed"};
        F64* number_outputs[] = {&event->relative_position, &event->freeflow_speed};
        B32* number_present[] = {&event->has_relative_position, &event->has_freeflow_speed};
        for (U32 field = 0; field < ArrayCount(numbers); ++field)
        {
            simdjson::ondemand::value entry;
            auto error = object[numbers[field]].get(entry);
            if (error == simdjson::NO_SUCH_FIELD) continue;
            if (error) return error;
            bool missing = false;
            JSON_TRY(entry.is_null().get(missing));
            if (missing) continue;
            reason = field == 0 ? S("Relative position must be finite and within [0,1]")
                                : S("Free-flow speed must be finite and nonnegative");
            F64 number = 0;
            JSON_TRY(entry.get_double().get(number));
            if (!std::isfinite(number) || number < 0 || (field == 0 && number > 1)) return simdjson::NUMBER_ERROR;
            *number_outputs[field] = number;
            *number_present[field] = true;
        }
        reason = S("Events must be ordered by (time,event_id)");
        if (index > 1)
        {
            const SimulationEvent& previous = events[index - 2];
            if (event->time < previous.time || (event->time == previous.time && event->event_id <= previous.event_id))
                return simdjson::NUMBER_ERROR;
        }
        decoded = true;
    }
    *out = events;
    return simdjson::SUCCESS;
}

} // namespace simulation
