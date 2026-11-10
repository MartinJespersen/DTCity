#include "../test_inc.hpp"
#include "test_transport.hpp"
#include "network_fixture.hpp"
#include "../../simulator/network_snapshot.hpp"
#include "../../simulator/scenario_database.hpp"
#include "simulation/source_replay.hpp"
#include "simulation/transport.hpp"

TEST_CASE("Network serialization preserves exact text, nulls and long source attributes")
{
    Allocator memory = Allocator::create();
    sqlite3* db = _test_transport_database();
    defer(sqlite3_close(db));
    REQUIRE(sqlite3_exec(db, "ALTER TABLE links ADD COLUMN \"quoted\"\"column\" TEXT", NULL, NULL, NULL) == SQLITE_OK);
    std::string attribute;
    for (U8 byte = 0; byte < 32; ++byte) attribute += (char)byte;
    attribute += "\"\\/\xc3\xa6\xe2\x82\xac\xf0\x9f\x9a\x8c";
    attribute.append(10000, 'x');
    sqlite3_stmt* statement = NULL;
    REQUIRE(sqlite3_prepare_v2(db, "UPDATE links SET \"quoted\"\"column\"=?", -1, &statement, NULL) == SQLITE_OK);
    defer(sqlite3_finalize(statement));
    REQUIRE(sqlite3_bind_text(statement, 1, attribute.data(), (int)attribute.size(), SQLITE_STATIC) == SQLITE_OK);
    REQUIRE(sqlite3_step(statement) == SQLITE_DONE);
    String8 scenario = S("city \"quoted\"\\\n\xc3\xa6");
    auto reply = simulator_network_reply(memory.arena, db, scenario);
    REQUIRE(reply.status == 200);
    flatbuffers::Verifier verifier(reply.body.str, reply.body.size);
    REQUIRE(simulation::wire::VerifyNetworkSnapshotBuffer(verifier));
    const auto* root = simulation::wire::GetNetworkSnapshot(reply.body.str);
    CHECK(std::string_view(root->scenario()->c_str(), root->scenario()->size()) ==
        std::string_view((char*)scenario.str, scenario.size));
    bool found_attribute = false, found_null = false;
    for (const auto* column : *root->links_source()->columns())
        if (column->name()->str() == "quoted\"column")
        {
            CHECK(column->values()->Get(0)->string_view() == attribute);
            CHECK(column->present()->Get(0) == 1);
            found_attribute = true;
        }
    for (const auto* column : *root->network_source()->columns())
        if (column->name()->str() == "coordinateReferenceSystem")
        {
            CHECK(column->present()->Get(0) == 0);
            CHECK(column->values()->Get(0)->size() == 0);
            found_null = true;
        }
    CHECK(found_attribute);
    CHECK(found_null);
    CHECK(sqlite3_get_autocommit(db));
    CHECK(str8_match(reply.revision, simulator_network_revision(memory.arena, db), 0));
}

TEST_CASE("Network serialization rejects invalid UTF-8 before publishing a response")
{
    Allocator memory = Allocator::create();
    sqlite3* db = _test_transport_database();
    defer(sqlite3_close(db));
    REQUIRE(sqlite3_exec(db, "UPDATE links SET origid=CAST(x'ff' AS TEXT)", NULL, NULL, NULL) == SQLITE_OK);
    auto reply = simulator_network_reply(memory.arena, db, S("city"));
    CHECK(reply.status == 422);
    CHECK(sqlite3_get_autocommit(db));
}

