#include "../test_inc.hpp"
#include "test_transport.hpp"
#include "../../simulator/scenario_database.hpp"

TEST_CASE("Scenario database reuses setup validation and invalidates changed networks")
{
    Allocator memory = Allocator::create();
    String8 path = str8_path_from_str8_list(memory.arena,
        {os_get_process_info()->binary_path, S("test-revision-cache.sqlite")});
    defer(os_delete_file_at_path(path));
    sqlite3* writer = NULL;
    REQUIRE(sqlite3_open((char*)path.str, &writer) == SQLITE_OK);
    defer(sqlite3_close(writer));
    REQUIRE(sqlite3_exec(writer, transport_fixture, NULL, NULL, NULL) == SQLITE_OK);
    // Large enough to make a full network traversal exceed the progress budget.
    REQUIRE(sqlite3_exec(writer,
        "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<2000) "
        "INSERT INTO nodes SELECT 'extra-'||x,'6378137','0','0' FROM n;"
        "CREATE INDEX events_time ON events(time,event_id)", NULL, NULL, NULL) == SQLITE_OK);
    SUBCASE("rollback journal") {}
    SUBCASE("WAL commits")
    {
        REQUIRE(sqlite3_exec(writer, "PRAGMA journal_mode=WAL", NULL, NULL, NULL) == SQLITE_OK);
    }

    SimulatorScenarioDatabase database;
    database.initialize();
    defer(database.shutdown());
    auto network = database.network_reply(memory.arena, path, S("city"));
    REQUIRE(network.status == 200);
    auto repeated = database.network_reply(memory.arena, path, S("city"));
    CHECK(repeated.owner == network.owner);
    CHECK(repeated.body.str == network.body.str);
    CHECK(repeated.revision.str == network.revision.str);
    flatbuffers::Verifier network_verifier(network.body.str, network.body.size);
    REQUIRE(simulation::wire::VerifyNetworkSnapshotBuffer(network_verifier));
    simulation::ServerUpdate request = {.name = "city", .playback = 10, .period = 2};
    request.network_revision.assign((char*)network.revision.str, network.revision.size);
    auto cancel = +[](void*) -> int { return 1; };
    for (U64 id = 1; id <= 2; ++id)
    {
        // Warm requests must finish before even the first 1000-op callback.
        String8 reply = database.event_reply(memory.arena, path, request, id, cancel);
        yyjson_doc* doc = yyjson_read((char*)reply.str, reply.size, 0);
        REQUIRE(doc);
        defer(yyjson_doc_free(doc));
        CHECK_FALSE(yyjson_obj_get(yyjson_doc_get_root(doc), "error"));
        CHECK(yyjson_arr_size(yyjson_obj_get(yyjson_doc_get_root(doc), "stream")) == 3);
    }

    REQUIRE(sqlite3_exec(writer, "UPDATE links SET freespeed='11'", NULL, NULL, NULL) == SQLITE_OK);
    String8 changed = database.event_reply(memory.arena, path, request, 3);
    CHECK(std::string_view((char*)changed.str, changed.size).find("network_revision_mismatch") != std::string_view::npos);
    auto fresh = database.network_reply(memory.arena, path, S("city"));
    REQUIRE(fresh.status == 200);
    CHECK_FALSE(str8_match(network.revision, fresh.revision, 0));
    CHECK(fresh.owner != network.owner);
    CHECK(simulation::wire::GetNetworkSnapshot(network.body.str)->links()->Get(0)->freespeed() == 10);
    CHECK(simulation::wire::GetNetworkSnapshot(fresh.body.str)->links()->Get(0)->freespeed() == 11);
    request.network_revision.assign((char*)fresh.revision.str, fresh.revision.size);

    // Explicit UI reload must discard the cached validation, too.
    database.invalidate();
    String8 cancelled = database.event_reply(memory.arena, path, request, 4, cancel);
    CHECK(std::string_view((char*)cancelled.str, cancelled.size).find("invalid_network") != std::string_view::npos);
    CHECK(database.network_reply(memory.arena, path, S("city")).status == 200);
    REQUIRE(sqlite3_exec(writer, "UPDATE links SET \"to\"='missing'", NULL, NULL, NULL) == SQLITE_OK);
    auto invalid = database.network_reply(memory.arena, path, S("city"));
    REQUIRE(invalid.status == 422);
    flatbuffers::Verifier invalid_verifier(invalid.body.str, invalid.body.size);
    REQUIRE(simulation::wire::VerifyNetworkSnapshotBuffer(invalid_verifier));
    CHECK(simulation::wire::GetNetworkSnapshot(invalid.body.str)->error()->str() == "invalid_network");
}

