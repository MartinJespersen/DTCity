#pragma once

#include <atomic>
#include "network_snapshot.hpp"

namespace simulation { struct ServerUpdate; }

// HTTP setup and event workers share one loaded scenario. The mutex is never
// taken by the frame loop; reload only publishes an invalidation request.
class SimulatorScenarioDatabase
{
    OS_Handle mutex = {};
    sqlite3* db = NULL;
    OS_FileID file_id = {};
    char path[1024] = {};
    char revision[17] = {};
    U64 data_version = 0;
    std::atomic<U64> reload_generation = {};
    U64 loaded_generation = 0;
    std::shared_ptr<const SimulatorNetworkSnapshot> network;

public:
    void initialize() noexcept;
    void shutdown() noexcept;
    void invalidate() noexcept;
    SimulatorNetworkReply network_reply(Arena* arena, String8 requested_path, String8 scenario) noexcept;
    String8 event_reply(Arena* arena, String8 requested_path, const simulation::ServerUpdate& update, U64 request_id,
                       int (*cancel)(void*) = NULL, void* cancel_data = NULL) noexcept;

private:
    bool _begin(String8 requested_path) noexcept;
};
