#define DOCTEST_CONFIG_IMPLEMENT
#include "test_inc.hpp"

// user source
#include "base/base_inc.cpp"
#include "misc/geometry.cpp"
#include "city/tessellation.cpp"
#include "../simulator/resource_paths.cpp"
#include "../simulator/scenarios.cpp"
#include "../simulator/network_snapshot.cpp"
#include "../simulator/event_snapshot.cpp"
#include "../simulator/scenario_database.cpp"
#include "city/agent_state.cpp"
#include "city/agent_height.cpp"
#include "render/tile_bvh.cpp"
#include "city/tile_bvh.cpp"
#include "city/tile_height.cpp"
#include "render/tile_bvh_test_backend.cpp"
#include "../simulator/metadata.cpp"

// test files
#include "async/async_error.cpp"
#include "async/test_error.cpp"
#include "async/test_heap.cpp"
#include "base/test_allocator.cpp"
#include "base/test_cache.cpp"
#include "async/test_task_lifetime.cpp"
#include "async/test_http.cpp"
#include "async/async_websocket.cpp"
#include "simulation/simulation_network_download.cpp"
#include "simulation/transport.cpp"
#include "simulation/simulation_client.cpp"
#include "simulator/test_transport.cpp"
#include "simulator/test_scenario_database.cpp"
#include "simulator/test_playback_tasks.cpp"
#include "base/test_layer_linkage.cpp"
#include "base/test_arena.cpp"
#include "base/test_container.cpp"
#include "base/test_pool_lifetime.cpp"
#include "base/test_math.cpp"
#include "base/test_mutex.cpp"
#include "base/test_strings.cpp"
#include "cesium/test_tessellation.cpp"
#include "cesium/test_tile_mesh_bvh.cpp"
#include "cesium/test_tile_bvh.cpp"
#include "cesium/test_tile_height.cpp"
#include "misc/test_geometry.cpp"
#include "simulator/test_resource_paths.cpp"
#include "simulator/test_scenarios.cpp"
#include "simulator/test_messages.cpp"
#include "simulator/test_agent_state.cpp"
#include "simulator/test_metadata.cpp"
#include "base/test_freelist.cpp"

int
App(int argc, char** argv)
{
    return doctest::Context(argc, argv).run();
}
