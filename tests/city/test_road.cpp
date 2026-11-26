#include "../test_inc.hpp"
#include "test_road.hpp"
#include "../simulator/network_fixture.hpp"
#include "render/render_templates.hpp"
#include "misc/geometry.cpp"
#include "city/road.cpp"

static RoadTestRenderer road_renderer = {};

// Deterministic upload backend: readiness is controlled independently of CPU completion.
namespace render
{
ThreadWorkerCmdCtx* thread_ctx_create() { return &road_renderer.commands; }
void thread_cmd_buffer_record(ThreadWorkerCmdCtx*) {}
void thread_cmd_buffer_end(ThreadWorkerCmdCtx*) { ++road_renderer.submitted; }
Buffer _buffer_load_sync(ThreadWorkerCmdCtx*, BufferUploadInfo*, String8)
{
    Buffer handle = {};
    handle.u64 = ++road_renderer.created;
    handle.gen_id = 1;
    return handle;
}
bool is_handle_zero(Buffer handle) { return handle.u64 == 0; }
bool is_handle_zero(Image handle) { return handle.u64 == 0; }
bool is_resource_loaded(Buffer handle) { return road_renderer.loaded[handle.u64]; }
bool is_resource_loaded(Image handle) { return road_renderer.loaded[handle.u64]; }
void handle_destroy_deferred(Buffer handle)
{
    if (!handle.u64) return;
    CHECK_FALSE(road_renderer.released[handle.u64]);
    road_renderer.released[handle.u64] = true;
    ++road_renderer.destroyed;
}
void tile_pipeline_add(TilePipelineData*) {}

template <typename T>
MappedHandle<T>
mapped_buffer_create(Arena* arena, ThreadWorkerCmdCtx*, BufferType, String8, U64 element_count)
{
    MappedHandle<T> result = {};
    result.buffer = span_alloc<MappedHandleFrame<T>>(arena, MAX_FRAMES_IN_FLIGHT);
    for (auto& frame : result.buffer)
    {
        frame.data = span_alloc<T>(arena, element_count).data;
        frame.handle.u64 = ++road_renderer.created;
        frame.handle.gen_id = 1;
    }
    return result;
}

template <typename T>
void
mapped_buffer_add(MappedHandle<T> handle, Span<T> data)
{
    ++road_renderer.count_updates;
    MemoryCopy(handle.buffer[road_renderer.frame_index].data, data.data, data.size * sizeof(T));
}
}

TEST_CASE("Road worker retains its scenario input and builds a private persistent result")
{
    road_renderer = {};
    Allocator owner = Allocator::create();
    auto* workers = async::thread_pool_create(owner.arena, 0, 8, 8);
    defer(async::thread_pool_destroy(workers));
    workers->thread_count = 1;
    city::RoadContext context;
    context.init(owner.arena, 1);
    async::AsyncTaskStatus<city::RoadBuildTask>* pending = {};
    std::weak_ptr<const simulation::Network> source;
    {
        city::RoadBuildInput input = {.network = _test_road_network(),
            .ecef_to_local = glm::dmat4(1.0), .default_road_width = 2};
        source = input.network.owner;
        pending = context.create(workers, input);
        CHECK_FALSE(pending->user_data->result);
    }
    CHECK_FALSE(source.expired());
    async::WorkerItem work = {};
    REQUIRE(async::_thread_pool_try_get_work(workers, &work));
    workers->pending_task_count.fetch_sub(1);
    work.func({.thread_pool = workers}, work.user_data);
    {
        auto completed = async::async_task_take_completed(pending);
        REQUIRE(completed);
        REQUIRE_FALSE(completed->error);
        REQUIRE(completed->user_data->result);
        city::Road* road = completed->user_data->result.get();
        REQUIRE(road->pending_bvh.road_segment_buffer_sorted.size == 4);
        CHECK(road->pending_bvh.root != nullptr);
        CHECK(road->network.view.generation == 42);
        CHECK(road->link_counts.size == 5);
        for (const auto& segment : road->pending_bvh.road_segment_buffer_sorted)
        {
            U32 selected = U32(-1);
            REQUIRE(road->link_from_object(segment.object_id, &selected));
            CHECK(selected == segment.link_index);
            CHECK(road->network.owner->links[selected].id.size() > 0);
        }
        CHECK(road_renderer.created == 2 + render::MAX_FRAMES_IN_FLIGHT);
    }
    CHECK(source.expired());
    CHECK(road_renderer.destroyed == 2 + render::MAX_FRAMES_IN_FLIGHT);
}