TEST_CASE("Large network serialization commits one response buffer")
{
    Arena* arena = arena_alloc();
    defer(arena_release(arena));
    sqlite3* db = _test_transport_database();
    defer(sqlite3_close(db));
    REQUIRE(sqlite3_exec(db,
        "ALTER TABLE nodes ADD COLUMN label TEXT;"
        "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<10000) "
        "INSERT INTO nodes(id,x,y,z,label) SELECT 'extra-'||x,'6378137','0','0',printf('%0512d',x) FROM n",
        NULL, NULL, NULL) == SQLITE_OK);
    auto reply = simulator_network_reply(arena, db, S("large"));
    REQUIRE(reply.status == 200);
    REQUIRE(reply.body.size > MB(4));
    // The response has a separate owner; request storage does not hold a copy.
    CHECK(reply.owner);
    CHECK(arena->current->cmt < MB(1));
    flatbuffers::Verifier verifier(reply.body.str, reply.body.size);
    REQUIRE(simulation::wire::VerifyNetworkSnapshotBuffer(verifier));
    CHECK(simulation::wire::GetNetworkSnapshot(reply.body.str)->node_positions()->size() == 10002);
}

// Opt-in timing of real serialization, cache reuse and one client load.
// Set DTCITY_NETWORK_PROBE_DB and run this case with --no-skip.
TEST_CASE("Network response memory probe" * doctest::skip())
{
    Arena* arena = arena_alloc();
    defer(arena_release(arena));
    String8 path = {};
    REQUIRE_FALSE(env_vars_value_get(arena, S("DTCITY_NETWORK_PROBE_DB"), &path, false));
    SimulatorScenarioDatabase database;
    database.initialize();
    defer(database.shutdown());
    const U64 start = os_now_microseconds();
    auto reply = database.network_reply(arena, path, S("probe"));
    const U64 serialized = os_now_microseconds();
    REQUIRE(reply.status == 200);
    auto cached = database.network_reply(arena, path, S("probe"));
    const U64 cache_hit = os_now_microseconds();
    REQUIRE(cached.status == 200);
    CHECK(cached.body.str == reply.body.str);
    simulation::Network network;
    std::string error;
    REQUIRE(network.load(reply.body, error, "probe"));
    const U64 loaded = os_now_microseconds();
    printf("Network FlatBuffer: %llu bytes; nodes: %zu; links: %zu; serialize: %.3f s; cache: %.3f ms; client: %.3f s\n",
        reply.body.size, network.nodes.size(), network.links.size(),
        (serialized - start) / 1e6, (cache_hit - serialized) / 1e3, (loaded - cache_hit) / 1e6);
}

TEST_CASE("Network download preserves stored columns and passes ECEF directly to playback")
{
    Arena* arena = arena_alloc();
    defer(arena_release(arena));
    sqlite3* db = _test_transport_database();
    defer(sqlite3_close(db));
    auto reply = simulator_network_reply(arena, db, S("city \"quoted\""));
    REQUIRE(reply.status == 200);
    const auto* root = simulation::wire::GetNetworkSnapshot(reply.body.str);
    CHECK(root->scenario()->str() == "city \"quoted\"");
    CHECK(root->node_ids()->Get(0)->str() == "9007199254740993");
    bool found_x = false;
    for (const auto* column : *root->nodes_source()->columns())
        if (column->name()->str() == "x")
        {
            CHECK(column->values()->Get(0)->str() == "6378137.0");
            found_x = true;
        }
    CHECK(found_x);
    simulation::Network runtime;
    std::string error;
    REQUIRE(runtime.load(reply.body, error));
    CHECK(runtime.nodes[0].position == glm::dvec3(6378137, 0, 0));
    CHECK(runtime.nodes[1].position == glm::dvec3(6378136.999, 100, 10));
    CHECK(root->origids()->Get(0)->str() == "00042");
    for (const auto* column : *root->links_source()->columns())
        CHECK(column->name()->str() != "osm_way_id");
    String8 before = simulator_network_revision(arena, db);
    REQUIRE(before.size);
    sqlite3_exec(db, "UPDATE links SET freespeed='11'", NULL, NULL, NULL);
    String8 after = simulator_network_revision(arena, db);
    CHECK_FALSE(str8_match(before, after, 0));
    sqlite3_exec(db, "UPDATE links SET \"to\"='missing'", NULL, NULL, NULL);
    CHECK(simulator_network_reply(arena, db, S("city")).status == 422);
    CHECK(simulator_network_reply(arena, NULL, S("missing")).status == 404);
}

