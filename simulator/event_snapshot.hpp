#pragma once

namespace simulation
{
struct ServerUpdate;
}

// Streams all source event types in timestamp/source order. Speed is joined
// from links on the server; no geometry or derived network IDs are included.
static String8
simulator_event_window_reply(Arena* arena, sqlite3* db, const simulation::ServerUpdate& update, U64 request_id,
                            String8 revision);

static bool
_simulator_event_append(yyjson_mut_doc* doc, yyjson_mut_val* snapshot_array, sqlite3_stmt* event_stmt);
