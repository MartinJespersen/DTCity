#include "network_fixture.hpp"

String8 test_network_snapshot(Arena* arena, std::initializer_list<TestNetworkNode> nodes,
    std::initializer_list<TestNetworkLink> links, const char* scenario,
    const char* revision, U32 version, const char* error)
{
    using namespace simulation::wire;
    flatbuffers::FlatBufferBuilder builder;
    std::vector<NodePosition> positions;
    std::vector<LinkData> data;
    std::vector<flatbuffers::Offset<flatbuffers::String>> node_ids, link_ids, origids;
    for (const auto& node : nodes)
    {
        positions.emplace_back(node.x, node.y, node.z);
        node_ids.push_back(builder.CreateString(node.id));
    }
    for (const auto& link : links)
    {
        data.emplace_back(link.from, link.to, link.length, link.speed, link.accessibility, link.accessibility_state);
        link_ids.push_back(builder.CreateString(link.id));
        origids.push_back(builder.CreateString(link.origid));
    }
    auto columns = builder.CreateVector(std::vector<flatbuffers::Offset<AttributeColumn>>{});
    auto nodes_source = CreateAttributeTable(builder, (U32)nodes.size(), columns);
    auto links_source = CreateAttributeTable(builder, (U32)links.size(), columns);
    auto network_source = CreateAttributeTable(builder, 0, columns);
    auto snapshot = CreateNetworkSnapshot(builder, version, builder.CreateString(scenario),
        builder.CreateString(revision), error ? builder.CreateString(error) : 0,
        builder.CreateVectorOfStructs(positions), builder.CreateVector(node_ids),
        builder.CreateVectorOfStructs(data), builder.CreateVector(link_ids), builder.CreateVector(origids),
        nodes_source, links_source, network_source);
    FinishNetworkSnapshotBuffer(builder, snapshot);
    return push_str8_copy(arena, str8(builder.GetBufferPointer(), builder.GetSize()));
}
