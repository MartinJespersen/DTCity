#pragma once

class SimulatorScenarioDatabase;

struct SimulatorEventWorker
{
    Arena* arena;
    OS_Handle thread;
    OS_Handle mutex;
    OS_Handle work_cv;
    std::atomic<bool> stop;
    bool busy;
    bool pending;
    bool completed;
    simulation::ServerUpdate update;
    U64 request_id;
    U64 generation;
    char database_directory[1024];
    String8 reply;
    SimulatorScenarioDatabase* database;
};

static void
simulator_event_worker_start(SimulatorEventWorker* worker, SimulatorScenarioDatabase* database);
static void
simulator_event_worker_stop(SimulatorEventWorker* worker);

static void
_simulator_event_worker_run(void* ptr);
static int
_simulator_event_worker_cancel(void* ptr);
