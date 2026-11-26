#include "diagnostics.hpp"
#include "base/base_inc.hpp"
#include "third_party/sqlite/sqlite3.h"
#include "third_party/yyjson/yyjson.h"
#include "simulation/protocol.hpp"
#include "network_snapshot.hpp"
#include "event_snapshot.hpp"
#include <cmath>

static String8
simulator_event_window_reply(Arena* arena, sqlite3* db, const simulation::ServerUpdate& update, U64 request_id,
                            String8 revision)
{
    String8 scenario = str8((U8*)update.name.data(), update.name.size());
    if (!db) return simulator_error_reply(arena, scenario, request_id, "unknown_scenario");
    if (!std::isfinite(update.playback) || !std::isfinite(update.period) || update.period <= 0 ||
        !std::isfinite(update.playback + update.period))
        return simulator_error_reply(arena, scenario, request_id, "invalid_window");
    // The scenario owner supplies the validated revision for this read transaction.
    if (!revision.size) return simulator_error_reply(arena, scenario, request_id, "invalid_network");
    if (update.network_revision != std::string_view((char*)revision.str, revision.size))
        return simulator_error_reply(arena, scenario, request_id, "network_revision_mismatch");
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return {};
    defer(yyjson_mut_doc_free(doc));
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_uint(doc, root, "msg_id", (U64)simulation::SimulationMessageKind::EventStream);
    yyjson_mut_obj_add_uint(doc, root, "request_id", request_id);
    yyjson_mut_obj_add_strncpy(doc, root, "scenario", (char*)scenario.str, scenario.size);
    yyjson_mut_obj_add_strcpy(doc, root, "network_revision", (char*)revision.str);
    yyjson_mut_obj_add_bool(doc, root, "replay_from_start", update.replay_from_start);
    yyjson_mut_val* events = yyjson_mut_obj_add_arr(doc, root, "stream");
    if (!events) return {};

    // All types remain in source order. History requests include the complete
    // prefix, never a latest-row-per-agent reduction of person/vehicle state.
    sqlite3_stmt* speed_column = NULL;
    bool has_speed = sqlite3_prepare_v2(db, "SELECT freespeed FROM links LIMIT 0", -1, &speed_column, NULL) == SQLITE_OK;
    sqlite3_finalize(speed_column);
    // Keep history separate so SQLite can seek directly to the lower window bound.
    String8 sql = push_str8f(arena,
        "SELECT e.event_id,e.time,e.event_type,e.vehicle_id,e.person_id,e.link_id,e.relative_position,%s "
        "FROM events e %s WHERE %s ORDER BY e.time,e.event_id",
        has_speed ? "l.freespeed" : "NULL",
        has_speed ? "LEFT JOIN links l ON l.id=e.link_id" : "",
        update.replay_from_start ? "e.time<?2" : "e.time>=?1 AND e.time<?2");
    sqlite3_stmt* stmt = NULL;
    int result = sqlite3_prepare_v2(db, (char*)sql.str, -1, &stmt, NULL);
    defer(sqlite3_finalize(stmt));
    if (result != SQLITE_OK) return simulator_error_reply(arena, scenario, request_id, "invalid_events");
    sqlite3_bind_double(stmt, 1, update.playback);
    sqlite3_bind_double(stmt, 2, update.playback + update.period);
    while ((result = sqlite3_step(stmt)) == SQLITE_ROW)
    {
        if (!_simulator_event_append(doc, events, stmt))
        {
            const char* type = (const char*)sqlite3_column_text(stmt, 2);
            String8 reason = push_str8f(arena, "Event %lld (%s): invalid source event fields or movement values",
                sqlite3_column_int64(stmt, 0), type ? type : "missing type");
            return simulator_error_reply(arena, scenario, request_id, (char*)reason.str);
        }
    }
    if (result != SQLITE_DONE) return simulator_error_reply(arena, scenario, request_id, "event_query_failed");
    return _simulator_json_write(arena, doc);
}

static bool
_simulator_event_append(yyjson_mut_doc* doc, yyjson_mut_val* snapshot_array, sqlite3_stmt* stmt)
{
    F64 time = 0;
    if (!_simulator_number(stmt, 1, &time)) return false;
    const char* type = (const char*)sqlite3_column_text(stmt, 2);
    if (!type || !*type) return false;
    yyjson_mut_val* event = yyjson_mut_obj(doc);
    bool added = yyjson_mut_obj_add_sint(doc, event, "event_id", sqlite3_column_int64(stmt, 0)) &&
                 yyjson_mut_obj_add_real(doc, event, "time", time) &&
                 yyjson_mut_obj_add_strcpy(doc, event, "event_type", type);
    const char* names[] = {"vehicle_id", "person_id", "link_id"};
    for (U32 i = 0; added && i < ArrayCount(names); ++i)
    {
        const char* value = (const char*)sqlite3_column_text(stmt, 3 + i);
        added = value ? yyjson_mut_obj_add_strcpy(doc, event, names[i], value) :
                        yyjson_mut_obj_add_null(doc, event, names[i]);
    }
    const char* numbers[] = {"relative_position", "freeflow_speed"};
    for (U32 i = 0; added && i < ArrayCount(numbers); ++i)
    {
        int column = 6 + i;
        bool missing = sqlite3_column_type(stmt, column) == SQLITE_NULL;
        if (missing)
        {
            added = yyjson_mut_obj_add_null(doc, event, numbers[i]);
        }
        else
        {
            F64 value = 0;
            if (!_simulator_number(stmt, column, &value) || value < 0 || (i == 0 && value > 1)) return false;
            added = yyjson_mut_obj_add_real(doc, event, numbers[i], value);
        }
    }
    return added && yyjson_mut_arr_append(snapshot_array, event);
}
