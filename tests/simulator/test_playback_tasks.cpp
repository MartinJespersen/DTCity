#include "../test_inc.hpp"
#include "async/async_inc.hpp"
#include "test_playback_tasks.hpp"
#include "network_fixture.hpp"

namespace
{
static simulation::SimulationEvent _test_playback_event(S64 id, F64 time, String8 type, String8 vehicle);
static void _test_seek_wait(simulation::SimulationClient& client, Arena* arena);
}

TEST_CASE("Playback publishes the HTTP worker network and preserves load errors")
{
    Allocator memory = Allocator::create();
    auto* pool = async::thread_pool_create(memory.arena, 2, 128, 128);
    defer(async::thread_pool_destroy(pool));
    String8 root = str8_path_from_str8_list(memory.arena,
        {os_get_process_info()->binary_path, S("playback-network-test")});
    REQUIRE(os_make_directory(root));
    defer(os_delete_directory_at_path(root));
    String8 scenarios = str8_path_from_str8_list(memory.arena, {root, S("scenarios")});
    REQUIRE(os_make_directory(scenarios));
    defer(os_delete_directory_at_path(scenarios));
    String8 folder = str8_path_from_str8_list(memory.arena, {scenarios, S("city")});
    REQUIRE(os_make_directory(folder));
    defer(os_delete_directory_at_path(folder));
    String8 file = str8_path_from_str8_list(memory.arena, {folder, S("network")});
    defer(os_delete_file_at_path(file));
    bool invalid = false;
    SUBCASE("Complete network is ready without an additional build task") {}
    SUBCASE("Invalid topology preserves the specific load error")
    {
        invalid = true;
    }
    String8 body = test_network_snapshot(memory.arena,
        {{"a", 6378137, 0, 0}, {"b", 6378137, 100, 0}},
        {{"road", 0, invalid ? 2u : 1u, 100, 10}});
    REQUIRE(os_write_data_to_file_path(file, body));
    String8 url = push_str8f(memory.arena, "file:///%.*s", str8_varg(root));
    for (U64 i = 0; i < url.size; ++i) if (url.str[i] == '\\') url.str[i] = '/';
    simulation::SimulationClient client;
    simulation::SimulationClientTestAccess::setup_transport(client, pool, url);
    simulation::PlaybackInput input = {.scenario = "city"};
    client.update(memory.arena, input);
    U64 deadline = os_now_microseconds() + 5'000'000;
    while (client.get_status() == simulation::PlaybackStatus::LoadingNetwork && os_now_microseconds() < deadline)
        client.update(memory.arena, input);
    if (invalid)
    {
        CHECK(client.get_status() == simulation::PlaybackStatus::Failed);
        CHECK(client.get_error().find("Invalid network link") != std::string::npos);
        CHECK_FALSE(client.network_geometry().owner);
    }
    else
    {
        CHECK(client.get_status() == simulation::PlaybackStatus::Buffering);
        auto snapshot = client.network_geometry();
        REQUIRE(snapshot.owner);
        CHECK(snapshot.owner->scenario == "city");
        CHECK(snapshot.owner->revision == "r");
        CHECK(snapshot.view.node_positions.size == 2);
        CHECK(snapshot.view.links.size == 1);
        client.stop();
        CHECK(snapshot.owner->links[0].id == "road");
    }
}