TEST_CASE("Network HTTP endpoint requires all three finite ECEF components")
{
    Allocator allocator = Allocator::create();
    sqlite3* db = _test_transport_database();
    defer(sqlite3_close(db));
    for (const char* value : {"NULL", "'nan'", "'inf'", "'not-a-number'"})
    {
        String8 sql = push_str8f(allocator.arena, "UPDATE nodes SET z=%s", value);
        REQUIRE(sqlite3_exec(db, (char*)sql.str, NULL, NULL, NULL) == SQLITE_OK);
        CHECK(simulator_network_reply(allocator.arena, db, S("city")).status == 422);
    }
}

TEST_CASE("Empty topology still delivers nonspatial events")
{
    Arena* arena = arena_alloc();
    defer(arena_release(arena));
    sqlite3* db = NULL;
    REQUIRE(sqlite3_open(":memory:", &db) == SQLITE_OK);
    defer(sqlite3_close(db));
    REQUIRE(sqlite3_exec(db, "CREATE TABLE nodes(id TEXT PRIMARY KEY); CREATE TABLE links(id TEXT PRIMARY KEY);"
        "CREATE TABLE network(record_type TEXT); INSERT INTO network VALUES('network');"
        "CREATE TABLE events(event_id INTEGER,time REAL,event_type TEXT,vehicle_id TEXT,person_id TEXT,"
        "link_id TEXT,relative_position REAL); INSERT INTO events VALUES(1,0,'custom',NULL,NULL,NULL,NULL)",
        NULL, NULL, NULL) == SQLITE_OK);
    auto reply = simulator_network_reply(arena, db, S("empty"));
    REQUIRE(reply.status == 200);
    String8 revision = simulator_network_revision(arena, db);
    simulation::ServerUpdate request = {.name = "empty", .playback = 0, .period = 1};
    request.network_revision.assign((char*)revision.str, revision.size);
    String8 events = simulator_event_window_reply(arena, db, request, 1, revision);
    CHECK(std::string_view((char*)events.str, events.size).find("custom") != std::string_view::npos);
}

TEST_CASE("Event transport retains all types with optional IDs and server joined speed")
{
    Arena* arena = arena_alloc();
    defer(arena_release(arena));
    sqlite3* db = _test_transport_database();
    defer(sqlite3_close(db));
    String8 revision = simulator_network_revision(arena, db);
    simulation::ServerUpdate request = {.name = "city", .playback = 10, .period = 2};
    request.network_revision.assign((char*)revision.str, revision.size);
    for (bool history : {false, true})
    {
        request.replay_from_start = history;
        String8 reply = simulator_event_window_reply(arena, db, request, 42, revision);
        simdjson::ondemand::parser parser;
        simdjson::padded_string json(std::string_view((char*)reply.str, reply.size));
        simdjson::ondemand::document doc;
        REQUIRE(parser.iterate(json).get(doc) == simdjson::SUCCESS);
        simdjson::ondemand::array array;
        REQUIRE(doc["stream"].get_array().get(array) == simdjson::SUCCESS);
        Buffer<simulation::SimulationEvent> events = {};
        REQUIRE(simulation::simulation_stream_events_from_json(arena, array, &events) == simdjson::SUCCESS);
        REQUIRE(events.size == (history ? 5 : 3));
        auto& custom = events[history ? 2 : 0];
        CHECK(str8_match(custom.event_type, S("custom"), 0));
        CHECK_FALSE(custom.has_link_id);
        CHECK_FALSE(custom.has_freeflow_speed);
        auto& leave = events[history ? 3 : 1];
        CHECK(leave.freeflow_speed == 10);
        CHECK(leave.has_relative_position);
        CHECK(leave.relative_position == 1);
        CHECK(str8_match(events[events.size - 1].vehicle_id, S("7_bicycle"), 0));
    }
    request.network_revision = "wrong";
    String8 error = simulator_event_window_reply(arena, db, request, 99, revision);
    CHECK(std::string_view((char*)error.str, error.size).find("network_revision_mismatch") != std::string_view::npos);
}