TEST_CASE("Scenario database switches connections without reusing another network revision")
{
    Allocator memory = Allocator::create();
    String8 paths[2] = {};
    defer(for (String8 path : paths) { os_delete_file_at_path(path); });
    for (U32 i = 0; i < 2; ++i)
    {
        paths[i] = str8_path_from_str8_list(memory.arena,
            {os_get_process_info()->binary_path, push_str8f(memory.arena, "test-network-switch-%u.sqlite", i)});
        sqlite3* writer = NULL;
        REQUIRE(sqlite3_open((char*)paths[i].str, &writer) == SQLITE_OK);
        defer(sqlite3_close(writer));
        REQUIRE(sqlite3_exec(writer, transport_fixture, NULL, NULL, NULL) == SQLITE_OK);
        if (i == 1) REQUIRE(sqlite3_exec(writer, "UPDATE links SET freespeed='20'", NULL, NULL, NULL) == SQLITE_OK);
    }
    SimulatorScenarioDatabase database;
    database.initialize();
    defer(database.shutdown());
    auto first = database.network_reply(memory.arena, paths[0], S("first"));
    auto second = database.network_reply(memory.arena, paths[1], S("second"));
    REQUIRE(first.status == 200);
    REQUIRE(second.status == 200);
    CHECK_FALSE(str8_match(first.revision, second.revision, 0));
    CHECK(simulation::wire::GetNetworkSnapshot(first.body.str)->scenario()->str() == "first");
    CHECK(simulation::wire::GetNetworkSnapshot(second.body.str)->scenario()->str() == "second");
    simulation::ServerUpdate request = {.name = "first", .playback = 8, .period = 1};
    request.network_revision.assign((char*)second.revision.str, second.revision.size);
    String8 wrong = database.event_reply(memory.arena, paths[0], request, 1);
    CHECK(std::string_view((char*)wrong.str, wrong.size).find("network_revision_mismatch") != std::string_view::npos);
    request.network_revision.assign((char*)first.revision.str, first.revision.size);
    String8 reply = database.event_reply(memory.arena, paths[0], request, 2);
    yyjson_doc* doc = yyjson_read((char*)reply.str, reply.size, 0);
    REQUIRE(doc);
    defer(yyjson_doc_free(doc));
    auto* events = yyjson_obj_get(yyjson_doc_get_root(doc), "stream");
    REQUIRE(yyjson_arr_size(events) == 1);
    CHECK(yyjson_get_real(yyjson_obj_get(yyjson_arr_get(events, 0), "freeflow_speed")) == 10);
}

TEST_CASE("Scenario network cache retains replies across aliases and explicit reload")
{
    Allocator memory = Allocator::create();
    String8 path = str8_path_from_str8_list(memory.arena,
        {os_get_process_info()->binary_path, S("test-network-owner.sqlite")});
    defer(os_delete_file_at_path(path));
    sqlite3* writer = NULL;
    REQUIRE(sqlite3_open((char*)path.str, &writer) == SQLITE_OK);
    defer(sqlite3_close(writer));
    REQUIRE(sqlite3_exec(writer, transport_fixture, NULL, NULL, NULL) == SQLITE_OK);
    SimulatorScenarioDatabase database;
    database.initialize();
    defer(database.shutdown());
    auto first = database.network_reply(memory.arena, path, S("first"));
    REQUIRE(first.status == 200);
    auto alias = database.network_reply(memory.arena, path, S("alias"));
    REQUIRE(alias.status == 200);
    CHECK(alias.owner != first.owner);
    CHECK(str8_match(alias.revision, first.revision, 0));
    CHECK(simulation::wire::GetNetworkSnapshot(alias.body.str)->scenario()->str() == "alias");
    CHECK(simulation::wire::GetNetworkSnapshot(first.body.str)->scenario()->str() == "first");
    database.invalidate();
    auto reloaded = database.network_reply(memory.arena, path, S("alias"));
    REQUIRE(reloaded.status == 200);
    CHECK(reloaded.owner != alias.owner);
    CHECK(simulation::wire::GetNetworkSnapshot(alias.body.str)->links()->Get(0)->freespeed() == 10);
    auto missing = database.network_reply(memory.arena, {}, S("missing"));
    REQUIRE(missing.status == 404);
    flatbuffers::Verifier verifier(missing.body.str, missing.body.size);
    REQUIRE(simulation::wire::VerifyNetworkSnapshotBuffer(verifier));
    CHECK(simulation::wire::GetNetworkSnapshot(missing.body.str)->error()->str() == "unknown_scenario");
}