TEST_CASE("Road publication transfers ownership and waits for upload readiness")
{
    road_renderer = {};
    Allocator owner = Allocator::create();
    city::RoadContext context;
    context.init(owner.arena, 1);
    ResourcePool<city::RoadBvh> bvhs(owner.arena, 1);
    PoolHandle handle = {};
    {
        city::RoadBuildTask task = {};
        task.result = std::make_unique<city::Road>();
        city::RoadBuildInput input = {.network = _test_road_network(),
            .ecef_to_local = glm::dmat4(1.0), .default_road_width = 2};
        city::_road_build_cpu(owner.arena, task.result.get(), input);
        city::_road_upload(task.result.get());
        CHECK(road_renderer.created == 2 + render::MAX_FRAMES_IN_FLIGHT);
        CHECK(road_renderer.submitted == 1);
        handle = context.publish(&task, &bvhs);
        CHECK(task.result->allocator.arena == nullptr);
        CHECK(task.result->pending_bvh.arena == nullptr);
        CHECK_FALSE(task.result->network.owner);
    }
    CHECK(road_renderer.destroyed == 0);
    CHECK_FALSE(context.update(handle, city::RoadOverlayOption_None));
    render::TilePipelineData pipeline = {};
    context.pipeline_add(handle, &pipeline, city::RoadOverlayOption_Accessibility);
    CHECK_FALSE(pipeline.road_test_enabled);
    road_renderer.loaded[1] = true;
    CHECK_FALSE(context.update(handle, city::RoadOverlayOption_None));
    road_renderer.loaded[2] = true;
    CHECK_FALSE(context.update(handle, city::RoadOverlayOption_None));
    for (U32 index = 0; index < render::MAX_FRAMES_IN_FLIGHT; ++index)
        road_renderer.loaded[3 + index] = true;
    CHECK(context.update(handle, city::RoadOverlayOption_None));
    context.pipeline_add(handle, &pipeline, city::RoadOverlayOption_Accessibility);
    CHECK(pipeline.road_test_enabled);
    city::Road* road = {};
    REQUIRE(context.get(handle, &road));
    CHECK(pipeline.colormap_handle.u64 == road->colormap_handle.u64);
    CHECK(pipeline.road_segment_buffer_handle.u64 == road->segment_buffer_handle.u64);
    CHECK(pipeline.link_agent_count_buffer.buffer.data == road->link_agent_count_buffer.buffer.data);
    PoolHandle bvh_handle = road->bvh_handle;
    city::RoadBvh* bvh = {};
    REQUIRE(bvhs.item_from_handle(bvh_handle, &bvh));
    bvh->loads_in_flight = 1;
    context.release(handle, &bvhs);
    CHECK(road_renderer.destroyed == 2 + render::MAX_FRAMES_IN_FLIGHT);
    CHECK_FALSE(context.get(handle, &road));
    REQUIRE(bvhs.item_from_handle(bvh_handle, &bvh));
    CHECK(bvh->deletion_requested);
    CHECK(bvh->arena != nullptr);
    --bvh->loads_in_flight;
    arena_release(bvh->arena);
    bvhs.item_free(bvh_handle);
    context.release(handle, &bvhs);
    CHECK(road_renderer.destroyed == 2 + render::MAX_FRAMES_IN_FLIGHT);
}