TEST_CASE("Event transport rejects malformed optional values without replacing output")
{
    const char* invalid[] = {
        R"([{"event_id":1,"time":1,"event_type":"custom","relative_position":2}])",
        R"([{"event_id":1,"time":1,"event_type":"custom","vehicle_id":7}])",
        R"([{"event_id":1,"time":1,"event_type":"custom","freeflow_speed":-1}])",
        R"([{"event_id":2,"time":1,"event_type":"x"},{"event_id":1,"time":1,"event_type":"x"}])"
    };
    Arena* arena = arena_alloc();
    defer(arena_release(arena));
    for (const char* input : invalid)
    {
        simdjson::ondemand::parser parser;
        simdjson::padded_string json{std::string_view(input)};
        simdjson::ondemand::document doc;
        REQUIRE(parser.iterate(json).get(doc) == simdjson::SUCCESS);
        simdjson::ondemand::array array;
        REQUIRE(doc.get_array().get(array) == simdjson::SUCCESS);
        Buffer<simulation::SimulationEvent> events = {};
        String8 error = {};
        CHECK(simulation::simulation_stream_events_from_json(arena, array, &events, &error) != simdjson::SUCCESS);
        CHECK(events.size == 0);
        CHECK(error.size > 0);
        CHECK(std::string_view((char*)error.str, error.size).find("Event ") == 0);
    }
}

TEST_CASE("Event transport retains unresolved link IDs for contextual replay errors")
{
    Allocator memory = Allocator::create();
    simdjson::ondemand::parser parser;
    simdjson::padded_string json{std::string_view(R"([{"event_id":7,"time":1,"event_type":"entered link",
        "vehicle_id":"a","link_id":"missing","freeflow_speed":null}])")};
    simdjson::ondemand::document doc;
    REQUIRE(parser.iterate(json).get(doc) == simdjson::SUCCESS);
    simdjson::ondemand::array array;
    REQUIRE(doc.get_array().get(array) == simdjson::SUCCESS);
    Buffer<simulation::SimulationEvent> events = {};
    REQUIRE(simulation::simulation_stream_events_from_json(memory.arena, array, &events) == simdjson::SUCCESS);
    REQUIRE(events.size == 1);
    CHECK(events[0].has_link_id);
    CHECK_FALSE(events[0].has_freeflow_speed);
    auto network = std::make_shared<simulation::Network>();
    simulation::SnapshotGenerator generator(network);
    auto failure = generator.apply_events({events.data, events.size});
    CHECK(failure.failed);
    CHECK(failure.event_id == 7);
    CHECK(std::string_view((char*)failure.reason.str, failure.reason.size).find("link ID") != std::string::npos);
}

TEST_CASE("Server keeps unresolved links and identifies malformed source events")
{
    Allocator memory = Allocator::create();
    sqlite3* db = _test_transport_database();
    defer(sqlite3_close(db));
    REQUIRE(sqlite3_exec(db, "UPDATE events SET link_id='missing' WHERE event_id=1", NULL, NULL, NULL) == SQLITE_OK);
    simulation::ServerUpdate request = {};
    request.name = "city"; request.playback = 8; request.period = 1;
    auto revision = simulator_network_revision(memory.arena, db);
    request.network_revision.assign((char*)revision.str, revision.size);
    auto reply = simulator_event_window_reply(memory.arena, db, request, 1, revision);
    yyjson_doc* doc = yyjson_read((char*)reply.str, reply.size, 0);
    REQUIRE(doc);
    defer(yyjson_doc_free(doc));
    auto root = yyjson_doc_get_root(doc);
    CHECK_FALSE(yyjson_obj_get(root, "error"));
    auto event = yyjson_arr_get(yyjson_obj_get(root, "stream"), 0);
    REQUIRE(event);
    CHECK(std::string(yyjson_get_str(yyjson_obj_get(event, "link_id"))) == "missing");
    CHECK(yyjson_is_null(yyjson_obj_get(event, "freeflow_speed")));
    REQUIRE(sqlite3_exec(db, "UPDATE events SET relative_position=2 WHERE event_id=1", NULL, NULL, NULL) == SQLITE_OK);
    reply = simulator_event_window_reply(memory.arena, db, request, 2, revision);
    std::string_view response((char*)reply.str, reply.size);
    CHECK(response.find("Event 1 (entered link)") != std::string_view::npos);
    CHECK(response.find("invalid source event fields or movement values") != std::string_view::npos);
}