TEST_CASE("Playback starts at the first source time and freezes until the next interval arrives")
{
    using Access = simulation::SimulationClientTestAccess;
    simulation::SimulationClient client;
    Allocator frames = Allocator::create();
    city::AgentVisualState visuals(2);
    Access::setup(client, 10, 20);
    CHECK(Access::advance(client, frames.arena, 100).availability == simulation::FrameAvailability::Unavailable);
    auto entry = _test_playback_event(1, 10, S("entered link"), S("a"));
    Access::queue(client, {&entry, 1}, 12);
    auto frame = Access::advance(client, frames.arena, 100);
    CHECK(frame.evaluated_time == 10);
    REQUIRE(frame.entity_poses.size == 1);
    frame = Access::advance(client, frames.arena, 1);
    CHECK(frame.evaluated_time == 11);
    visuals.accept_frame(frame);
    glm::dvec3 last_position = frame.entity_poses.data[0].ecef_coord_cur;
    arena_clear(frames.arena);
    for (F64 delta : {1.0, 100.0, 0.1})
    {
        frame = Access::advance(client, frames.arena, delta);
        CHECK(frame.evaluated_time == 11);
        CHECK(frame.availability == simulation::FrameAvailability::Unavailable);
        CHECK(client.get_status() == simulation::PlaybackStatus::Buffering);
        visuals.accept_frame(frame);
        CHECK(visuals.visuals[1].pose.ecef_coord_cur == last_position);
    }
    // An empty covered interval permits resumption without adding waiting time.
    Access::queue(client, {}, 15);
    frame = Access::advance(client, frames.arena, 100);
    CHECK(frame.evaluated_time == 11);
    CHECK(frame.availability == simulation::FrameAvailability::Ready);
    CHECK(Access::advance(client, frames.arena, 1).evaluated_time == 12);
    CHECK(Access::advance(client, frames.arena, 5, false).evaluated_time == 12);
}

TEST_CASE("A long frame drains prefetched events instead of blocking the next request")
{
    using Access = simulation::SimulationClientTestAccess;
    simulation::SimulationClient client;
    Allocator frames = Allocator::create();
    Access::setup(client, 10, 20);
    simulation::SimulationEvent first[] = {
        _test_playback_event(1, 10, S("entered link"), S("a")),
        _test_playback_event(2, 10.25, S("left link"), S("a"))};
    Access::queue(client, {first, ArrayCount(first)}, 10.5);
    REQUIRE(Access::advance(client, frames.arena, 0).evaluated_time == 10);
    simulation::SimulationEvent next[] = {
        _test_playback_event(3, 10.5, S("entered link"), S("a")),
        _test_playback_event(4, 10.75, S("left link"), S("a"))};
    Access::queue(client, {next, ArrayCount(next)}, 11);

    // A frame hitch must not leave both windows full while waiting for a third.
    auto frame = Access::advance(client, frames.arena, 5);
    REQUIRE(frame.availability == simulation::FrameAvailability::Ready);
    CHECK(frame.evaluated_time > 10.75);
    CHECK(frame.evaluated_time < 11); // The exclusive boundary is not covered yet.
    CHECK(Access::state(client).last_event_id == 4);
    CHECK(Access::buffers_drained(client));

    // The next window can now arrive, including all events at the boundary.
    simulation::SimulationEvent boundary[] = {
        _test_playback_event(5, 11, S("entered link"), S("a")),
        _test_playback_event(6, 11, S("vehicle leaves traffic"), S("a"))};
    Access::queue(client, {boundary, ArrayCount(boundary)}, 11.5);
    frame = Access::advance(client, frames.arena, 0.1);
    CHECK(frame.availability == simulation::FrameAvailability::Ready);
    CHECK(frame.evaluated_time > 11);
    CHECK(frame.entity_poses.size == 0);
    CHECK(Access::state(client).last_event_id == 6);
}

TEST_CASE("Equal-time events across batches publish together and playback stops at the file end")
{
    using Access = simulation::SimulationClientTestAccess;
    simulation::SimulationClient client;
    Allocator frames = Allocator::create();
    Access::setup(client, 5, 7);
    auto entry = _test_playback_event(1, 5, S("entered link"), S("a"));
    Access::queue(client, {&entry, 1}, 7);
    REQUIRE(Access::advance(client, frames.arena, 0).entity_poses.size == 1);
    CHECK(Access::advance(client, frames.arena, 2).availability == simulation::FrameAvailability::Unavailable);
    simulation::SimulationEvent final[] = {
        _test_playback_event(2, 7, S("left link"), S("a")),
        _test_playback_event(3, 7, S("vehicle leaves traffic"), S("a"))};
    Access::queue(client, {final, 1}, 7);
    Access::queue(client, {final + 1, 1}, 8);
    CHECK(Access::advance(client, frames.arena, 10).evaluated_time == 5);
    auto frame = Access::advance(client, frames.arena, 2);
    CHECK(frame.evaluated_time == 7);
    CHECK(frame.entity_poses.size == 0);
    CHECK(client.get_status() == simulation::PlaybackStatus::Finished);
    CHECK(Access::state(client).last_event_id == 3);
    CHECK(Access::advance(client, frames.arena, 10).evaluated_time == 7);
    CHECK(Access::state(client).last_event_id == 3);
}

