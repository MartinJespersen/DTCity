#pragma once

#include "base/base_inc.hpp"
#include "async/async_http.hpp"
#include "simulation/network.hpp"

namespace simulation
{
struct SimulationNetworkLoadTask
{
    String8 scenario;
    U64 generation;
    std::atomic<B32> cancelled;
    std::shared_ptr<const Network> result;
};

async::AsyncTaskStatus<SimulationNetworkLoadTask>*
simulation_network_download_start(async::ThreadPool* pool, String8 scenario, U64 generation, String8 server_url) noexcept;

g_internal async::AsyncTaskContinuation<SimulationNetworkLoadTask>
_simulation_network_download_begin(async::ThreadInfo info, async::AsyncTaskStatus<SimulationNetworkLoadTask>* task);
g_internal async::AsyncTaskContinuation<SimulationNetworkLoadTask>
_simulation_network_download_step(async::ThreadInfo info, async::AsyncTaskStatus<SimulationNetworkLoadTask>* task);
g_internal async::UserFuncResult<SimulationNetworkLoadTask>
_simulation_network_download_complete(Arena* arena, async::ThreadPool* pool, String8 body, SimulationNetworkLoadTask* task);
}
