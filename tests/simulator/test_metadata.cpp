#include "../test_inc.hpp"

TEST_CASE("Simulator metadata reply round-trips names and the playback time range")
{
    Arena* arena = arena_alloc();
    defer(arena_release(arena));
    String8 scenarios[] = {S("1. Scenario"), S("escaped\"name")};
    String8 reply = simulator_metadata_reply(arena, scenarios, ArrayCount(scenarios), -1.25, 12345.5);
    REQUIRE(reply.size > 0);
    simdjson::ondemand::parser parser;
    std::string_view input((char*)reply.str, reply.size);
    simdjson::padded_string json(input);
    simdjson::ondemand::document doc;
    auto error = parser.iterate(json).get(doc);
    REQUIRE(error == simdjson::SUCCESS);
    simdjson::ondemand::object object;
    error = doc.get_object().get(object);
    REQUIRE(error == simdjson::SUCCESS);
    U64 msg_id = 0;
    error = object["msg_id"].get_uint64().get(msg_id);
    REQUIRE(error == simdjson::SUCCESS);
    CHECK(msg_id == (U64)simulation::SimulationMessageKind::MetadataRequest);
    simulation::SimulationMetadata metadata = {};
    error = simulation::simulation_metadata_from_json(object, &metadata);
    REQUIRE(error == simdjson::SUCCESS);
    REQUIRE(metadata.scenarios.size() == ArrayCount(scenarios));
    for (U64 idx = 0; idx < metadata.scenarios.size(); ++idx)
    {
        CHECK(metadata.scenarios[idx].name == std::string_view((char*)scenarios[idx].str, scenarios[idx].size));
        CHECK(metadata.scenarios[idx].timestamp_start == -1.25);
        CHECK(metadata.scenarios[idx].timestamp_end == 12345.5);
    }
}