TEST_CASE("Replay failure retains the complete scene and hides partial state and occupancy")
{
    using Access = simulation::SimulationClientTestAccess;
    simulation::SimulationClient client;
    Allocator frames = Allocator::create();
    city::AgentVisualState visuals(2);
    Access::setup(client, 0, 10);
    auto entry = _test_playback_event(1, 0, S("entered link"), S("a"));
    Access::queue(client, {&entry, 1}, 1);
    visuals.accept_frame(Access::advance(client, frames.arena, 0));
    REQUIRE(client.link_occupancy(frames.arena).links.size == 1);
    arena_clear(frames.arena);
    simulation::SimulationEvent events[] = {
        _test_playback_event(2, 1, S("entered link"), S("b")),
        _test_playback_event(3, 1, S("unsupported"), S("a")),
        _test_playback_event(4, 1, S("vehicle leaves traffic"), S("a"))};
    Access::queue(client, {events, ArrayCount(events)}, 2);
    auto failed = Access::advance(client, frames.arena, 1);
    CHECK(failed.availability == simulation::FrameAvailability::Unavailable);
    CHECK(failed.evaluated_time == 0);
    CHECK(client.get_status() == simulation::PlaybackStatus::Failed);
    CHECK(client.get_error().find("Event 3 (unsupported)") != std::string::npos);
    CHECK(client.get_error().find("Unknown event type") != std::string::npos);
    CHECK(client.link_occupancy(frames.arena).availability == simulation::FrameAvailability::Unavailable);
    CHECK(client.link_occupancy(frames.arena).links.size == 0);
    visuals.accept_frame(failed);
    CHECK(visuals.positioned_entity_count == 1);
    CHECK(Access::state(client).last_event_id == 2);
    CHECK(Access::advance(client, frames.arena, 10).availability == simulation::FrameAvailability::Unavailable);
    CHECK(Access::state(client).last_event_id == 2);
    client.stop();
    CHECK(client.get_status() == simulation::PlaybackStatus::Idle);
}

TEST_CASE("Scenario geometry publishes before playback and outlives client retirement")
{
    simulation::SimulationClient client;
    simulation::SimulationClientTestAccess::setup(client, 5, 20);
    REQUIRE(client.get_status() == simulation::PlaybackStatus::Buffering);
    auto snapshot = client.network_geometry();
    REQUIRE(snapshot.owner);
    CHECK(snapshot.view.generation == 4);
    REQUIRE(snapshot.view.node_positions.size == 2);
    REQUIRE(snapshot.view.links.size == 3);
    CHECK(snapshot.view.node_positions[1] == glm::dvec3(100, 0, 0));
    CHECK(snapshot.view.links[0].origid == "42");
    CHECK(snapshot.view.links[0].accessibility == 0);
    CHECK(snapshot.view.links[0].has_accessibility);
    CHECK(client.network_geometry().view.links.data == snapshot.view.links.data);
    CHECK(snapshot.owner->links[1].id == "reverse");
    client.stop();
    CHECK_FALSE(client.network_geometry().owner);
    CHECK(client.network_geometry().view.generation > snapshot.view.generation);
    CHECK(snapshot.view.links[1].accessibility == 1);
    CHECK(snapshot.owner->nodes[1].id == "to");
}