TEST_CASE("Network task publishes complete topology that outlives the HTTP task and parser")
{
    std::shared_ptr<const simulation::Network> network;
    std::string revision;
    {
        Allocator memory = Allocator::create();
        sqlite3* db = _test_transport_database();
        defer(sqlite3_close(db));
        auto reply = simulator_network_reply(memory.arena, db, S("city"));
        revision.assign((char*)reply.revision.str, reply.revision.size);
        simulation::SimulationNetworkLoadTask task = {};
        task.scenario = push_str8_copy(memory.arena, S("city"));
        auto complete = simulation::_simulation_network_download_complete(memory.arena, NULL, reply.body, &task);
        REQUIRE(complete.successful);
        REQUIRE(task.result);
        network = std::move(task.result);
        MemoryZero(reply.body.str, reply.body.size);
        MemoryZero(task.scenario.str, task.scenario.size);
    }
    CHECK(network->source_snapshot.size > 0);
    CHECK(simulation::wire::NetworkSnapshotBufferHasIdentifier(network->source_snapshot.str));
    CHECK(network->scenario == "city");
    CHECK(network->revision == revision);
    REQUIRE(network->nodes.size() == 2);
    REQUIRE(network->links.size() == 1);
    CHECK(network->node_ids.at("9007199254740993") == 0);
    CHECK(network->link_ids.at("road") == 0);
    CHECK(network->links[0].from == 0);
    CHECK(network->links[0].to == 1);
    CHECK(network->links[0].speed == 10);
    CHECK(network->links[0].origid == "00042");
    CHECK(network->geometry_positions.size == 2);
    REQUIRE(network->geometry_links.size == 1);
    CHECK(network->geometry_links.data[0].origid == "00042");
}

TEST_CASE("Network task rejects invalid envelopes and topology without publishing partial results")
{
    Allocator memory = Allocator::create();
    String8 inputs[] = {
        S("{}"),
        test_network_snapshot(memory.arena, {}, {}, "other"),
        test_network_snapshot(memory.arena, {}, {}, ""),
        test_network_snapshot(memory.arena, {}, {}, "city", ""),
        test_network_snapshot(memory.arena, {}, {}, "city", "r", 1, "Network database unavailable"),
        test_network_snapshot(memory.arena, {{"a", 0, 0, 0}}, {{"road", 0, 1, 1, 1}}),
    };
    for (String8 input : inputs)
    {
        simulation::SimulationNetworkLoadTask task = {};
        task.scenario = S("city");
        auto result = simulation::_simulation_network_download_complete(memory.arena, NULL, input, &task);
        CHECK_FALSE(result.successful);
        CHECK(result.msg.size > 0);
        CHECK_FALSE(task.result);
    }
}

TEST_CASE("Network task accepts empty networks and skips cancelled parsing")
{
    Allocator memory = Allocator::create();
    simulation::SimulationNetworkLoadTask task = {};
    task.scenario = S("city");
    bool cancelled = false;
    SUBCASE("Valid empty network") {}
    SUBCASE("Cancelled before parsing") { cancelled = true; }
    task.cancelled.store(cancelled);
    String8 body = cancelled ? S("invalid bytes") : test_network_snapshot(memory.arena);
    auto result = simulation::_simulation_network_download_complete(memory.arena, NULL, body, &task);
    CHECK(result.successful);
    CHECK((bool)task.result == !cancelled);
    if (task.result)
    {
        CHECK(task.result->nodes.empty());
        CHECK(task.result->links.empty());
        CHECK(task.result->revision == "r");
    }
}

