#include "../test_inc.hpp"
#include "async/async_task_templates.hpp"
#include "test_task_lifetime.hpp"

TaskPayloadLifetimeProbe::~TaskPayloadLifetimeProbe() noexcept
{
    CHECK(*this->allocator_destruction_count == 0);
    ++*this->destruction_count;
}

TEST_CASE("task payload ownership lasts through completion and can be transferred")
{
    U32 destroyed = 0;
    U32 arena_destroyed = 0;
    auto payload = std::make_unique<TaskPayloadLifetimeProbe>();
    payload->destruction_count = &destroyed;
    payload->allocator_destruction_count = &arena_destroyed;
    auto* task = async::_async_task_status_create<TaskPayloadLifetimeProbe>(
        Allocator::create(), nullptr, S("owned payload"), std::move(payload));
    task->allocator.make<ArenaAwareTestObject>(U32{1}, &arena_destroyed);
    CHECK_FALSE(payload);
    CHECK_FALSE(async::async_task_take_completed(task));
    CHECK(destroyed == 0);
    SUBCASE("successful task") {}
    SUBCASE("failed task") { task->add_error(); }
    SUBCASE("rejected scheduling")
    {
        async::ThreadPool stopped = {};
        async::async_task_run(task, &stopped,
            +[](async::ThreadInfo, async::AsyncTaskStatus<TaskPayloadLifetimeProbe>*)
                -> async::AsyncTaskContinuation<TaskPayloadLifetimeProbe> { return {}; }, 0);
        CHECK(task->error);
    }
    task->done.store(true, std::memory_order_release);
    {
        auto completed = async::async_task_take_completed(task);
        REQUIRE(completed);
        CHECK(destroyed == 0);
        auto moved = std::move(completed);
        REQUIRE(moved->user_data);
    }
    CHECK(destroyed == 1);
    CHECK(arena_destroyed == 1);
}

TEST_CASE("async task result owns allocator objects until consumption")
{
    U32 destruction_count = 0;
    auto* task = async::_async_task_status_create<int>(Allocator::create(), nullptr, S("lifetime"), nullptr);
    task->allocator.make<ArenaAwareTestObject>(U32{7}, &destruction_count);
    task->http_ext = task->allocator.make<async::AsyncHttpTaskState<int>>();
    task->ext_type = async::ExtensionType::Http;
    task->http_ext->error = async::AsyncGenericError(async::AsyncResult::UserFunctionError);
    task->http_ext->error.error_str.assign(256, 'x');
    task->add_error();

    {
        auto pending = async::async_task_take_completed(task);
        CHECK_FALSE(pending);
    }
    CHECK(destruction_count == 0);
    task->done.store(true, std::memory_order_release);
    {
        auto result = async::async_task_take_completed(task);
        REQUIRE(result);
        CHECK_FALSE(async::async_task_take_completed(task));
        CHECK(result->error);
        CHECK(result->http_ext->error.error_str.size() == 256);
        CHECK(result->error_message.size == 256);
        CHECK(result->error_message.str != (U8*)result->http_ext->error.error_str.data());
        auto moved = std::move(result);
        CHECK(result == nullptr);
        CHECK(moved.get() == task);
        CHECK(destruction_count == 0);
    }
    CHECK(destruction_count == 1);
}

TEST_CASE("Task errors own their text after the source and worker are gone")
{
    auto* pending = async::_async_task_status_create<int>(Allocator::create(), nullptr, S("error lifetime"), nullptr);
    {
        Allocator temporary = Allocator::create();
        String8 cause = push_str8_copy(temporary.arena, S("Could not parse cached network"));
        SUBCASE("worker error") { pending->add_error(cause); }
        SUBCASE("typed error without HTTP extension")
        {
            pending->add_error(async::AsyncGenericError(async::AsyncResult::UserFunctionError, cause));
        }
        MemoryZero(cause.str, cause.size);
    }
    pending->add_error(); // A later generic failure must not discard the original cause.
    pending->done.store(true, std::memory_order_release);
    auto completed = async::async_task_take_completed(pending);
    REQUIRE(completed);
    CHECK(completed->error);
    CHECK(str8_match(completed->error_message, S("Could not parse cached network"), 0));
}

TEST_CASE("Task errors describe HTTP status codes and timeouts without supplied text")
{
    auto task = std::unique_ptr<async::AsyncTaskStatus<int>>(
        async::_async_task_status_create<int>(Allocator::create(), nullptr, S("HTTP error"), nullptr));
    SUBCASE("HTTP status")
    {
        task->add_error(async::AsyncGenericError(async::AsyncResult::HttpError, 503));
        CHECK(str8_match(task->error_message, S("HTTP request failed with status 503"), 0));
    }
    SUBCASE("timeout")
    {
        task->add_error(async::AsyncGenericError(async::AsyncResult::TimeoutError));
        CHECK(str8_match(task->error_message, S("HTTP task timed out"), 0));
    }
    CHECK(task->error);
}

TEST_CASE("async task result move assignment releases each allocator once")
{
    U32 first_destroyed = 0;
    U32 second_destroyed = 0;
    auto* first = new async::AsyncTaskStatus<int>(Allocator::create<async::AsyncTaskStatus<int>>());
    auto* second = new async::AsyncTaskStatus<int>(Allocator::create<async::AsyncTaskStatus<int>>());
    first->allocator.make<ArenaAwareTestObject>(U32{1}, &first_destroyed);
    second->allocator.make<ArenaAwareTestObject>(U32{2}, &second_destroyed);
    first->done.store(true, std::memory_order_release);
    second->done.store(true, std::memory_order_release);
    {
        auto first_result = async::async_task_take_completed(first);
        auto second_result = async::async_task_take_completed(second);
        REQUIRE(first_result);
        REQUIRE(second_result);
        CHECK_FALSE(first_result->error);
        first_result = std::move(second_result);
        CHECK(first_destroyed == 1);
        CHECK(second_destroyed == 0);
        CHECK(first_result.get() == second);
        CHECK(second_result == nullptr);
    }
    CHECK(first_destroyed == 1);
    CHECK(second_destroyed == 1);
}