TEST_CASE("Occupancy preserves directed links and unmapped links with explicit availability")
{
    using Access = simulation::SimulationClientTestAccess;
    simulation::SimulationClient client;
    Allocator frames = Allocator::create();
    Access::setup(client, 5, 20);
    CHECK(client.link_occupancy(frames.arena).availability == simulation::FrameAvailability::Unavailable);
    simulation::SimulationEvent entries[] = {
        _test_playback_event(1, 5, S("entered link"), S("a")),
        _test_playback_event(2, 5, S("entered link"), S("b")),
        _test_playback_event(3, 5, S("entered link"), S("c"))};
    entries[1].link_id = S("reverse");
    entries[2].link_id = S("unmapped");
    Access::queue(client, {entries, ArrayCount(entries)}, 10);
    Access::advance(client, frames.arena, 0);
    auto occupancy = client.link_occupancy(frames.arena);
    CHECK(occupancy.availability == simulation::FrameAvailability::Ready);
    CHECK(occupancy.generation == client.network_geometry().view.generation);
    CHECK(occupancy.evaluated_time == 5);
    REQUIRE(occupancy.links.size == 3);
    for (U32 index = 0; index < occupancy.links.size; ++index)
    {
        CHECK(occupancy.links[index].link_index == index);
        CHECK(occupancy.links[index].count == 1);
    }
    simulation::SimulationEvent exits[] = {
        _test_playback_event(4, 5.5, S("vehicle leaves traffic"), S("a")),
        _test_playback_event(5, 5.5, S("vehicle leaves traffic"), S("b")),
        _test_playback_event(6, 5.5, S("vehicle leaves traffic"), S("c"))};
    exits[1].link_id = S("reverse");
    exits[2].link_id = S("unmapped");
    Access::queue(client, {exits, ArrayCount(exits)}, 10);
    Access::advance(client, frames.arena, 0.5);
    occupancy = client.link_occupancy(frames.arena);
    CHECK(occupancy.availability == simulation::FrameAvailability::Ready);
    CHECK(occupancy.evaluated_time == 5.5);
    CHECK(occupancy.links.size == 0);
    Access::advance(client, frames.arena, 10);
    CHECK(client.link_occupancy(frames.arena).availability == simulation::FrameAvailability::Unavailable);
}

TEST_CASE("A backward seek replays the history window from the first event on a worker")
{
    using Access = simulation::SimulationClientTestAccess;
    Allocator memory = Allocator::create();
    auto* pool = async::thread_pool_create(memory.arena, 2, 128, 128);
    defer(async::thread_pool_destroy(pool));
    simulation::SimulationClient client;
    Allocator frames = Allocator::create();
    Access::setup(client, 0, 20);
    Access::setup_transport(client, pool, S(""));
    simulation::SimulationEvent events[] = {
        _test_playback_event(1, 0, S("entered link"), S("a")),
        _test_playback_event(2, 3, S("entered link"), S("b"))};
    Access::queue(client, {events, ArrayCount(events)}, 10);
    REQUIRE(Access::advance(client, frames.arena, 0).entity_poses.size == 1);
    REQUIRE(Access::advance(client, frames.arena, 5).entity_poses.size == 2);

    // The seek discards the received windows and waits for a history window.
    CHECK_FALSE(Access::seek_update(client, frames.arena, {.seek_time = 2, .seek = true}));
    CHECK(client.get_status() == simulation::PlaybackStatus::Seeking);
    CHECK(Access::buffers_drained(client));
    CHECK(Access::advance(client, frames.arena, 1).availability == simulation::FrameAvailability::Unavailable);
    CHECK(client.get_status() == simulation::PlaybackStatus::Seeking);

    // The worker rebuilds the state through the target and keeps the later event for playback.
    Access::queue(client, {events, ArrayCount(events)}, 4);
    _test_seek_wait(client, frames.arena);
    auto frame = Access::advance(client, frames.arena, 1);
    CHECK(frame.availability == simulation::FrameAvailability::Ready);
    CHECK(frame.evaluated_time == 2);
    CHECK(frame.entity_poses.size == 1);
    CHECK(Access::state(client).last_event_id == 1);
    frame = Access::advance(client, frames.arena, 1.5);
    CHECK(frame.evaluated_time == 3.5);
    CHECK(frame.entity_poses.size == 2);
    CHECK(Access::state(client).last_event_id == 2);
}

