#include "diagnostics.hpp"
#include "base/base_inc.hpp"
#include <atomic>
#include "resource_paths.hpp"
#include "third_party/sqlite/sqlite3.h"
#include "third_party/yyjson/yyjson.h"
#include "simulation/protocol.hpp"
#include "scenarios.hpp"
#include "event_snapshot.hpp"
#include "network_snapshot.hpp"
#include "event_worker.hpp"
#include "scenario_database.hpp"

static void
simulator_event_worker_start(SimulatorEventWorker* worker, SimulatorScenarioDatabase* database)
{
    worker->database = database;
    worker->arena = arena_alloc();
    ScratchScope scratch = ScratchScope(&worker->arena, 1);
    String8 directory = simulator_database_directory_get(scratch.arena);
    snprintf(worker->database_directory, sizeof(worker->database_directory), "%s", (char*)directory.str);
    worker->mutex = OS_MutexAlloc();
    worker->work_cv = os_condition_variable_alloc();
    worker->thread = OS_ThreadLaunch(_simulator_event_worker_run, worker, NULL);
}

static void
simulator_event_worker_stop(SimulatorEventWorker* worker)
{
    os_mutex_take(worker->mutex);
    worker->stop.store(true);
    os_condition_variable_signal(worker->work_cv);
    os_mutex_drop(worker->mutex);
    // Joining is restricted to shutdown; frame processing only polls completed work.
    OS_ThreadJoin(worker->thread, max_U64);
    os_condition_variable_release(worker->work_cv);
    OS_MutexRelease(worker->mutex);
    arena_release(worker->arena);
}

static void
_simulator_event_worker_run(void* ptr)
{
    SimulatorEventWorker* worker = (SimulatorEventWorker*)ptr;
    for (;;)
    {
        os_mutex_take(worker->mutex);
        while (!worker->pending && !worker->stop.load())
        {
            os_condition_variable_wait(worker->work_cv, worker->mutex, max_U64);
        }
        bool stop = worker->stop.load();
        worker->pending = false;
        os_mutex_drop(worker->mutex);
        if (stop) break;

        // Resolve the selected database off the frame thread, using only discovered filenames.
        ScratchScope scratch = ScratchScope(&worker->arena, 1);
        String8 directory = str8_c_string(worker->database_directory);
        String8 name = str8((U8*)worker->update.name.data(), worker->update.name.size());
        String8 db_path = simulator_scenario_path_find(scratch.arena, directory, name);
        worker->reply = worker->database->event_reply(worker->arena, db_path, worker->update,
            worker->request_id, _simulator_event_worker_cancel, worker);
        if (!worker->reply.size)
            worker->reply = simulator_error_reply(worker->arena, name, worker->request_id,
                                                  db_path.size ? "database_unavailable" : "unknown_scenario");
        os_mutex_take(worker->mutex);
        worker->completed = true;
        os_mutex_drop(worker->mutex);
    }
}

static int
_simulator_event_worker_cancel(void* ptr)
{
    SimulatorEventWorker* worker = (SimulatorEventWorker*)ptr;
    return worker->stop.load() ? 1 : 0;
}
