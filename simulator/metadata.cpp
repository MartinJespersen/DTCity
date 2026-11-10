#include "diagnostics.hpp"
#include "base/base_inc.hpp"
#include "third_party/sqlite/sqlite3.h"
#include "third_party/yyjson/yyjson.h"
#include "simulation/protocol.hpp"
#include "scenarios.hpp"
#include "event_snapshot.hpp"
#include "network_snapshot.hpp"
#include "metadata.hpp"

static String8
simulator_metadata_reply_from_directory(Arena* arena, String8 directory, F64 timestamp_start, F64 timestamp_end)
{
    ScratchScope scratch = ScratchScope(&arena, 1);
    Buffer<SimulatorScenario> scenarios = simulator_scenarios_find(scratch.arena, directory);
    (void)timestamp_start;
    (void)timestamp_end;
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return {};
    defer(yyjson_mut_doc_free(doc));
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_uint(doc, root, "msg_id", (U64)simulation::SimulationMessageKind::MetadataRequest);
    yyjson_mut_val* list = yyjson_mut_obj_add_arr(doc, root, "scenarios");
    for (U64 index = 0; index < scenarios.size; ++index)
    {
        const SimulatorScenario& scenario = scenarios.data[index];
        sqlite3* db = NULL;
        defer(sqlite3_close(db));
        sqlite3_stmt* stmt = NULL;
        defer(sqlite3_finalize(stmt));
        bool available = sqlite3_open_v2((char*)scenario.path.str, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
            sqlite3_prepare_v2(db, "SELECT min(time),max(time) FROM events", -1, &stmt, NULL) == SQLITE_OK &&
            sqlite3_step(stmt) == SQLITE_ROW;
        yyjson_mut_val* item = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_strncpy(doc, item, "name", (char*)scenario.name.str, scenario.name.size);
        yyjson_mut_obj_add_real(doc, item, "timestamp_start", available ? sqlite3_column_double(stmt, 0) : 0);
        yyjson_mut_obj_add_real(doc, item, "timestamp_end", available ? sqlite3_column_double(stmt, 1) : 0);
        if (!available) yyjson_mut_obj_add_str(doc, item, "error", "database_unavailable_or_incompatible");
        yyjson_mut_arr_append(list, item);
    }
    return _simulator_json_write(arena, doc);
}

static String8
simulator_metadata_reply(Arena* arena, String8* scenario_arr, U32 num_scenarios,
                         F64 timestamp_start, F64 timestamp_end)
{
    String8 reply_str = {};
    yyjson_mut_doc* reply_doc = yyjson_mut_doc_new(NULL);
    if (!reply_doc)
    {
        return {};
    }
    defer(yyjson_mut_doc_free(reply_doc));

    yyjson_mut_val* reply_root = yyjson_mut_obj(reply_doc);
    if (!reply_root)
    {
        return {};
    }
    yyjson_mut_doc_set_root(reply_doc, reply_root);
    String8 msg_id_name = SIMULATION_FIELD_NAME(MsgId);
    bool id_added = yyjson_mut_obj_add_uint(reply_doc, reply_root, (const char*)msg_id_name.str,
                                            (U64)simulation::SimulationMessageKind::MetadataRequest);
    if (!id_added)
    {
        return {};
    }
    String8 scenarios_name = SIMULATION_FIELD_NAME(Scenarios);
    yyjson_mut_val* reply_list = yyjson_mut_obj_add_arr(reply_doc, reply_root, (const char*)scenarios_name.str);
    if (!reply_list)
    {
        return {};
    }
    for (U32 i = 0; i < num_scenarios; i++)
    {
        yyjson_mut_val* item = yyjson_mut_obj(reply_doc);
        bool item_added = yyjson_mut_obj_add_strcpy(reply_doc, item, "name", (char*)scenario_arr[i].str) &&
                         yyjson_mut_obj_add_real(reply_doc, item, "timestamp_start", timestamp_start) &&
                         yyjson_mut_obj_add_real(reply_doc, item, "timestamp_end", timestamp_end) &&
                         yyjson_mut_arr_append(reply_list, item);
        if (!item_added)
        {
            return {};
        }
    }

    String8 start_name = SIMULATION_FIELD_NAME(TimestampStart);
    String8 end_name = SIMULATION_FIELD_NAME(TimestampEnd);
    bool start_added = yyjson_mut_obj_add_real(reply_doc, reply_root, (const char*)start_name.str, timestamp_start);
    bool end_added = yyjson_mut_obj_add_real(reply_doc, reply_root, (const char*)end_name.str, timestamp_end);
    if (!start_added || !end_added)
    {
        return {};
    }

    size_t reply_size = 0;
    char* reply = yyjson_mut_write(reply_doc, 0, &reply_size);
    if (!reply)
    {
        return {};
    }
    defer(free(reply));

    reply_str = push_str8_copy(arena, str8((U8*)reply, reply_size));

    return reply_str;
}