TEST_CASE("A forward seek keeps the replay state and applies the skipped events on a worker")
{
    using Access = simulation::SimulationClientTestAccess;
    Allocator memory = Allocator::create();
    auto* pool = async::thread_pool_create(memory.arena, 2, 128, 128);
    defer(async::thread_pool_destroy(pool));
    simulation::SimulationClient client;
    Allocator frames = Allocator::create();
    Access::setup(client, 0, 20);
    Access::setup_transport(client, pool, S(""));
    simulation::SimulationEvent events[] = {
        _test_playback_event(1, 0, S("entered link"), S("a")),
        _test_playback_event(2, 4, S("vehicle leaves traffic"), S("a")),
        _test_playback_event(3, 6, S("entered link"), S("b"))};
    Access::queue(client, {events, ArrayCount(events)}, 10);
    REQUIRE(Access::advance(client, frames.arena, 0).entity_poses.size == 1);
    const simulation::ReplayState* replay = &Access::state(client);

    // Coverage already includes the target, so the worker step starts at once.
    CHECK(Access::seek_update(client, frames.arena, {.seek_time = 5, .seek = true}));
    _test_seek_wait(client, frames.arena);
    CHECK(&Access::state(client) == replay);
    auto frame = Access::advance(client, frames.arena, 1);
    CHECK(frame.availability == simulation::FrameAvailability::Ready);
    CHECK(frame.evaluated_time == 5);
    CHECK(frame.entity_poses.size == 0);
    CHECK(Access::state(client).last_event_id == 2);
    frame = Access::advance(client, frames.arena, 1.5);
    CHECK(frame.evaluated_time == 6.5);
    CHECK(frame.entity_poses.size == 1);
    CHECK(Access::state(client).last_event_id == 3);
}

TEST_CASE("A forward seek past two full windows drains them before the target window arrives")
{
    using Access = simulation::SimulationClientTestAccess;
    Allocator memory = Allocator::create();
    auto* pool = async::thread_pool_create(memory.arena, 2, 128, 128);
    defer(async::thread_pool_destroy(pool));
    simulation::SimulationClient client;
    Allocator frames = Allocator::create();
    Access::setup(client, 0, 20);
    Access::setup_transport(client, pool, S(""));
    simulation::SimulationEvent first[] = {
        _test_playback_event(1, 0, S("entered link"), S("a")),
        _test_playback_event(2, 0.5, S("entered link"), S("b"))};
    auto exit = _test_playback_event(3, 1.5, S("vehicle leaves traffic"), S("a"));
    Access::queue(client, {first, ArrayCount(first)}, 1);
    REQUIRE(Access::advance(client, frames.arena, 0).entity_poses.size == 1);
    Access::queue(client, {&exit, 1}, 2);

    // Both windows are full, so a worker drains them and stops before the coverage boundary.
    CHECK(Access::seek_update(client, frames.arena, {.seek_time = 5, .seek = true}));
    _test_seek_wait(client, frames.arena);
    CHECK(client.get_status() == simulation::PlaybackStatus::Seeking);
    CHECK(Access::buffers_drained(client));
    CHECK(Access::state(client).last_event_id == 3);
    CHECK(Access::clock(client).time > 1.5);
    CHECK(Access::clock(client).time < 2);

    // The window that includes the target completes the seek.
    auto next = _test_playback_event(4, 4, S("entered link"), S("c"));
    Access::queue(client, {&next, 1}, 6);
    _test_seek_wait(client, frames.arena);
    auto frame = Access::advance(client, frames.arena, 0);
    CHECK(frame.availability == simulation::FrameAvailability::Ready);
    CHECK(frame.evaluated_time == 5);
    CHECK(frame.entity_poses.size == 2);
    CHECK(Access::state(client).last_event_id == 4);
}