TEST_CASE("Metadata parses per-scenario ranges and owns names")
{
    simulation::SimulationMetadata metadata;
    {
        simdjson::ondemand::parser parser;
        simdjson::padded_string json{std::string_view(R"({"scenarios":[{"name":"one","timestamp_start":1,"timestamp_end":2},
            {"name":"two","timestamp_start":100,"timestamp_end":200,"error":"unavailable"}]})")};
        simdjson::ondemand::document doc;
        REQUIRE(parser.iterate(json).get(doc) == simdjson::SUCCESS);
        simdjson::ondemand::object object;
        REQUIRE(doc.get_object().get(object) == simdjson::SUCCESS);
        REQUIRE(simulation::simulation_metadata_from_json(object, &metadata) == simdjson::SUCCESS);
    }
    REQUIRE(metadata.scenarios.size() == 2);
    CHECK(metadata.scenarios[0].timestamp_start == 1);
    CHECK(metadata.scenarios[1].timestamp_end == 200);
    CHECK(metadata.scenarios[1].error == "unavailable");
}

TEST_CASE("Invalid metadata leaves the previous metadata intact")
{
    const char* inputs[] = {
        R"({})", R"({"scenarios":["old format"]})",
        R"({"scenarios":[{"name":"x","timestamp_start":0}]})",
        R"({"scenarios":[{"name":"x","timestamp_start":0,"timestamp_end":1,"error":3}]})"
    };
    for (const char* input : inputs)
    {
        simulation::SimulationMetadata metadata;
        metadata.scenarios.push_back({.name = "keep", .timestamp_start = 1, .timestamp_end = 2});
        simdjson::ondemand::parser parser;
        simdjson::padded_string json{std::string_view(input)};
        simdjson::ondemand::document doc;
        REQUIRE(parser.iterate(json).get(doc) == simdjson::SUCCESS);
        simdjson::ondemand::object object;
        REQUIRE(doc.get_object().get(object) == simdjson::SUCCESS);
        CHECK(simulation::simulation_metadata_from_json(object, &metadata) != simdjson::SUCCESS);
        REQUIRE(metadata.scenarios.size() == 1);
        CHECK(metadata.scenarios[0].name == "keep");
    }
}

TEST_CASE("Network setup encodes names and reports rejected scheduling without waiting")
{
    async::ThreadPool stopped = {};
    auto* task = simulation::simulation_network_download_start(&stopped, S("a /%name"), 1, S("http://localhost:8080"));
    REQUIRE(task);
    CHECK(str8_match(task->http_ext->first_http_info->http_path,
                     S("http://localhost:8080/scenarios/a%20%2F%25name/network"), 0));
    auto completed = async::async_task_take_completed(task);
    REQUIRE(completed);
    CHECK(completed->error);
    Allocator allocator = Allocator::create();
    simulation::Transport client;
    client.setup(&stopped, S("city"));
    auto result = client.update(allocator.arena);
    CHECK(client.setup_state == simulation::Transport::SetupState::Failed);
    CHECK(has_flag(result.update_type, simulation::Transport::UpdateType::SetupFailure));
    CHECK_FALSE(result.network);
    CHECK(result.error.size > 0);
}

