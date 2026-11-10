#pragma once

#include <string>
#include "base/base_inc.hpp"
#include "third_party/simdjson/simdjson.h"

namespace simulation
{

enum class SimulationMessageKind : U32
{
    Nop,
    MetadataRequest,
    Stream, // Retired message ID; preserve subsequent wire values.
    ServerUpdate,
    EventStream
};

enum class SimulationFieldType
{
    MsgId,
    Scenarios,
    Stream,
    TimestampStart,
    TimestampEnd
};

struct ServerUpdate
{
    std::string name;
    F64 playback;
    F64 period;
    std::string network_revision;
    bool replay_from_start = false;
};

struct SimulationFieldName
{
    SimulationFieldType type;
    String8 name;
};

// Field names are indexed by the shared enum on every platform.
static const SimulationFieldName simulation_field_names[] = {
    {SimulationFieldType::MsgId, S("msg_id")},
    {SimulationFieldType::Scenarios, S("scenarios")},
    {SimulationFieldType::Stream, S("stream")},
    {SimulationFieldType::TimestampStart, S("timestamp_start")},
    {SimulationFieldType::TimestampEnd, S("timestamp_end")}};
#define SIMULATION_FIELD_NAME(Type) (::simulation::simulation_field_names[(U32)::simulation::SimulationFieldType::Type].name)

enum class SimulationErrorType
{
    Success,
    Json,
    Connection,
    UnknowMsgId
};

struct SimulationError
{
    SimulationErrorType type;
    U64 error_code;

    SimulationError() = default;
    SimulationError(SimulationErrorType type) noexcept;
    SimulationError(SimulationErrorType type, U64 error_code) noexcept;
};

simdjson::error_code
simulation_server_update_from_json(simdjson::ondemand::document& doc, ServerUpdate* out_update, U64* out_request_id);

simdjson::error_code
simulation_prepare_json_doc(Arena* arena, String8 msg, simdjson::ondemand::parser& parser, simdjson::ondemand::document& out_doc);
} // namespace simulation