TEST_CASE("A replay failure in a seek step stops playback and reports the event")
{
    using Access = simulation::SimulationClientTestAccess;
    Allocator memory = Allocator::create();
    auto* pool = async::thread_pool_create(memory.arena, 2, 128, 128);
    defer(async::thread_pool_destroy(pool));
    simulation::SimulationClient client;
    Allocator frames = Allocator::create();
    Access::setup(client, 0, 20);
    Access::setup_transport(client, pool, S(""));
    simulation::SimulationEvent events[] = {
        _test_playback_event(1, 0, S("entered link"), S("a")),
        _test_playback_event(2, 3, S("unsupported"), S("a"))};
    Access::queue(client, {events, ArrayCount(events)}, 10);
    REQUIRE(Access::advance(client, frames.arena, 0).availability == simulation::FrameAvailability::Ready);
    CHECK(Access::seek_update(client, frames.arena, {.seek_time = 5, .seek = true}));
    _test_seek_wait(client, frames.arena);
    CHECK(client.get_status() == simulation::PlaybackStatus::Failed);
    CHECK(client.get_error().find("Event 2 (unsupported)") != std::string::npos);
    CHECK(Access::advance(client, frames.arena, 1).availability == simulation::FrameAvailability::Unavailable);
    CHECK_FALSE(Access::seek_update(client, frames.arena, {.seek_time = 1, .seek = true}));
    CHECK(client.get_status() == simulation::PlaybackStatus::Failed);
}

TEST_CASE("MATSim playback times format as HH:MM:SS and parse every MATSim form")
{
    Allocator memory = Allocator::create();
    CHECK(str8_match(simulation::simulation_time_format(memory.arena, 0), S("00:00:00"), 0));
    CHECK(str8_match(simulation::simulation_time_format(memory.arena, 3661.9), S("01:01:01"), 0));
    CHECK(str8_match(simulation::simulation_time_format(memory.arena, 108000), S("30:00:00"), 0));
    CHECK(str8_match(simulation::simulation_time_format(memory.arena, -90), S("-00:01:30"), 0));
    struct ValidTime
    {
        const char* text;
        F64 seconds;
    };
    ValidTime valid[] = {{"08:30:15", 30615}, {"8:30", 30600}, {"30615.5", 30615.5},
                         {"01:00:05.25", 3605.25}, {"-00:01:30", -90}, {" 25:00:00 ", 90000}};
    for (const ValidTime& time : valid)
    {
        F64 seconds = -1;
        INFO(time.text);
        CHECK(simulation::simulation_time_parse(str8_c_string(time.text), &seconds));
        CHECK(seconds == time.seconds);
    }
    const char* invalid[] = {"", "-", "1:60", "1:00:60", "1:2:3:4", "a", "1.5:00", "1:30.5", "1::2", "1:2.5.1"};
    for (const char* text : invalid)
    {
        F64 seconds = 0;
        INFO(text);
        CHECK_FALSE(simulation::simulation_time_parse(str8_c_string(text), &seconds));
    }
}

