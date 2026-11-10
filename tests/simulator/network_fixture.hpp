#pragma once
#include "simulation/network.hpp"
#include "simulation/network_wire.hpp"
#include <initializer_list>

struct TestNetworkNode
{
    const char* id;
    F64 x, y, z;
};
struct TestNetworkLink
{
    const char* id;
    U32 from, to;
    F64 length, speed;
    const char* origid = "";
    F64 accessibility = 0;
    simulation::wire::AccessibilityState accessibility_state = simulation::wire::AccessibilityState::Missing;
};

// Test-only wire builder: production snapshots are built from SQLite.
String8 test_network_snapshot(Arena* arena, std::initializer_list<TestNetworkNode> nodes = {},
    std::initializer_list<TestNetworkLink> links = {}, const char* scenario = "city",
    const char* revision = "r", U32 version = 1, const char* error = nullptr);
