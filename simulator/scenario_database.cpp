#include "base/base_inc.hpp"
#include "os_core/os_core_inc.hpp"
#include "third_party/sqlite/sqlite3.h"
#include "third_party/yyjson/yyjson.h"
#include "simulation/protocol.hpp"
#include "event_snapshot.hpp"
#include "scenario_database.hpp"

void SimulatorScenarioDatabase::initialize() noexcept
{
    this->mutex = OS_MutexAlloc();
}

void SimulatorScenarioDatabase::shutdown() noexcept
{
    // All HTTP and event workers have stopped before shutdown.
    sqlite3_close(this->db);
    this->db = NULL;
    OS_MutexRelease(this->mutex);
    this->mutex = {};
    this->revision[0] = 0;
    this->network.reset();
}

void SimulatorScenarioDatabase::invalidate() noexcept
{
    this->reload_generation.fetch_add(1, std::memory_order_relaxed);
}

SimulatorNetworkReply SimulatorScenarioDatabase::network_reply(Arena* arena, String8 requested_path, String8 scenario) noexcept
{
    os_mutex_take(this->mutex);
    defer(os_mutex_drop(this->mutex));
    if (!requested_path.size) return simulator_network_error_reply(arena, scenario, "unknown_scenario", 404);
    if (!this->_begin(requested_path)) return simulator_network_error_reply(arena, scenario, "database_unavailable", 503);
    defer(sqlite3_exec(this->db, "ROLLBACK", NULL, NULL, NULL));
    if (this->network && !str8_match(scenario, this->network->scenario, 0)) this->network.reset();
    if (this->network) return {this->network->body, 200, this->network->revision, this->network};
    auto reply = simulator_network_reply(arena, this->db, scenario, str8_c_string(this->revision));
    if (reply.status == 200)
    {
        Assert(reply.revision.size == 16);
        MemoryCopy(this->revision, reply.revision.str, 16);
        this->revision[16] = 0;
        this->network = reply.owner;
    }
    return reply;
}

String8 SimulatorScenarioDatabase::event_reply(Arena* arena, String8 requested_path, const simulation::ServerUpdate& update,
                                              U64 request_id, int (*cancel)(void*), void* cancel_data) noexcept
{
    os_mutex_take(this->mutex);
    defer(os_mutex_drop(this->mutex));
    String8 scenario = str8((U8*)update.name.data(), update.name.size());
    if (!requested_path.size) return simulator_error_reply(arena, scenario, request_id, "unknown_scenario");
    if (!this->_begin(requested_path)) return simulator_error_reply(arena, scenario, request_id, "database_unavailable");
    defer(sqlite3_exec(this->db, "ROLLBACK", NULL, NULL, NULL));
    sqlite3_progress_handler(this->db, 1000, cancel, cancel_data);
    defer(sqlite3_progress_handler(this->db, 0, NULL, NULL));
    if (!this->revision[0])
    {
        String8 computed_revision = simulator_network_revision(arena, this->db);
        if (!computed_revision.size) return simulator_error_reply(arena, scenario, request_id, "invalid_network");
        Assert(computed_revision.size == 16);
        MemoryCopy(this->revision, computed_revision.str, 16);
        this->revision[16] = 0;
    }
    return simulator_event_window_reply(arena, this->db, update, request_id, str8_c_string(this->revision));
}

bool SimulatorScenarioDatabase::_begin(String8 requested_path) noexcept
{
    if (requested_path.size >= sizeof(this->path)) return false;
    OS_Handle file = os_file_open(OS_AccessFlag_Read | OS_AccessFlag_ShareRead | OS_AccessFlag_ShareWrite, requested_path);
    defer(os_file_close(file));
    OS_FileID current_id = os_id_from_file(file);
    U64 generation = this->reload_generation.load(std::memory_order_relaxed);
    if (!this->db || !str8_match(requested_path, str8_c_string(this->path), 0) ||
        os_file_id_compare(current_id, this->file_id) != 0 || generation != this->loaded_generation)
    {
        sqlite3_close(this->db);
        this->db = NULL;
        this->revision[0] = 0;
        this->network.reset();
        MemoryCopy(this->path, requested_path.str, requested_path.size);
        this->path[requested_path.size] = 0;
        if (sqlite3_open_v2(this->path, &this->db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK)
        {
            sqlite3_close(this->db);
            this->db = NULL;
            return false;
        }
        this->file_id = current_id;
        this->loaded_generation = generation;
    }
    if (sqlite3_exec(this->db, "BEGIN", NULL, NULL, NULL) != SQLITE_OK) return false;
    bool begun = false;
    defer(if (!begun) sqlite3_exec(this->db, "ROLLBACK", NULL, NULL, NULL));
    // This pragma opens the read snapshot and detects commits through other
    // connections, including WAL writes. Compare only on this retained connection.
    sqlite3_stmt* stmt = NULL;
    int result = sqlite3_prepare_v2(this->db, "PRAGMA data_version", -1, &stmt, NULL);
    defer(sqlite3_finalize(stmt));
    if (result != SQLITE_OK || sqlite3_step(stmt) != SQLITE_ROW) return false;
    U64 version = (U64)sqlite3_column_int64(stmt, 0);
    if (version != this->data_version)
    {
        this->revision[0] = 0;
        this->network.reset();
    }
    this->data_version = version;
    begun = true;
    return true;
}