TEST_CASE("Network wire preserves optional accessibility text and score states")
{
    Allocator memory = Allocator::create();
    sqlite3* db = _test_transport_database();
    defer(sqlite3_close(db));
    REQUIRE(sqlite3_exec(db,
        "ALTER TABLE links ADD COLUMN accessibility TEXT;"
        "INSERT INTO links SELECT 'empty',\"from\",\"to\",length,freespeed,origid,'' FROM links WHERE id='road';"
        "INSERT INTO links SELECT 'nan',\"from\",\"to\",length,freespeed,origid,'NaN' FROM links WHERE id='road';"
        "INSERT INTO links SELECT 'inf',\"from\",\"to\",length,freespeed,origid,'inf' FROM links WHERE id='road';"
        "INSERT INTO links SELECT 'over',\"from\",\"to\",length,freespeed,origid,'1.1' FROM links WHERE id='road';"
        "INSERT INTO links SELECT 'negative',\"from\",\"to\",length,freespeed,origid,'-0.1' FROM links WHERE id='road';"
        "INSERT INTO links SELECT 'missing',\"from\",\"to\",length,freespeed,origid,NULL FROM links WHERE id='road';"
        "INSERT INTO links SELECT 'zero',\"from\",\"to\",length,freespeed,origid,'0' FROM links WHERE id='road';"
        "INSERT INTO links SELECT 'valid',\"from\",\"to\",length,freespeed,origid,'0.7500' FROM links WHERE id='road';",
        NULL, NULL, NULL) == SQLITE_OK);
    String8 revision = simulator_network_revision(memory.arena, db);
    SimulatorNetworkReply reply = {};
    {
        Allocator request_memory = Allocator::create();
        reply = simulator_network_reply(request_memory.arena, db, S("scores"));
    }
    REQUIRE(reply.status == 200);
    CHECK(str8_match(reply.revision, revision, 0));
    flatbuffers::Verifier verifier(reply.body.str, reply.body.size);
    REQUIRE(simulation::wire::VerifyNetworkSnapshotBuffer(verifier));
    auto* network = simulation::wire::GetNetworkSnapshot(reply.body.str);
    REQUIRE(network->links()->size() == 9);
    const simulation::wire::AttributeColumn* scores = NULL;
    for (auto* column : *network->links_source()->columns())
        if (column->name()->string_view() == "accessibility") scores = column;
    REQUIRE(scores);
    const char* identities[] = {"empty", "inf", "missing", "nan", "negative", "over", "road", "valid", "zero"};
    const char* source[] = {"", "inf", NULL, "NaN", "-0.1", "1.1", NULL, "0.7500", "0"};
    using ScoreState = simulation::wire::AccessibilityState;
    ScoreState states[] = {ScoreState::Invalid, ScoreState::Invalid, ScoreState::Missing, ScoreState::Invalid,
        ScoreState::Invalid, ScoreState::Invalid, ScoreState::Missing, ScoreState::Valid, ScoreState::Valid};
    for (U32 index = 0; index < ArrayCount(identities); ++index)
    {
        CHECK(network->link_ids()->Get(index)->string_view() == identities[index]);
        CHECK(network->links()->Get(index)->accessibility_state() == states[index]);
        CHECK(scores->present()->Get(index) == (source[index] ? 1 : 0));
        CHECK(scores->values()->Get(index)->string_view() == (source[index] ? source[index] : ""));
    }
    CHECK(network->links()->Get(7)->accessibility() == 0.75);
    CHECK(network->links()->Get(8)->accessibility() == 0);

    // A NUL inside a numeric source string must not hide trailing invalid text.
    REQUIRE(sqlite3_exec(db, "UPDATE links SET freespeed=CAST(x'31300078' AS TEXT)", NULL, NULL, NULL) == SQLITE_OK);
    CHECK(simulator_network_reply(memory.arena, db, S("scores")).status == 422);
    CHECK(simulator_network_revision(memory.arena, db).size == 0);
}