TEST_CASE("Directed link counts survive buffering, reject stale generations and clear all frame buffers")
{
    road_renderer = {};
    Allocator owner = Allocator::create();
    city::RoadContext context;
    context.init(owner.arena, 1);
    ResourcePool<city::RoadBvh> bvhs(owner.arena, 1);
    city::RoadBuildTask task = {};
    task.result = std::make_unique<city::Road>();
    city::RoadBuildInput input = {.network = _test_road_network(),
        .ecef_to_local = glm::dmat4(1.0), .default_road_width = 2};
    city::_road_build_cpu(owner.arena, task.result.get(), input);
    city::_road_upload(task.result.get());
    PoolHandle handle = context.publish(&task, &bvhs);
    for (U64 index = 1; index <= road_renderer.created; ++index) road_renderer.loaded[index] = true;
    REQUIRE(context.update(handle, city::RoadOverlayOption_None));
    city::Road* road = {};
    REQUIRE(context.get(handle, &road));
    simulation::LinkOccupancy links[] = {{0, 2}, {1, 5}, {4, 7}};
    simulation::LinkOccupancyFrame counts = {.generation = 42, .evaluated_time = 10,
        .availability = simulation::FrameAvailability::Ready, .links = {links, ArrayCount(links)}};
    context.agent_counts_update(handle, counts);
    CHECK(road->link_counts[0] == 2);
    CHECK(road->link_counts[1] == 5);
    // Buffering must copy the retained snapshot into the newly selected GPU frame buffer.
    counts.availability = simulation::FrameAvailability::Unavailable;
    for (U32 frame = 0; frame < render::MAX_FRAMES_IN_FLIGHT; ++frame)
    {
        road_renderer.frame_index = frame;
        context.agent_counts_update(handle, counts);
        auto* data = road->link_agent_count_buffer.buffer[frame].data;
        CHECK(data[0].agent_count == 2);
        CHECK(data[1].agent_count == 5);
        CHECK(data[2].agent_count == 0);
        CHECK(data[4].agent_count == 7);
    }
    counts.generation = 41;
    counts.availability = simulation::FrameAvailability::Ready;
    counts.links = {};
    context.agent_counts_update(handle, counts);
    CHECK(road->link_counts[0] == 2);
    counts.generation = 42;
    for (U32 frame = 0; frame < render::MAX_FRAMES_IN_FLIGHT; ++frame)
    {
        road_renderer.frame_index = frame;
        context.agent_counts_update(handle, counts);
        for (U32 index = 0; index < road->link_counts.size; ++index)
        {
            CHECK(road->link_counts[index] == 0);
            CHECK(road->link_agent_count_buffer.buffer[frame].data[index].agent_count == 0);
        }
    }
    U64 count_updates = road_renderer.count_updates;
    context.release(handle, &bvhs);
    context.agent_counts_update(handle, counts);
    CHECK(road_renderer.count_updates == count_updates);
    CHECK(road_renderer.destroyed == road_renderer.created);
}

TEST_CASE("Scenario strips preserve direction, zero accessibility and missing values")
{
    Allocator owner = Allocator::create();
    auto network = _test_road_network();
    auto segments = city::_road_corners_build(owner.arena, network.view, 2, glm::dmat4(1.0), 100);
    REQUIRE(segments.size == 4);
    // Opposite horizontal links share the centerline and each occupy half the total width.
    CHECK(segments[0].corners[0].y == doctest::Approx(-1));
    CHECK(segments[0].corners[3].y == doctest::Approx(0));
    CHECK(segments[1].corners[0].y == doctest::Approx(1));
    CHECK(segments[1].corners[3].y == doctest::Approx(0));
    CHECK(segments[0].road_info.accessibility == doctest::Approx(0.25));
    CHECK(segments[1].road_info.accessibility == doctest::Approx(0.75));
    // Unpaired vertical link gets the full width; the old ECEF-axis special case lost this width.
    CHECK(segments[2].corners[0].x == doctest::Approx(11));
    CHECK(segments[2].corners[3].x == doctest::Approx(9));
    CHECK(segments[2].road_info.accessibility == 0);
    CHECK(segments[2].road_info.has_accessibility);
    CHECK_FALSE(segments[3].road_info.has_accessibility);
    for (U32 index = 0; index < segments.size; ++index)
    {
        CHECK(segments[index].link_index == index);
        CHECK(segments[index].object_id == 100 + index);
    }
    CHECK(network.owner->links.size() == 5); // Degenerate display geometry does not remove a replay link.
}

TEST_CASE("Reverse matching keeps parallel origids and ambiguous same-direction links separate")
{
    Allocator owner = Allocator::create();
    glm::dvec3 nodes[] = {{0, 0, 0}, {10, 0, 0}};
    simulation::NetworkLinkView links[] = {
        {0, 1, 0.1, true, "first"}, {1, 0, 0.2, true, "first"},
        {0, 1, 0.3, true, "second"}, {1, 0, 0.4, true, "second"},
        {0, 1, 0.5, true, "ambiguous"}, {0, 1, 0.6, true, "ambiguous"},
    };
    simulation::NetworkGeometryView view = {1, {nodes, ArrayCount(nodes)}, {links, ArrayCount(links)}};
    auto segments = city::_road_corners_build(owner.arena, view, 2, glm::dmat4(1.0), 20);
    REQUIRE(segments.size == ArrayCount(links));
    for (U32 index = 0; index < 4; ++index)
    {
        CHECK(segments[index].corners[3].y == doctest::Approx(0));
        CHECK(segments[index].road_info.accessibility == doctest::Approx(links[index].accessibility));
        CHECK(segments[index].object_id == 20 + index);
    }
    for (U32 index = 4; index < 6; ++index)
    {
        CHECK(segments[index].corners[0].y == doctest::Approx(-1));
        CHECK(segments[index].corners[3].y == doctest::Approx(1));
    }
}