TEST_CASE("Playback facade consumes contiguous intervals and exposes event failures" * doctest::skip())
{
    setvbuf(stdout, {}, _IONBF, 0);
    Allocator memory = Allocator::create();
    Allocator frames = Allocator::create();
    auto* pool = async::thread_pool_create(memory.arena, 2, 128, 128);
    defer(async::thread_pool_destroy(pool));
    String8 url = {};
    String8 prefix = S("DTCITY_TEST_PLAYBACK_URL=");
    for (String8Node* variable = os_get_process_info()->environment.first; variable; variable = variable->next)
        if (str8_match(str8_prefix(variable->string, prefix.size), prefix, 0))
            url = str8_skip(variable->string, prefix.size);
    REQUIRE(url.size);
    simulation::PlaybackSettings settings = {};
    settings.server_url.assign((char*)url.str, url.size);
    simulation::SimulationClient client;
    REQUIRE(client.start(pool, settings).type == simulation::SimulationErrorType::Success);
    simulation::PlaybackInput input = {};
    input.delta_seconds = 0.1;
    input.playing = true;
    city::AgentVisualState visuals(2);
    bool saw_first = false;
    F64 last_time = 0;
    U64 deadline = os_now_microseconds() + 10'000'000;
    while (client.get_status() != simulation::PlaybackStatus::Failed && os_now_microseconds() < deadline)
    {
        if (!client.get_metadata().scenarios.empty()) input.scenario = client.get_metadata().scenarios[0].name;
        auto frame = client.update(frames.arena, input);
        if (!input.scenario.empty() && frame.availability == simulation::FrameAvailability::Ready)
        {
            if (!saw_first) CHECK(frame.evaluated_time == 10);
            saw_first = true;
            CHECK(frame.evaluated_time >= last_time);
            last_time = frame.evaluated_time;
            visuals.accept_frame(frame);
        }
        arena_clear(frames.arena);
    }
    REQUIRE(saw_first);
    REQUIRE(client.get_status() == simulation::PlaybackStatus::Failed);
    CHECK(client.get_error().find("Event 3 (unsupported)") != std::string::npos);
    CHECK(last_time >= 10.5);
    CHECK(last_time < 11);
    CHECK(visuals.positioned_entity_count == 1);
    auto last_pose = visuals.visuals[1].pose.ecef_coord_cur;
    for (U32 i = 0; i < 5; ++i)
    {
        auto frame = client.update(frames.arena, input);
        CHECK(frame.availability == simulation::FrameAvailability::Unavailable);
        CHECK(frame.evaluated_time == last_time);
        visuals.accept_frame(frame);
        CHECK(visuals.visuals[1].pose.ecef_coord_cur == last_pose);
        arena_clear(frames.arena);
    }
    client.stop();
}

TEST_CASE("Playback facade advances through scenario events" * doctest::skip())
{
    setvbuf(stdout, {}, _IONBF, 0);
    Allocator memory = Allocator::create();
    Allocator frames = Allocator::create();
    auto* pool = async::thread_pool_create(memory.arena, 2, 128, 128);
    defer(async::thread_pool_destroy(pool));
    String8 url = {};
    String8 prefix = S("DTCITY_TEST_PLAYBACK_URL=");
    for (String8Node* variable = os_get_process_info()->environment.first; variable; variable = variable->next)
        if (str8_match(str8_prefix(variable->string, prefix.size), prefix, 0))
            url = str8_skip(variable->string, prefix.size);
    REQUIRE(url.size);
    simulation::PlaybackSettings settings = {};
    settings.server_url.assign((char*)url.str, url.size);
    simulation::SimulationClient client;
    REQUIRE(client.start(pool, settings).type == simulation::SimulationErrorType::Success);
    simulation::PlaybackInput input = {};
    input.delta_seconds = 0.1;
    input.playing = true;
    F64 first_time = 0, last_time = 0, target_time = 0;
    bool saw_first = false;
    U64 deadline = os_now_microseconds() + 180'000'000;
    while (client.get_status() != simulation::PlaybackStatus::Failed &&
           client.get_status() != simulation::PlaybackStatus::Finished && os_now_microseconds() < deadline)
    {
        if (!client.get_metadata().scenarios.empty())
        {
            const auto& selected = client.get_metadata().scenarios[0];
            input.scenario = selected.name;
            target_time = Min(selected.timestamp_start + 60, selected.timestamp_end);
        }
        auto frame = client.update(frames.arena, input);
        if (!input.scenario.empty() && frame.availability == simulation::FrameAvailability::Ready)
        {
            if (!saw_first) first_time = frame.evaluated_time;
            else CHECK(frame.evaluated_time >= last_time);
            saw_first = true;
            last_time = frame.evaluated_time;
            if (last_time >= target_time) break;
        }
        arena_clear(frames.arena);
    }
    INFO(client.get_error());
    INFO("Last playback time: " << last_time);
    REQUIRE(saw_first);
    REQUIRE(client.get_status() != simulation::PlaybackStatus::Failed);
    CHECK(first_time == client.get_metadata().scenarios[0].timestamp_start);
    CHECK(last_time >= target_time);
    CHECK(last_time > first_time);
}