TEST_CASE("Network source text rejects invalid Unicode encodings")
{
    Allocator memory = Allocator::create();
    sqlite3* db = _test_transport_database();
    defer(sqlite3_close(db));
    const char* invalid[] = {"ff", "c080", "eda080", "f4908080", "c2", "e282", "f09f9a"};
    for (const char* bytes : invalid)
    {
        String8 update = push_str8f(memory.arena, "UPDATE links SET origid=CAST(x'%s' AS TEXT)", bytes);
        REQUIRE(sqlite3_exec(db, (const char*)update.str, NULL, NULL, NULL) == SQLITE_OK);
        CHECK(simulator_network_reply(memory.arena, db, S("unicode")).status == 422);
    }
    const char* valid[] = {"c3a6", "e282ac", "f09f9a8c"};
    for (const char* bytes : valid)
    {
        String8 update = push_str8f(memory.arena, "UPDATE links SET origid=CAST(x'%s' AS TEXT)", bytes);
        REQUIRE(sqlite3_exec(db, (const char*)update.str, NULL, NULL, NULL) == SQLITE_OK);
        CHECK(simulator_network_reply(memory.arena, db, S("unicode")).status == 200);
    }
}

TEST_CASE("Ordinary event windows seek past the event prefix and preserve boundaries")
{
    Allocator memory = Allocator::create();
    sqlite3* db = _test_transport_database();
    defer(sqlite3_close(db));
    REQUIRE(sqlite3_exec(db,
        "DELETE FROM events; CREATE INDEX events_time ON events(time,event_id);"
        "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<50000) "
        "INSERT INTO events(event_id,time,event_type) SELECT x,x,'custom' FROM n;"
        "INSERT INTO events(event_id,time,event_type) VALUES(50001,49999,'custom')",
        NULL, NULL, NULL) == SQLITE_OK);
    SUBCASE("joined freespeed") {}
    SUBCASE("empty links without freespeed")
    {
        REQUIRE(sqlite3_exec(db, "DROP TABLE links; CREATE TABLE links(id TEXT PRIMARY KEY)",
                            NULL, NULL, NULL) == SQLITE_OK);
    }
    String8 revision = simulator_network_revision(memory.arena, db);
    simulation::ServerUpdate request = {.name = "city", .playback = 49999, .period = 1};
    request.network_revision.assign((char*)revision.str, revision.size);
    // The old OR predicate scans 49,998 unrelated rows and gets interrupted.
    sqlite3_progress_handler(db, 1000, +[](void*) -> int { return 1; }, NULL);
    defer(sqlite3_progress_handler(db, 0, NULL, NULL));
    String8 reply = simulator_event_window_reply(memory.arena, db, request, 1, revision);
    yyjson_doc* doc = yyjson_read((char*)reply.str, reply.size, 0);
    REQUIRE(doc);
    defer(yyjson_doc_free(doc));
    auto* events = yyjson_obj_get(yyjson_doc_get_root(doc), "stream");
    REQUIRE(yyjson_arr_size(events) == 2);
    CHECK(yyjson_get_sint(yyjson_obj_get(yyjson_arr_get(events, 0), "event_id")) == 49999);
    CHECK(yyjson_get_sint(yyjson_obj_get(yyjson_arr_get(events, 1), "event_id")) == 50001);
    sqlite3_progress_handler(db, 0, NULL, NULL);
    request.replay_from_start = true;
    reply = simulator_event_window_reply(memory.arena, db, request, 2, revision);
    yyjson_doc* history = yyjson_read((char*)reply.str, reply.size, 0);
    REQUIRE(history);
    defer(yyjson_doc_free(history));
    CHECK(yyjson_arr_size(yyjson_obj_get(yyjson_doc_get_root(history), "stream")) == 50000);
}
