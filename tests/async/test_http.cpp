#include "../test_inc.hpp"
#include "async/thread_pool.cpp"
#include "async/async_http.cpp"
#include "test_http.hpp"
#include "test_task_lifetime.hpp"

TEST_CASE("HTTP setup failure destroys its payload before the task arena")
{
    U32 destroyed = 0;
    U32 arena_destroyed = 0;
    Allocator allocator = Allocator::create();
    allocator.make<ArenaAwareTestObject>(U32{1}, &arena_destroyed);
    auto payload = std::make_unique<TaskPayloadLifetimeProbe>();
    payload->destruction_count = &destroyed;
    payload->allocator_destruction_count = &arena_destroyed;
    async::AsyncHttpTaskStateConfig<TaskPayloadLifetimeProbe> config(nullptr, std::move(payload), 0, 0);
    auto result = async::async_http_task_run(std::move(allocator), nullptr, nullptr, &config, "invalid setup");
    CHECK(result.async_result.has_error());
    CHECK(result.task_state == nullptr);
    CHECK_FALSE(config.user_data);
    CHECK(destroyed == 1);
    CHECK(arena_destroyed == 1);
}

TEST_CASE("HTTP failures stop at their retry budget and preserve the error")
{
    auto task = std::unique_ptr<async::AsyncTaskStatus<U32>>(new async::AsyncTaskStatus<U32>(Allocator::create<async::AsyncTaskStatus<U32>>()));
    Arena* arena = task->allocator.arena;
    task->ext_type = async::ExtensionType::Http;
    auto* http = task->allocator.make<async::AsyncHttpTaskState<U32>>();
    task->http_ext = http;
    http->curl_ctx = async::_curl_ctx_create(arena);
    defer(async::_curl_context_cleanup(http->curl_ctx));
    http->task_start_us = os_now_microseconds();
    http->timeout_us = 60'000'000;
    http->max_http_retries = 2;
    http->max_task_retries = 1;
    task->user_data = std::make_unique<U32>(0);
    U32& callback_calls = *task->user_data;
    http->first_func = _test_http_callback_failure;
    http->next_func = http->first_func;

    String8 file = str8_path_from_str8_list(arena, {os_get_process_info()->binary_path, S("http-retry-test.txt")});
    bool callback_failure = false;
    SUBCASE("curl transfer failure") {}
    SUBCASE("user callback failure")
    {
        callback_failure = true;
        REQUIRE(os_write_data_to_file_path(file, S("payload")));
    }
    defer(if (callback_failure) os_delete_file_at_path(file));
#if OS_WINDOWS
    String8 url = push_str8f(arena, "file:///%.*s", str8_varg(file));
#else
    String8 url = push_str8f(arena, "file://%.*s", str8_varg(file));
#endif
    for (U64 index = 0; index < url.size; ++index)
    {
        if (url.str[index] == '\\') url.str[index] = '/';
    }
    http->first_http_info = async::http_info_create_get(arena, url);
    http->next_http_info = http->first_http_info;
    REQUIRE_FALSE(task->http_reconfigure(http->first_http_info));

    U32 iterations = 0;
    async::AsyncTaskContinuation<U32> next = {};
    do
    {
        next = async::_http_main<U32>({}, task.get());
        ++iterations;
        if (next.func)
        {
            CHECK_FALSE(task->error);
            CHECK(task->error_message.size == 0); // Retriable errors are not terminal task failures.
        }
    } while (next.func && iterations < 16);
    CHECK(next.func == nullptr);
    CHECK(iterations == 6); // Initial attempt plus two retries, then a full-task retry and two more.
    CHECK(task->error);
    CHECK(str8_match(task->error_message,
        str8((U8*)http->error.error_str.data(), http->error.error_str.size()), 0));
    CHECK(http->cur_task_retry_count == 1);
    CHECK(http->cur_http_retry_count == 2);
    if (callback_failure)
    {
        CHECK(callback_calls == 6);
        CHECK(http->error.result == async::AsyncResult::UserFunctionError);
        CHECK(http->error.error_str == "callback failed");
    }
    else
    {
        CHECK(callback_calls == 0);
        CHECK(http->error.result == async::AsyncResult::CurlError);
        CHECK(http->error.error_code == (U32)CURLE_FILE_COULDNT_READ_FILE);
    }
}

TEST_CASE("HTTP setup failures and rejected scheduling release allocator objects")
{
    U32 destroyed = 0;
    async::ThreadPool stopped_pool = {};
    Allocator allocator = Allocator::create();
    allocator.make<ArenaAwareTestObject>(U32{1}, &destroyed);
    auto* info = async::http_info_create_get(allocator.arena, S("http://127.0.0.1/"));
    async::AsyncHttpTaskStateConfig<U32> config(_test_http_callback_failure, std::make_unique<U32>(0), 0, 0);
    bool setup_failure = false;
    SUBCASE("invalid URL")
    {
        setup_failure = true;
        info->http_path = S("://invalid");
    }
    SUBCASE("queue rejected") {}
    auto result = async::async_http_task_run(std::move(allocator), &stopped_pool, info, &config, "not scheduled");
    CHECK_FALSE(config.user_data);
    if (setup_failure)
    {
        CHECK(result.async_result.has_error());
        CHECK(result.task_state == nullptr);
        CHECK(destroyed == 1);
    }
    else
    {
        CHECK_FALSE(result.async_result.has_error());
        CHECK(destroyed == 0);
        auto completed = async::async_task_take_completed(result.task_state);
        REQUIRE(completed);
        CHECK(completed->error);
        CHECK(str8_match(completed->error_message,
            S("Could not schedule task: thread pool is stopped or has no workers"), 0));
        CHECK(*completed->user_data == 0);
        completed.reset();
        CHECK(destroyed == 1);
    }
}

static async::UserFuncResult<U32>
_test_http_callback_failure(Arena* arena, async::ThreadPool*, String8, U32* calls)
{
    ++*calls;
    return async::UserFuncResult<U32>::failure(arena, "callback failed");
}