namespace simulation
{
void SimulationClientTestAccess::setup(SimulationClient& client, F64 start, F64 end) noexcept
{
    auto network = std::make_shared<Network>();
    std::string error;
    Allocator fixture = Allocator::create();
    using wire::AccessibilityState;
    bool loaded = network->load(test_network_snapshot(fixture.arena,
        {{"from", 0, 0, 0}, {"to", 100, 0, 0}},
        {{"road", 0, 1, 100, 10, "42", 0, AccessibilityState::Valid},
         {"reverse", 1, 0, 100, 10, "42", 1, AccessibilityState::Valid},
         {"unmapped", 0, 1, 100, 10}}), error);
    Assert(loaded);
    client.network = std::move(network);
    client.generator = std::make_unique<SnapshotGenerator>(client.network);
    client.generation = 4;
    client.scenario_generation = 4;
    client.clock = {.time = start, .start = start, .end = end, .waiting_until = start, .have_range = true};
    client.status = PlaybackStatus::Buffering;
}
void SimulationClientTestAccess::setup_transport(SimulationClient& client, async::ThreadPool* pool, String8 url) noexcept
{
    client.pool = pool;
    client.settings.server_url.assign((char*)url.str, url.size);
}
void SimulationClientTestAccess::queue(SimulationClient& client, Span<const SimulationEvent> events, F64 covered_until) noexcept
{
    auto batch = std::make_unique<EventBatch>();
    batch->events = span_alloc<SimulationEvent>(batch->allocator.arena, events.size);
    for (U64 i = 0; i < events.size; ++i) batch->events[i] = events[i];
    if (client.pending) client.future = std::move(batch);
    else client.pending = std::move(batch);
    client.covered_until = covered_until;
    client.have_coverage = true;
}
SimulationFrame SimulationClientTestAccess::advance(SimulationClient& client, Arena* arena, F64 delta, B32 playing) noexcept
{
    return client._advance(arena, delta, playing);
}
B32 SimulationClientTestAccess::seek_update(SimulationClient& client, Arena* arena, const PlaybackInput& input) noexcept
{
    client._seek_update(arena, input);
    return client.seek_task != nullptr;
}
const PlaybackClock& SimulationClientTestAccess::clock(const SimulationClient& client) noexcept
{
    return client.clock;
}
const ReplayState& SimulationClientTestAccess::state(const SimulationClient& client) noexcept
{
    return client.generator->get_state();
}
bool SimulationClientTestAccess::buffers_drained(const SimulationClient& client) noexcept
{
    return !client.pending && !client.future;
}
}
namespace
{
static simulation::SimulationEvent _test_playback_event(S64 id, F64 time, String8 type, String8 vehicle)
{
    simulation::SimulationEvent event = {};
    event.event_id = id; event.time = time; event.event_type = type;
    event.vehicle_id = vehicle; event.has_vehicle_id = true;
    event.link_id = S("road"); event.has_link_id = true;
    event.freeflow_speed = 10; event.has_freeflow_speed = true;
    return event;
}
// Poll the seek until no worker step runs and no further step can start.
static void _test_seek_wait(simulation::SimulationClient& client, Arena* arena)
{
    U64 deadline = os_now_microseconds() + 5'000'000;
    while (simulation::SimulationClientTestAccess::seek_update(client, arena, {}) && os_now_microseconds() < deadline) {}
}
}

TEST_CASE("Export playback network fixture" * doctest::skip())
{
    Allocator memory = Allocator::create();
    String8 path = {};
    String8 prefix = S("DTCITY_TEST_NETWORK_FIXTURE=");
    for (String8Node* variable = os_get_process_info()->environment.first; variable; variable = variable->next)
        if (str8_match(str8_prefix(variable->string, prefix.size), prefix, 0))
            path = str8_skip(variable->string, prefix.size);
    REQUIRE(path.size);
    String8 snapshot = test_network_snapshot(memory.arena,
        {{"a", 6378137, 0, 0}, {"b", 6378137, 100, 0}},
        {{"road", 0, 1, 100, 10}}, "test", "f123abcd");
    REQUIRE(os_write_data_to_file_path(path, snapshot));
}
