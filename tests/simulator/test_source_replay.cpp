#include "simulation/source_replay.hpp"
#include "third_party/doctest/doctest.h"
#include "network_fixture.hpp"
#include <limits>

namespace
{
static std::shared_ptr<simulation::Network> _test_source_network();
static simulation::ReplayError _test_source_apply(simulation::SnapshotGenerator& generator, const simulation::SimulationEvent& event);
static simulation::SimulationEvent _test_source_event(S64 order, F64 time, String8 type, String8 vehicle, String8 person = {});

TEST_CASE("Network loading retains exact IDs and consumes ECEF without conversion")
{
    simulation::Network network;
    std::string error;
    {
        Allocator input = Allocator::create();
        String8 snapshot = test_network_snapshot(input.arena,
            {{"0001", 6378147, 0, 0}, {"9007199254740993", 6378137, 100, -20}}, {{"road", 0, 1, 100, 10}});
        REQUIRE(network.load(snapshot, error));
        CHECK(network.source_snapshot.str != snapshot.str);
        CHECK(str8_match(network.source_snapshot, snapshot, 0));
        CHECK(reinterpret_cast<uintptr_t>(network.source_snapshot.str) % 8 == 0);
        MemoryZero(snapshot.str, snapshot.size);
    }
    // IDs must remain readable after the original HTTP-style buffer is released.
    CHECK(network.nodes[0].position == glm::dvec3(6378147, 0, 0));
    CHECK(network.nodes[1].position == glm::dvec3(6378137, 100, -20));
    CHECK(network.node_ids.count("0001") == 1);
    CHECK(network.node_ids.count("1") == 0);
    CHECK(network.nodes[1].id == "9007199254740993");
    CHECK(network.links[0].id == "road");
    CHECK(network.scenario == "city");
    CHECK(network.revision == "r");
    Allocator input = Allocator::create();
    simulation::Network empty;
    CHECK(empty.load(test_network_snapshot(input.arena), error));
}

TEST_CASE("Accessibility validates optional scores without losing replay links")
{
    simulation::Network network;
    std::string error;
    Allocator input = Allocator::create();
    using simulation::wire::AccessibilityState;
    String8 snapshot = test_network_snapshot(input.arena, {{"a", 1, 2, 3}, {"b", 4, 5, 6}}, {
        {"missing", 0, 1, 3, 1},
        {"null", 0, 1, 3, 1},
        {"zero", 0, 1, 3, 1, "00042", 0, AccessibilityState::Valid},
        {"one", 1, 0, 3, 1, "00042", 1, AccessibilityState::Valid},
        {"numeric", 0, 1, 3, 1, "", 0.5, AccessibilityState::Valid},
        {"fraction", 0, 1, 3, 1, "", 0.4296, AccessibilityState::Valid},
        {"text", 0, 1, 3, 1, "", 0, AccessibilityState::Invalid},
        {"nan", 0, 1, 3, 1, "", std::numeric_limits<F64>::quiet_NaN(), AccessibilityState::Valid},
        {"infinity", 0, 1, 3, 1, "", std::numeric_limits<F64>::infinity(), AccessibilityState::Valid},
        {"negative", 0, 1, 3, 1, "", -0.1, AccessibilityState::Valid},
        {"large", 0, 1, 3, 1, "", 1.1, AccessibilityState::Valid},
        {"empty", 0, 1, 3, 1, "", 0, AccessibilityState::Invalid},
        {"boolean", 0, 1, 3, 1, "", 0, AccessibilityState::Invalid}});
    REQUIRE(network.load(snapshot, error));
    REQUIRE(network.links.size() == 13);
    CHECK(error.empty());
    CHECK(network.accessibility_diagnostics.missing_count == 2);
    CHECK(network.accessibility_diagnostics.invalid_count == 7);
    CHECK(network.accessibility_diagnostics.first_invalid_link_id == "text");
    for (U32 index = 0; index < network.links.size(); ++index)
    {
        CAPTURE(index);
        CHECK(network.links[index].has_accessibility == (index >= 2 && index <= 5));
        CHECK(network.link_ids.count(network.links[index].id) == 1);
    }
    CHECK(network.links[2].accessibility == 0);
    CHECK(network.links[3].accessibility == 1);
    CHECK(network.links[4].accessibility == 0.5);
    CHECK(network.links[5].accessibility == doctest::Approx(0.4296));
    REQUIRE(network.geometry_positions.size == 2);
    REQUIRE(network.geometry_links.size == network.links.size());
    CHECK(network.geometry_positions[0] == glm::dvec3(1, 2, 3));
    CHECK(network.geometry_links[2].origid == "00042");
    CHECK(network.geometry_links[2].has_accessibility);
    CHECK(network.geometry_links[2].accessibility == 0);
    CHECK(network.geometry_links[3].from_node == 1);
    CHECK(network.geometry_links[3].to_node == 0);
    CHECK_FALSE(network.geometry_links[6].has_accessibility);
}

TEST_CASE("Queue progress uses declared distance and scales visual spacing")
{
    F64 limit = 200;
    CHECK(simulation::simulation_queue_distance(200, 100, 7.5, 50, 0, 0, 10, &limit) == 200);
    CHECK(simulation::simulation_queue_distance(200, 100, 7.5, 50, 0, 0, 10, &limit) == 185);
    CHECK(simulation::simulation_queue_distance(200, 100, 7.5, 50, 0, 0, 10, &limit) == 170);
    limit = 100;
    CHECK(simulation::simulation_queue_distance(100, 100, 7.5, 0, 10, 0.25, 10, &limit) == 25);
    limit = 100;
    CHECK(simulation::simulation_queue_distance(100, 100, 7.5, 50, 0, 0.25, 0, &limit) == 25);
}

TEST_CASE("Source queues preserve FIFO release nonhead residents and bound overflow")
{
    auto network = _test_source_network();
    simulation::SnapshotGenerator replay(network, 7.5);
    Allocator frames = Allocator::create();
    _test_source_apply(replay, _test_source_event(1, 0, S("entered link"), S("7")));
    _test_source_apply(replay, _test_source_event(2, 0, S("entered link"), S("7_bicycle")));
    _test_source_apply(replay, _test_source_event(3, 0, S("entered link"), S("007")));
    auto frame = replay.evaluate(frames.arena, 50);
    REQUIRE(frame.size == 3);
    CHECK(frame.data[0].ecef_coord_cur.x == 100);
    CHECK(frame.data[1].ecef_coord_cur.x == 92.5);
    CHECK(frame.data[2].ecef_coord_cur.x == 85);
    _test_source_apply(replay, _test_source_event(4, 51, S("vehicle leaves traffic"), S("7_bicycle")));
    frame = replay.evaluate(frames.arena, 52);
    REQUIRE(frame.size == 2);
    CHECK(frame.data[1].ecef_coord_cur.x == 92.5);
    _test_source_apply(replay, _test_source_event(5, 52, S("left link"), S("7")));
    frame = replay.evaluate(frames.arena, 52);
    CHECK(frame.data[1].ecef_coord_cur.x == 100);
    _test_source_apply(replay, _test_source_event(6, 53, S("entered link"), S("7")));
    CHECK(replay.get_state().residents[1].count == 2);
    frame = replay.evaluate(frames.arena, 53);
    CHECK(frame.data[0].ecef_coord_cur.x == 0);
    CHECK(replay.get_state().vehicle_ids.size() == 3);
    _test_source_apply(replay, _test_source_event(7, 54, S("personMoney"), S("007")));
    CHECK(replay.get_state().residents[1].count == 2);
}

TEST_CASE("Partial traffic entries remain unpositioned until a source position exists")
{
    auto network = _test_source_network();
    simulation::SnapshotGenerator replay(network, 7.5);
    Allocator frames = Allocator::create();
    auto event = _test_source_event(1, 0, S("vehicle enters traffic"), S("a"));
    _test_source_apply(replay, event);
    CHECK(replay.evaluate(frames.arena, 10).size == 0);
    CHECK(replay.get_state().residents[1].count == 0);
    event.event_id = 2; event.has_relative_position = true; event.relative_position = 0.5;
    _test_source_apply(replay, event);
    auto frame = replay.evaluate(frames.arena, 0);
    REQUIRE(frame.size == 1);
    CHECK(frame.data[0].ecef_coord_cur.x == 50);
    auto handle = frame.data[0].handle;
    _test_source_apply(replay, _test_source_event(3, 1, S("vehicle leaves traffic"), S("a")));
    _test_source_apply(replay, _test_source_event(4, 2, S("entered link"), S("a")));
    frame = replay.evaluate(frames.arena, 2);
    CHECK(frame.data[0].handle.idx == handle.idx);
    CHECK(frame.data[0].handle.gen_id != handle.gen_id);
}

TEST_CASE("Person state does not create duplicate vehicles or merge equal identities")
{
    auto network = _test_source_network();
    simulation::SnapshotGenerator replay(network, 7.5);
    _test_source_apply(replay, _test_source_event(1, 0, S("departure"), {}, S("7")));
    CHECK(replay.get_state().people[1].state == simulation::PersonState::Waiting);
    CHECK(replay.get_state().residents[1].waiting_count == 1);
    _test_source_apply(replay, _test_source_event(2, 1, S("vehicle enters traffic"), S("7"), S("7")));
    CHECK(replay.get_state().people[1].state == simulation::PersonState::Travelling);
    CHECK(replay.get_state().residents[1].waiting_count == 0);
    CHECK(replay.get_state().vehicles[1].driver == 1);
    _test_source_apply(replay, _test_source_event(3, 2, S("PersonEntersVehicle"), S("7"), S("passenger")));
    CHECK(replay.get_state().people[2].boarded_vehicle == 1);
    CHECK(replay.get_state().vehicles[1].driver == 1);
    CHECK(replay.get_state().vehicles.size() == 2);
    _test_source_apply(replay, _test_source_event(4, 3, S("PersonLeavesVehicle"), S("7"), S("passenger")));
    CHECK(replay.get_state().people[2].boarded_vehicle == 0);
    _test_source_apply(replay, _test_source_event(5, 4, S("arrival"), {}, S("7")));
    CHECK(replay.get_state().residents[1].parked_first == 1);
    _test_source_apply(replay, _test_source_event(6, 5, S("actstart"), {}, S("7")));
    CHECK(replay.get_state().residents[1].parked_last == 1);
    CHECK(replay.get_state().residents[1].parked_count == 1);
    _test_source_apply(replay, _test_source_event(7, 6, S("stuckAndAbort"), {}, S("7")));
    CHECK(replay.get_state().residents[1].parked_first == 0);
    CHECK(replay.get_state().residents[1].parked_count == 0);
    CHECK(replay.get_state().people[1].state == simulation::PersonState::Stuck);
}

TEST_CASE("Different frame rates and event batches produce identical queue positions")
{
    auto network = _test_source_network();
    simulation::SnapshotGenerator continuous(network, 7.5), batched(network, 7.5);
    simulation::SimulationEvent events[] = {
        _test_source_event(1, 0, S("entered link"), S("a")),
        _test_source_event(2, 1, S("entered link"), S("b")),
        _test_source_event(3, 3, S("personMoney"), S("a")),
        _test_source_event(4, 7, S("left link"), S("a")),
        _test_source_event(5, 7, S("vehicle leaves traffic"), S("a"))};
    Allocator frames = Allocator::create();
    for (auto& event : events)
    {
        _test_source_apply(continuous, event);
        continuous.evaluate(frames.arena, event.time);

    }
    REQUIRE_FALSE(batched.apply_events({events, ArrayCount(events)}).failed);
    auto a = continuous.evaluate(frames.arena, 20), b = batched.evaluate(frames.arena, 20);
    REQUIRE(a.size == b.size);
    CHECK(a.data[0].ecef_coord_cur == b.data[0].ecef_coord_cur);
}

TEST_CASE("Network rejects nonfinite ECEF coordinates and malformed topology")
{
    Allocator input = Allocator::create();
    std::string error;
    const F64 nan = std::numeric_limits<F64>::quiet_NaN();
    const F64 infinity = std::numeric_limits<F64>::infinity();
    for (String8 snapshot : {
        test_network_snapshot(input.arena, {{"a", 1, 2, nan}}),
        test_network_snapshot(input.arena, {{"a", infinity, 2, 3}}),
        test_network_snapshot(input.arena, {{"", 1, 2, 3}}),
        test_network_snapshot(input.arena, {{"a", 1, 2, 3}, {"a", 1, 2, 3}}),
        test_network_snapshot(input.arena, {{"a", 1, 2, 3}}, {{"r", 0, 1, 1, 1}}),
        test_network_snapshot(input.arena, {{"a", 1, 2, 3}}, {{"", 0, 0, 1, 1}}),
        test_network_snapshot(input.arena, {{"a", 1, 2, 3}}, {{"r", 0, 0, -1, 1}}),
        test_network_snapshot(input.arena, {{"a", 1, 2, 3}}, {{"r", 0, 0, 1, nan}}),
        test_network_snapshot(input.arena, {{"a", 1, 2, 3}}, {{"r", 0, 0, 1, 1}, {"r", 0, 0, 1, 1}})})
    {
        simulation::Network invalid;
        CHECK_FALSE(invalid.load(snapshot, error));
        CHECK_FALSE(error.empty());
    }
}

TEST_CASE("Network snapshots reject corrupt buffers versions and accessibility states")
{
    Allocator input = Allocator::create();
    String8 snapshot = test_network_snapshot(input.arena, {{"a", 1, 2, 3}}, {{"r", 0, 0, 1, 1}});
    std::string error;
    for (U64 length : {U64(0), U64(4), U64(8), snapshot.size / 2})
    {
        CAPTURE(length);
        simulation::Network invalid;
        CHECK_FALSE(invalid.load(str8(snapshot.str, length), error));
        CHECK(error == "Invalid network FlatBuffer");
    }
    snapshot.str[4] = 'X';
    simulation::Network bad_identifier;
    CHECK_FALSE(bad_identifier.load(snapshot, error));
    CHECK(error == "Invalid network FlatBuffer");
    simulation::Network json;
    CHECK_FALSE(json.load(S(R"({"nodes":[],"links":[],"network":[]})"), error));
    CHECK(error == "Invalid network FlatBuffer");
    for (U32 version : {U32(0), U32(2)})
    {
        simulation::Network invalid;
        CHECK_FALSE(invalid.load(test_network_snapshot(input.arena, {}, {}, "city", "r", version), error));
        CHECK(error == "Unsupported network snapshot version");
    }
    simulation::Network unknown_state;
    snapshot = test_network_snapshot(input.arena, {{"a", 1, 2, 3}},
        {{"r", 0, 0, 1, 1, "", 0, static_cast<simulation::wire::AccessibilityState>(99)}});
    CHECK_FALSE(unknown_state.load(snapshot, error));
    CHECK(error == "Invalid network accessibility state");
}

TEST_CASE("Network snapshots validate typed array counts and source attribute presence")
{
    using namespace simulation::wire;
    // One valid source column followed by each independent malformed shape.
    for (U32 variant = 0; variant <= 8; ++variant)
    {
        CAPTURE(variant);
        flatbuffers::FlatBufferBuilder builder;
        std::vector<flatbuffers::Offset<flatbuffers::String>> values;
        if (variant != 1) values.push_back(builder.CreateString("keep"));
        std::vector<U8> present;
        if (variant != 2) present.push_back(variant == 3 ? 2 : variant == 4 ? 0 : 1);
        auto column = CreateAttributeColumn(builder, builder.CreateString(variant == 5 ? "" : "custom"),
            builder.CreateVector(values), builder.CreateVector(present));
        auto columns = builder.CreateVector(std::vector<flatbuffers::Offset<AttributeColumn>>{column});
        auto empty_columns = builder.CreateVector(std::vector<flatbuffers::Offset<AttributeColumn>>{});
        auto nodes_source = CreateAttributeTable(builder, variant == 6 ? 2 : 1, columns);
        auto links_source = CreateAttributeTable(builder, 1, empty_columns);
        auto network_source = CreateAttributeTable(builder, 0, empty_columns);
        auto positions = builder.CreateVectorOfStructs(std::vector<NodePosition>{{1, 2, 3}});
        std::vector<flatbuffers::Offset<flatbuffers::String>> node_ids, origids;
        if (variant != 7) node_ids.push_back(builder.CreateString("a"));
        if (variant != 8) origids.push_back(builder.CreateString(""));
        auto links = builder.CreateVectorOfStructs(std::vector<LinkData>{
            {0, 0, 1, 1, 0, AccessibilityState::Missing}});
        auto link_ids = builder.CreateVector(std::vector<flatbuffers::Offset<flatbuffers::String>>{
            builder.CreateString("r")});
        auto root = CreateNetworkSnapshot(builder, 1, builder.CreateString("city"), builder.CreateString("r"), 0,
            positions, builder.CreateVector(node_ids), links, link_ids, builder.CreateVector(origids),
            nodes_source, links_source, network_source);
        FinishNetworkSnapshotBuffer(builder, root);
        String8 snapshot = str8(builder.GetBufferPointer(), builder.GetSize());
        simulation::Network network;
        std::string error;
        CHECK(network.load(snapshot, error) == (variant == 0));
        if (variant == 0)
        {
            const auto* retained = GetNetworkSnapshot(network.source_snapshot.str);
            CHECK(retained->nodes_source()->columns()->Get(0)->name()->str() == "custom");
            CHECK(retained->nodes_source()->columns()->Get(0)->values()->Get(0)->str() == "keep");
        }
        else
            CHECK(error == (variant >= 7 ? "Invalid network snapshot arrays" : "Invalid network attribute table"));
    }
}

TEST_CASE("Zero length coincident endpoints and stopped queues remain bounded")
{
    Allocator frames = Allocator::create();
    auto network = _test_source_network();
    network->links[0].length = 0;
    simulation::SnapshotGenerator zero(network, 7.5);
    _test_source_apply(zero, _test_source_event(1, 0, S("entered link"), S("a")));
    CHECK(zero.evaluate(frames.arena, 0).data[0].ecef_coord_cur.x == 100);
    network = _test_source_network();
    network->nodes[1].position = network->nodes[0].position;
    network->links[0].display_length = 0;
    simulation::SnapshotGenerator coincident(network, 7.5);
    _test_source_apply(coincident, _test_source_event(1, 0, S("entered link"), S("a")));
    CHECK(coincident.evaluate(frames.arena, 20).data[0].ecef_coord_cur.x == 0);
    network = _test_source_network();
    network->links[0].speed = 0;
    simulation::SnapshotGenerator stopped(network, 7.5);
    auto slow = _test_source_event(1, 0, S("entered link"), S("a"));
    slow.freeflow_speed = 0;
    _test_source_apply(stopped, slow);
    _test_source_apply(stopped, _test_source_event(2, 0, S("entered link"), S("b")));
    auto snapshot = stopped.evaluate(frames.arena, 20);
    CHECK(snapshot.data[0].ecef_coord_cur.x == 0);
    CHECK(snapshot.data[1].ecef_coord_cur.x == 0);
}

TEST_CASE("Traffic entry buffers merge with driving queues in original event order")
{
    auto network = _test_source_network();
    simulation::SnapshotGenerator replay(network, 7.5);
    Allocator frames = Allocator::create();
    _test_source_apply(replay, _test_source_event(1, 0, S("entered link"), S("a")));
    auto partial = _test_source_event(2, 0, S("vehicle enters traffic"), S("b"));
    partial.has_relative_position = true;
    partial.relative_position = 0.8;
    _test_source_apply(replay, partial);
    _test_source_apply(replay, _test_source_event(3, 0, S("entered link"), S("c")));
    auto frame = replay.evaluate(frames.arena, 50);
    REQUIRE(frame.size == 3);
    CHECK(frame.data[0].ecef_coord_cur.x == 100);
    CHECK(frame.data[1].ecef_coord_cur.x == 92.5);
    CHECK(frame.data[2].ecef_coord_cur.x == 85);
    _test_source_apply(replay, _test_source_event(4, 1, S("entered link"), S("b")));
    CHECK(replay.get_state().residents[1].traffic_first == 0);
    CHECK(replay.get_state().residents[1].count == 3);
    frame = replay.evaluate(frames.arena, 50);
    CHECK(frame.data[1].ecef_coord_cur.x == 85);
    CHECK(frame.data[2].ecef_coord_cur.x == 92.5);
}

TEST_CASE("Snapshot evaluation is const and preserves replay records and event cursor")
{
    auto network = _test_source_network();
    simulation::SnapshotGenerator generator(network); // Zero/default spacing resolves to 7.5 m.
    Allocator frames = Allocator::create();
    simulation::SimulationEvent events[] = {
        _test_source_event(1, 0, S("entered link"), S("a")),
        _test_source_event(2, 0, S("entered link"), S("b")),
        _test_source_event(3, 0, S("departure"), {}, S("p"))};
    REQUIRE_FALSE(generator.apply_events({events, ArrayCount(events)}).failed);
    const auto& state = generator.get_state();
    std::vector<simulation::SourceVehicle> vehicles(state.vehicles.begin(), state.vehicles.end());
    std::vector<simulation::SourcePerson> people(state.people.begin(), state.people.end());
    std::vector<simulation::LinkResidents> residents(state.residents.begin(), state.residents.end());
    const simulation::SnapshotGenerator& generator_view = generator;
    auto first = generator_view.evaluate(frames.arena, 50);
    REQUIRE(first.size == 2);
    CHECK(first.data[1].ecef_coord_cur.x == 92.5);
    generator_view.evaluate(frames.arena, 1);
    auto repeated = generator_view.evaluate(frames.arena, 50);
    CHECK(first.data[0].ecef_coord_cur == repeated.data[0].ecef_coord_cur);
    CHECK(first.data[1].ecef_coord_cur == repeated.data[1].ecef_coord_cur);
    CHECK(memcmp(vehicles.data(), state.vehicles.data(), vehicles.size() * sizeof(vehicles[0])) == 0);
    CHECK(memcmp(people.data(), state.people.data(), people.size() * sizeof(people[0])) == 0);
    CHECK(memcmp(residents.data(), state.residents.data(), residents.size() * sizeof(residents[0])) == 0);
    CHECK(state.last_event_id == 3);
    CHECK(state.last_event_time == 0);
}

TEST_CASE("Replay errors identify invalid events survive batch storage and remain terminal")
{
    for (U32 invalid = 0; invalid < 9; ++invalid)
    {
        CAPTURE(invalid);
        auto network = _test_source_network();
        simulation::SnapshotGenerator generator(network);
        simulation::ReplayError error = {};
        {
            Allocator batch = Allocator::create();
            auto event = _test_source_event(17, 3, S("vehicle enters traffic"), S("a"));
            if (invalid == 0) event.event_type = S("unknown custom type");
            if (invalid == 1) event.link_id = S("missing"); // Optional fraction is also absent.
            if (invalid == 2) event.has_link_id = false;
            if (invalid == 3) event.freeflow_speed = -1;
            if (invalid == 4) event.freeflow_speed = INFINITY;
            if (invalid == 5) { event.has_relative_position = true; event.relative_position = 1.1; }
            if (invalid == 6) { event.has_relative_position = true; event.relative_position = NAN; }
            if (invalid == 7) event.has_vehicle_id = false;
            if (invalid == 8) event.time = NAN;
            event.event_type = push_str8_copy(batch.arena, event.event_type);
            error = generator.apply_events({&event, 1});
            REQUIRE(error.failed);
        }
        CHECK(error.event_id == 17);
        CHECK(error.event_type.size > 0);
        CHECK(error.reason.size > 0);
        CHECK(generator.get_state().vehicles.size() == 1);
        CHECK_FALSE(generator.get_state().have_event);
        auto later = _test_source_event(18, 4, S("entered link"), S("b"));
        auto stopped = generator.apply_events({&later, 1});
        CHECK(stopped.failed);
        CHECK(stopped.event_id == 17);
        CHECK_FALSE(generator.get_state().have_event);
    }
}

TEST_CASE("Known nonspatial events retain movement anchors and duplicate events are errors")
{
    auto network = _test_source_network();
    simulation::SnapshotGenerator generator(network);
    auto entry = _test_source_event(1, 1, S("entered link"), S("a"));
    REQUIRE_FALSE(generator.apply_events({&entry, 1}).failed);
    simulation::SimulationEvent events[] = {
        _test_source_event(2, 2, S("personMoney"), {}, S("a")),
        _test_source_event(3, 2, S("personScore"), {}, S("a"))};
    REQUIRE_FALSE(generator.apply_events({events, ArrayCount(events)}).failed);
    CHECK(generator.get_state().vehicles[1].time == 1);
    CHECK(generator.get_state().vehicles[1].event_id == 1);
    CHECK(generator.get_state().residents[1].count == 1);
    CHECK(generator.apply_events({events + 1, 1}).failed);
}

TEST_CASE("Unpositioned active slots do not overwrite later queued poses during compaction")
{
    auto network = _test_source_network();
    simulation::SnapshotGenerator generator(network);
    Allocator frames = Allocator::create();
    simulation::SimulationEvent events[] = {
        _test_source_event(1, 0, S("vehicle enters traffic"), S("invisible")),
        _test_source_event(2, 0, S("entered link"), S("a")),
        _test_source_event(3, 0, S("entered link"), S("b")),
        _test_source_event(4, 1, S("left link"), S("a"))};
    REQUIRE_FALSE(generator.apply_events({events, ArrayCount(events)}).failed);
    auto poses = generator.evaluate(frames.arena, 10);
    REQUIRE(poses.size == 2);
    CHECK(poses.data[0].handle.idx == 2);
    CHECK(poses.data[1].handle.idx == 3);
    CHECK(poses.data[0].ecef_coord_cur.x == 100);
    CHECK(poses.data[1].ecef_coord_cur.x == 100);
}

TEST_CASE("Travelled accepts a person without movement fields and preserves spatial state")
{
    auto network = _test_source_network();
    simulation::SnapshotGenerator generator(network);
    Allocator frames = Allocator::create();
    simulation::SimulationEvent setup[] = {
        _test_source_event(1, 0, S("entered link"), S("p")),
        _test_source_event(2, 0, S("entered link"), S("follower")),
        _test_source_event(3, 1, S("departure"), {}, S("p"))};
    REQUIRE_FALSE(generator.apply_events({setup, ArrayCount(setup)}).failed);
    const auto& state = generator.get_state();
    std::vector<simulation::SourceVehicle> vehicles(state.vehicles.begin(), state.vehicles.end());
    std::vector<simulation::SourcePerson> people(state.people.begin(), state.people.end());
    simulation::LinkResidents residents = state.residents[1];
    auto before = generator.evaluate(frames.arena, 5);

    // A travel summary has no vehicle, link, fraction, or free-flow speed.
    simulation::SimulationEvent travelled = {};
    travelled.event_id = 4; travelled.time = 5; travelled.event_type = S("travelled");
    travelled.person_id = S("p"); travelled.has_person_id = true;
    REQUIRE_FALSE(generator.apply_events({&travelled, 1}).failed);
    CHECK(state.last_event_id == 4);
    CHECK(state.last_event_time == 5);
    CHECK(state.vehicles.size() == vehicles.size());
    CHECK(state.people.size() == people.size());
    CHECK(memcmp(vehicles.data(), state.vehicles.data(), vehicles.size() * sizeof(vehicles[0])) == 0);
    CHECK(memcmp(people.data(), state.people.data(), people.size() * sizeof(people[0])) == 0);
    CHECK(memcmp(&residents, &state.residents[1], sizeof(residents)) == 0);
    auto after = generator.evaluate(frames.arena, 5);
    REQUIRE(after.size == before.size);
    for (U64 i = 0; i < before.size; ++i)
    {
        CHECK(after.data[i].handle.idx == before.data[i].handle.idx);
        CHECK(after.data[i].handle.gen_id == before.data[i].handle.gen_id);
        CHECK(after.data[i].ecef_coord_cur == before.data[i].ecef_coord_cur);
        CHECK(after.data[i].ecef_dir == before.data[i].ecef_dir);
    }

    // Recorded arrival and activity events establish the person's parked state.
    simulation::SimulationEvent arrival[] = {
        _test_source_event(5, 5, S("arrival"), {}, S("p")),
        _test_source_event(6, 5, S("actstart"), {}, S("p"))};
    REQUIRE_FALSE(generator.apply_events({arrival, ArrayCount(arrival)}).failed);
    CHECK(state.people[1].state == simulation::PersonState::Parked);
    CHECK(state.residents[1].waiting_count == 0);
    CHECK(state.residents[1].parked_count == 1);
    CHECK(state.residents[1].count == 2);
}

TEST_CASE("Travelled requires a present nonempty person ID")
{
    for (bool has_person : {false, true})
    {
        simulation::SnapshotGenerator generator(_test_source_network());
        simulation::SimulationEvent travelled = {};
        travelled.event_id = 17; travelled.time = 3; travelled.event_type = S("travelled");
        travelled.has_person_id = has_person;
        auto error = generator.apply_events({&travelled, 1});
        REQUIRE(error.failed);
        CHECK(error.event_id == 17);
        CHECK(str8_match(error.event_type, S("travelled"), 0));
        CHECK(str8_match(error.reason, S("Missing required person ID"), 0));
        CHECK_FALSE(generator.get_state().have_event);
        CHECK(generator.get_state().person_ids.empty());
    }
}

static std::shared_ptr<simulation::Network> _test_source_network()
{
    auto network = std::make_shared<simulation::Network>();
    network->nodes.push_back({"from", {0, 0, 0}});
    network->nodes.push_back({"to", {100, 0, 0}});
    network->links.push_back({"road", 0, 1, 100, 10, 100});
    network->link_ids.emplace("road", 0);
    return network;
}
static simulation::SimulationEvent _test_source_event(S64 order, F64 time, String8 type, String8 vehicle, String8 person)
{
    simulation::SimulationEvent event = {};
    event.event_id = order; event.time = time; event.event_type = type;
    event.vehicle_id = vehicle; event.has_vehicle_id = vehicle.size != 0;
    event.person_id = person; event.has_person_id = person.size != 0;
    event.link_id = S("road"); event.has_link_id = true;
    event.freeflow_speed = 10; event.has_freeflow_speed = true;
    return event;
}

static simulation::ReplayError _test_source_apply(simulation::SnapshotGenerator& generator, const simulation::SimulationEvent& event)
{
    simulation::ReplayError error = generator.apply_events({&event, 1});
    CHECK_FALSE(error.failed);
    return error;
}
} // namespace
