#include "base/base_inc.hpp"
#include "async/segment_buffer.hpp"
#include "async/async_heap.hpp"
#include "async/mpmc_queue.hpp"
#include "async/segment_buffer_templates.hpp"
#include "async/async_heap_templates.hpp"
#include "async/mpmc_queue_templates.hpp"

#include "async/async_inc.hpp"

namespace async
{
thread_local U32 t_cur_thread_id = max_U32;
thread_local ThreadPool* t_thread_pool = 0;
}

namespace async
{

static B32
_thread_pool_is_worker_thread(ThreadPool* thread_pool)
{
    return t_thread_pool == thread_pool && t_cur_thread_id != max_U32;
}

static B32
_thread_pool_is_main_thread(ThreadPool* thread_pool)
{
    return t_thread_pool == thread_pool && t_cur_thread_id == max_U32;
}

lib_internal B32
thread_pool_is_main_thread(ThreadPool* thread_pool)
{
    return _thread_pool_is_main_thread(thread_pool);
}

static U64
_thread_pool_next_deadline(ThreadPool* thread_pool)
{
    U64 result = max_U64;

    HeapItem<WorkerItem> heap_item = {};
    if (async::async_min_heap_peek(thread_pool->timer_min_heap, &heap_item))
    {
        result = heap_item.k > 0 ? (U64)heap_item.k : 0;
    }

    return result;
}

static B32
_thread_pool_try_get_work(ThreadPool* thread_pool, WorkerItem* item)
{
    AssertAlways(thread_pool);
    AssertAlways(item);

    if (queue_try_read(thread_pool->mpmc_queue, item))
    {
        return true;
    }

    HeapItem<WorkerItem> heap_item = {};
    U64 now = os_now_microseconds();
    S64 now_s64 = now > (U64)max_S64 ? max_S64 : (S64)now;
    if (async::async_min_heap_pop_ready(thread_pool->timer_min_heap, now_s64, &heap_item))
    {
        *item = heap_item.v;
        return true;
    }

    return false;
}

static void
_thread_pool_worker_task_execute(ThreadInfo thread_info, WorkerItem* item)
{
    Assert(item);
    Assert(item->func);

    WorkerResult result = item->func(thread_info, item->user_data);
    if (result.next_task.func)
    {
        B32 queued = thread_pool_push(thread_info.thread_pool, &result.next_task, result.us_delay);
        AssertAlways(queued);
    }
}

static void
_thread_pool_wake_workers(ThreadPool* thread_pool, B32 wake_all)
{
    os_mutex_scope(thread_pool->work_mutex)
    {
        thread_pool->work_generation.fetch_add(1);
        if (wake_all)
        {
            os_condition_variable_broadcast(thread_pool->work_cv);
        }
        else
        {
            os_condition_variable_signal(thread_pool->work_cv);
        }
    }
}

B32
thread_pool_register_current_thread(ThreadPool* thread_pool)
{
    AssertAlways(thread_pool);

    if (t_thread_pool == thread_pool)
    {
        return true;
    }

    t_thread_pool = thread_pool;
    t_cur_thread_id = max_U32;
    return true;
}

B32
thread_pool_push(ThreadPool* thread_pool, WorkerItem* task, S64 us_delay)
{
    if (thread_pool->thread_count == 0 || thread_pool->kill_switch)
    {
        return false;
    }

    if (!thread_pool_register_current_thread(thread_pool))
    {
        return false;
    }

    thread_pool->pending_task_count.fetch_add(1);

    if (us_delay > 0)
    {
        U64 now = os_now_microseconds();
        S64 now_s64 = now > (U64)max_S64 ? max_S64 : (S64)now;
        S64 cutoff_time = now_s64 + us_delay;
        async::async_min_heap_push(thread_pool->timer_min_heap, *task, cutoff_time);
    }
    else
    {
        queue_push(thread_pool->mpmc_queue, task);
    }

    _thread_pool_wake_workers(thread_pool, false);
    return true;
}

B32
thread_pool_has_pending_work(ThreadPool* thread_pool)
{
    AssertAlways(thread_pool);
    return thread_pool->pending_task_count.load() > 0 || thread_pool->in_flight_count.load() > 0;
}

B32
thread_pool_main_thread_queue_push(ThreadPool* thread_pool, WorkerItem* item)
{
    AssertAlways(thread_pool);
    AssertAlways(item);
    AssertAlways(thread_pool_register_current_thread(thread_pool));
    AssertAlways(_thread_pool_is_worker_thread(thread_pool));

    os_mutex_take(thread_pool->main_thread_queue_mutex);
    for (;;)
    {
        if (thread_pool->kill_switch)
        {
            os_mutex_drop(thread_pool->main_thread_queue_mutex);
            return false;
        }

        if (queue_try_push(thread_pool->main_thread_queue, item))
        {
            os_condition_variable_broadcast(thread_pool->main_thread_queue_cv);
            os_mutex_drop(thread_pool->main_thread_queue_mutex);
            return true;
        }

        os_condition_variable_wait(thread_pool->main_thread_queue_cv, thread_pool->main_thread_queue_mutex, max_U64);
    }
}

static B32
thread_pool_main_thread_queue_try_pull(ThreadPool* thread_pool, WorkerItem* item)
{
    AssertAlways(thread_pool);
    AssertAlways(item);
    AssertAlways(thread_pool_register_current_thread(thread_pool));
    AssertAlways(_thread_pool_is_main_thread(thread_pool));

    os_mutex_take(thread_pool->main_thread_queue_mutex);
    B32 has_item = queue_try_read(thread_pool->main_thread_queue, item);
    if (has_item)
    {
        os_condition_variable_broadcast(thread_pool->main_thread_queue_cv);
    }
    os_mutex_drop(thread_pool->main_thread_queue_mutex);

    return has_item;
}

void
thread_pool_main_thread_queue_drain(ThreadPool* thread_pool)
{
    AssertAlways(thread_pool);
    AssertAlways(thread_pool_register_current_thread(thread_pool));
    AssertAlways(_thread_pool_is_main_thread(thread_pool));

    ThreadInfo thread_info = {};
    thread_info.thread_pool = thread_pool;
    thread_info.thread_id = max_U32;

    WorkerItem item = {};
    while (thread_pool_main_thread_queue_try_pull(thread_pool, &item))
    {
        _thread_pool_worker_task_execute(thread_info, &item);
    }
}

static void
thread_worker(void* data)
{
    ScratchScope scratch = ScratchScope(0, 0);
    ThreadInput* input = (ThreadInput*)data;
    ThreadPool* thread_pool = input->thread_pool;
    U32 thread_id = input->thread_id;
    OS_Handle work_mutex = thread_pool->work_mutex;
    OS_Handle work_cv = thread_pool->work_cv;

    os_set_thread_name(PushStr8F(scratch.arena, "ThreadWorker: %zu", thread_id));
    ThreadInfo thread_info = {};
    t_thread_pool = thread_pool;
    t_cur_thread_id = thread_id;
    thread_info.thread_pool = thread_pool;
    thread_info.thread_id = thread_id;

    for (;;)
    {
        if (thread_pool->kill_switch)
        {
            break;
        }

        U64 work_generation = thread_pool->work_generation.load(std::memory_order_acquire);
        WorkerItem item = {};
        if (_thread_pool_try_get_work(thread_pool, &item))
        {
            thread_pool->in_flight_count.fetch_add(1);
            thread_pool->pending_task_count.fetch_sub(1);
            _thread_pool_worker_task_execute(thread_info, &item);
            thread_pool->in_flight_count.fetch_sub(1);
            continue;
        }

        // Preserve the usual scratch working set between tasks. Return excess
        // memory only when idle, outside the work mutex and all tessellation loops.
        TCTX* thread_context = TCTX_Get();
        for (Arena* scratch_arena : thread_context->arenas)
        {
            arena_trim(scratch_arena, MB(8));
        }
        U64 next_deadline = _thread_pool_next_deadline(thread_pool);
        os_mutex_take(work_mutex);
        if (!thread_pool->kill_switch && work_generation == thread_pool->work_generation.load(std::memory_order_acquire))
        {
            os_condition_variable_wait(work_cv, work_mutex, next_deadline);
        }
        os_mutex_drop(work_mutex);
    }

    t_cur_thread_id = max_U32;
    t_thread_pool = 0;
}

ThreadPool*
thread_pool_create(Arena* arena, U32 thread_count, U32 mpmc_queue_size, U32 main_thread_queue_size)
{
    ThreadPool* thread_info = PushStruct(arena, ThreadPool);
    thread_info->thread_handles = buffer_alloc<OS_Handle>(arena, thread_count);
    thread_info->thread_count = thread_count;
    thread_info->kill_switch = 0;
    thread_info->work_generation.store(0);
    thread_info->in_flight_count.store(0);
    thread_info->pending_task_count.store(0);
    thread_info->timer_min_heap = async::async_heap_alloc<WorkerItem>();
    thread_info->mpmc_queue = queue_alloc<WorkerItem>(arena, mpmc_queue_size);
    thread_info->work_mutex = OS_MutexAlloc();
    thread_info->work_cv = os_condition_variable_alloc();
    thread_info->main_thread_queue = queue_alloc<WorkerItem>(arena, main_thread_queue_size);
    thread_info->main_thread_queue_mutex = OS_MutexAlloc();
    thread_info->main_thread_queue_cv = os_condition_variable_alloc();

    for (U32 i = 0; i < thread_count; i++)
    {
        ThreadInput* input = PushStruct(arena, ThreadInput);
        input->thread_pool = thread_info;
        input->thread_id = i;
        thread_info->thread_handles.data[i] = OS_ThreadLaunch(thread_worker, input, NULL);
    }

    return thread_info;
}

void
thread_pool_destroy(ThreadPool* thread_info)
{
    // Detached task collectors must finish before stopping their worker pool.
    // This drain is shutdown-only; normal frames never wait for task retirement.
    while (thread_info->retired_task_count.load(std::memory_order_acquire))
        thread_pool_main_thread_queue_drain(thread_info);
    thread_info->kill_switch = 1;
    _thread_pool_wake_workers(thread_info, true);
    os_condition_variable_broadcast(thread_info->main_thread_queue_cv);

    for (U32 i = 0; i < thread_info->thread_handles.size; i++)
    {
        AssertAlways(OS_ThreadJoin(thread_info->thread_handles.data[i], max_U64));
    }

    queue_release(thread_info->mpmc_queue);
    queue_release(thread_info->main_thread_queue);
    os_condition_variable_release(thread_info->main_thread_queue_cv);
    OS_MutexRelease(thread_info->main_thread_queue_mutex);
    os_condition_variable_release(thread_info->work_cv);
    OS_MutexRelease(thread_info->work_mutex);
    async::async_heap_release(thread_info->timer_min_heap);
}
} // namespace async
