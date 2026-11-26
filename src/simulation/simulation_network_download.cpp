#include "diagnostics.hpp"
#include "base/base_inc.hpp"
#include "async/async_inc.hpp"
#include "simulation_network_download.hpp"

namespace simulation
{
async::AsyncTaskStatus<SimulationNetworkLoadTask>*
simulation_network_download_start(async::ThreadPool* pool, String8 scenario, U64 generation, String8 server_url) noexcept
{
    prof_scope_marker;
    Allocator allocator = Allocator::create();
    auto data = std::make_unique<SimulationNetworkLoadTask>();
    data->scenario = push_str8_copy(allocator.arena, scenario);
    data->generation = generation;
    auto* task = async::_async_task_status_create(std::move(allocator), pool, S("Simulation network load"), std::move(data));
    // Encode a scenario as one URL path component. Percent signs are encoded too.
    String8 name = task->user_data->scenario;
    U8* encoded = PushArray(task->allocator.arena, U8, name.size * 3 + 1);
    U64 size = 0;
    const char hex[] = "0123456789ABCDEF";
    for (U64 i = 0; i < name.size; ++i)
    {
        U8 c = name.str[i];
        bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                     (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (plain) encoded[size++] = c;
        else { encoded[size++] = '%'; encoded[size++] = hex[c >> 4]; encoded[size++] = hex[c & 15]; }
    }
    String8 url = push_str8f(task->allocator.arena, "%.*s/scenarios/%.*s/network", str8_varg(server_url),
                            (int)size, encoded);
    auto* http = task->allocator.make<async::AsyncHttpTaskState<SimulationNetworkLoadTask>>();
    http->first_http_info = http->next_http_info = async::http_info_create_get(task->allocator.arena, url);
    task->http_ext = http;
    return async::async_task_run(task, pool, _simulation_network_download_begin, 0);
}

g_internal async::AsyncTaskContinuation<SimulationNetworkLoadTask>
_simulation_network_download_begin(async::ThreadInfo info, async::AsyncTaskStatus<SimulationNetworkLoadTask>* task)
{
    prof_scope_marker;
    auto* http = task->http_ext;
    task->ext_type = async::ExtensionType::Http;
    http->curl_ctx = async::_curl_ctx_create(task->allocator.arena);
    http->thread_pool = info.thread_pool;
    http->first_func = http->next_func = _simulation_network_download_complete;
    http->timeout_us = 120'000'000;
    http->task_start_us = os_now_microseconds();
    if (task->http_reconfigure(http->first_http_info)) return {};
    return {.func = _simulation_network_download_step};
}

g_internal async::AsyncTaskContinuation<SimulationNetworkLoadTask>
_simulation_network_download_step(async::ThreadInfo info, async::AsyncTaskStatus<SimulationNetworkLoadTask>* task)
{
    prof_scope_marker;
    if (task->user_data->cancelled.load(std::memory_order_relaxed)) return {};
    auto next = async::_http_main(info, task);
    if (next.func) next.func = _simulation_network_download_step;
    return next;
}

g_internal async::UserFuncResult<SimulationNetworkLoadTask>
_simulation_network_download_complete(Arena* arena, async::ThreadPool* pool, String8 body, SimulationNetworkLoadTask* task)
{
    prof_scope_marker;
    (void)pool;
    if (task->cancelled.load(std::memory_order_relaxed))
        return async::UserFuncResult<SimulationNetworkLoadTask>::success();
    // The HTTP worker verifies the binary snapshot and builds a private network.
    // Publish it only after envelope and topology validation both succeed.
    auto result = std::make_shared<Network>();
    std::string error;
    if (!result->load(body, error, {(char*)task->scenario.str, task->scenario.size}))
        return async::UserFuncResult<SimulationNetworkLoadTask>::failure(arena, "%s", error.c_str());
    if (task->cancelled.load(std::memory_order_relaxed))
        return async::UserFuncResult<SimulationNetworkLoadTask>::success();
    task->result = std::move(result);
    return async::UserFuncResult<SimulationNetworkLoadTask>::success();
}
}