TEST_CASE("Client setup polls while disconnected and retires stale downloads safely")
{
    Allocator allocator = Allocator::create();
    Arena* arena = allocator.arena;
    auto* pool = async::thread_pool_create(arena, 2, 128, 128);
    defer(async::thread_pool_destroy(pool));
    String8 root = str8_path_from_str8_list(arena, {os_get_process_info()->binary_path, S("network-download-test")});
    REQUIRE(os_make_directory(root));
    defer(os_delete_directory_at_path(root));
    String8 scenarios = str8_path_from_str8_list(arena, {root, S("scenarios")});
    REQUIRE(os_make_directory(scenarios));
    defer(os_delete_directory_at_path(scenarios));
    String8 folder = str8_path_from_str8_list(arena, {scenarios, S("city")});
    REQUIRE(os_make_directory(folder));
    defer(os_delete_directory_at_path(folder));
    String8 file = str8_path_from_str8_list(arena, {folder, S("network")});
    defer(os_delete_file_at_path(file));
    sqlite3* db = _test_transport_database();
    defer(sqlite3_close(db));
    auto response = simulator_network_reply(arena, db, S("city"));
    REQUIRE(os_write_data_to_file_path(file, response.body));
    String8 url = push_str8f(arena, "file:///%.*s", str8_varg(root));
    for (U64 i = 0; i < url.size; ++i) if (url.str[i] == '\\') url.str[i] = '/';
    std::shared_ptr<const simulation::Network> owned;
    {
        simulation::Transport client;
        client.setup(pool, S("obsolete"), url);
        client.setup(pool, S("city"), url);
        U64 deadline = os_now_microseconds() + 5'000'000;
        while (client.setup_state == simulation::Transport::SetupState::Loading && os_now_microseconds() < deadline)
        {
            auto update = client.update(arena);
            if (has_flag(update.update_type, simulation::Transport::UpdateType::Network))
            {
                REQUIRE(update.network);
                CHECK(update.network->scenario == "city");
                CHECK(update.setup_generation == 2);
                owned = std::move(update.network);
            }
        }
        REQUIRE(client.setup_state == simulation::Transport::SetupState::Ready);
        REQUIRE(owned);
        // Client destruction during a fresh download must not wait or free worker state.
        client.setup(pool, S("city"), url);
    }
    CHECK(owned->source_snapshot.size > 0);
    CHECK(simulation::wire::NetworkSnapshotBufferHasIdentifier(owned->source_snapshot.str));
    CHECK(owned->nodes.size() == 2);
    CHECK(owned->links.size() == 1);
}

// Run through test_metadata_reconnect.py, which owns an isolated loopback server.
TEST_CASE("Scenario discovery survives rejected handshakes and reconnects" * doctest::skip())
{
    Allocator allocator = Allocator::create();
    String8 url = {};
    String8 prefix = S("DTCITY_TEST_WEBSOCKET_URL=");
    for (String8Node* variable = os_get_process_info()->environment.first; variable; variable = variable->next)
        if (str8_match(str8_prefix(variable->string, prefix.size), prefix, 0))
            url = str8_skip(variable->string, prefix.size);
    REQUIRE(url.size);
    simulation::Transport client;
    REQUIRE(client.connect(url).type == simulation::SimulationErrorType::Success);
    // A startup request is lost when the fixture rejects the first handshake.
    client.metadata_request();
    U32 replies = 0;
    U64 deadline = os_now_microseconds() + 10'000'000;
    while (replies < 2 && os_now_microseconds() < deadline)
    {
        auto update = client.update(allocator.arena);
        if (has_flag(update.update_type, simulation::Transport::UpdateType::Metadata))
        {
            REQUIRE(update.metadata.scenarios.size() == 1);
            CHECK(update.metadata.scenarios[0].name == (replies ? "reconnected" : "connected"));
            ++replies;
            // Acknowledge the first reply before the fixture interrupts TCP.
            if (replies == 1) client.metadata_request();
        }
        arena_clear(allocator.arena);
    }
    CHECK(replies == 2);
}

static sqlite3*
_test_transport_database()
{
    sqlite3* db = NULL;
    REQUIRE(sqlite3_open(":memory:", &db) == SQLITE_OK);
    REQUIRE(sqlite3_exec(db, transport_fixture, NULL, NULL, NULL) == SQLITE_OK);
    return db;
}
