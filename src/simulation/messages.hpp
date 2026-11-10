#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <glm/glm.hpp>
#include "protocol.hpp"
#include "third_party/simdjson/simdjson.h"

// Propagate the first parsing error from functions returning simdjson::error_code.
#define JSON_TRY(expression)                             \
    do                                                   \
    {                                                    \
        simdjson::error_code json_error_ = (expression); \
        if (json_error_)                                 \
        {                                                \
            return json_error_;                          \
        }                                                \
    } while (0)

namespace simulation
{

enum class AgentType : S32
{
    Car,
    Bicycle,
    Count
};

struct Scenario
{
    std::string name;
    F64 timestamp_start;
    F64 timestamp_end;
    std::string error;
};

struct SimulationMetadata
{
    std::vector<Scenario> scenarios;
};

// Transport data only. Optional fields retain presence independently of zero.
struct SimulationEvent
{
    S64 event_id;
    F64 time;
    String8 event_type;
    String8 vehicle_id;
    String8 person_id;
    String8 link_id;
    F64 relative_position;
    F64 freeflow_speed;
    B32 has_vehicle_id;
    B32 has_person_id;
    B32 has_link_id;
    B32 has_relative_position;
    B32 has_freeflow_speed;
};

simdjson::error_code
simulation_stream_events_from_json(Arena* arena, simdjson::ondemand::array& array, Buffer<SimulationEvent>* out,
                                   String8* out_error = {});

// Metadata owns its scenario names. Output is replaced only on success.
simdjson::error_code
simulation_metadata_from_json(simdjson::ondemand::object& object, SimulationMetadata* out);

String8
simulation_server_update_to_json(Arena* arena, const ServerUpdate& update, U64 request_id = 0);

} // namespace simulation