TEST_CASE("Road width is measured in the local plane and picking rejects previous builds")
{
    Allocator owner = Allocator::create();
    glm::dvec3 nodes[] = {{100, 0, 0}, {100, 0, 10}};
    simulation::NetworkLinkView links[] = {{0, 1, 1, true, "road"}};
    simulation::NetworkGeometryView view = {1, {nodes, 2}, {links, 1}};
    glm::dmat4 transform(1.0);
    transform[0][0] = 0;
    transform[2][0] = 1;
    transform[0][2] = -1;
    transform[2][2] = 0;
    auto segments = city::_road_corners_build(owner.arena, view, 2, transform, 1);
    REQUIRE(segments.size == 1);
    CHECK(segments[0].corners[0].x == doctest::Approx(0));
    CHECK(segments[0].corners[1].x == doctest::Approx(10));
    CHECK(segments[0].corners[0].y == doctest::Approx(-1));
    CHECK(segments[0].corners[3].y == doctest::Approx(1));

    city::RoadBuildInput input = {.network = _test_road_network(),
        .ecef_to_local = glm::dmat4(1.0), .default_road_width = 2};
    city::Road first, second;
    city::_road_build_cpu(owner.arena, &first, input);
    ++input.network.view.generation;
    city::_road_build_cpu(owner.arena, &second, input);
    U32 selected = U32(-1);
    REQUIRE(first.link_from_object(first.object_id_base, &selected));
    CHECK(selected == 0);
    CHECK_FALSE(second.link_from_object(first.object_id_base, &selected));
    CHECK_FALSE(first.link_from_object(0, &selected));
    CHECK_FALSE(first.link_from_object(first.object_id_base + first.network.view.links.size, &selected));
    CHECK(second.link_from_object(second.object_id_base + 1, &selected));
    CHECK(selected == 1);
}

TEST_CASE("Discarded road results release uploads and empty networks complete without drawing")
{
    road_renderer = {};
    Allocator owner = Allocator::create();
    city::RoadContext context;
    context.init(owner.arena, 1);
    ResourcePool<city::RoadBvh> bvhs(owner.arena, 1);
    {
        city::RoadBuildTask task = {};
        task.result = std::make_unique<city::Road>();
        task.result->segment_buffer_handle = render::_buffer_load_sync({}, {}, {});
    }
    CHECK(road_renderer.destroyed == 1);
    city::RoadBuildTask task = {};
    task.result = std::make_unique<city::Road>();
    city::_road_bvh_create(&task.result->pending_bvh, {}, 10);
    city::_road_upload(task.result.get());
    PoolHandle handle = context.publish(&task, &bvhs);
    CHECK(context.update(handle, city::RoadOverlayOption_Accessibility));
    CHECK(road_renderer.created == 1);
    render::TilePipelineData pipeline = {};
    context.pipeline_add(handle, &pipeline, city::RoadOverlayOption_Accessibility);
    CHECK_FALSE(pipeline.road_test_enabled);
    city::Road* road = {};
    REQUIRE(context.get(handle, &road));
    PoolHandle bvh_handle = road->bvh_handle;
    context.release(handle, &bvhs);
    CHECK_FALSE(bvhs.is_handle_valid(bvh_handle));
}

static simulation::NetworkGeometrySnapshot
_test_road_network()
{
    auto network = std::make_shared<simulation::Network>();
    std::string error;
    Allocator input = Allocator::create();
    using simulation::wire::AccessibilityState;
    String8 snapshot = test_network_snapshot(input.arena,
        {{"a", 0, 0, 0}, {"b", 10, 0, 0}, {"c", 10, 10, 0}, {"d", 20, 10, 0}}, {
        {"forward", 0, 1, 10, 2, "pair", 0.25, AccessibilityState::Valid},
        {"reverse", 1, 0, 10, 2, "pair", 0.75, AccessibilityState::Valid},
        {"single", 1, 2, 10, 2, "", 0, AccessibilityState::Valid},
        {"missing", 2, 3, 10, 2},
        {"zero_length", 3, 3, 0, 2, "", 0.5, AccessibilityState::Valid}});
    REQUIRE(network->load(snapshot, error));
    return {network, {42,
        {network->geometry_positions.data, network->geometry_positions.size},
        {network->geometry_links.data, network->geometry_links.size}}};
}
