#pragma once

#include "road.hpp"
#include "tessellation.hpp"
#include "agent.hpp"
#include "tile_bvh.hpp"
#include "base/base_allocator.hpp"
#include "utility/utm.hpp"

struct gltfw_Sampler;
struct gltfw_Vertex3D;

namespace cesium
{
struct TileDrawBatch;
struct TilesetRenderer;
}

namespace city
{

static_assert(sizeof(RoadSegmentCorners) == 64, "size of road segment might not match shader size");

enum class AsyncTaskType : U32
{
    None,
    Road,
    CarSim,
};

struct AsyncCityTask
{
    AsyncCityTask* next;
    AsyncCityTask* prev;

    AsyncTaskType type;
    union
    {
        async::AsyncTaskStatus<RoadBuildTask>* road;
        async::AsyncTaskStatus<city::AgentModelLoadTask>* agent_sim_task;
    };
};

struct AsyncCityTaskList
{
    AsyncCityTask* first;
    AsyncCityTask* last;
};

enum class AreaCoordinateType
{
    Wgs84,
    Utm
};

enum class AreaTilesetSource
{
    Terrain, // Zero initialization selects default ion terrain.
    Path,
    IonAsset
};

struct AreaConfig
{
    String8 name;
    AreaCoordinateType coordinate_type;
    Vec2F64 wgs84; // Longitude (x), latitude (y), in degrees.
    util::UtmCoordinate utm;
    F32 bbox_width_meters;
    F32 bbox_height_meters;
    AreaTilesetSource tileset_source;
    String8 tileset_path;
    S64 tileset_ion_asset_id;
    bool bbox_clipping_enabled;
    bool custom_geometry_enabled;
};

Vec2F64
city_area_wgs84_get(const AreaConfig* config);

struct City
{
    Arena* arena;
    Allocator* allocator;
    TileBvh* tile_bvh;

    String8 tileset_url;
    Rng2F64 bbox;
    bool road_building_started;
    bool road_building_done;
    bool agent_creation_started;

    bool no_gui_focus;

    PoolHandle road;
    // Constructed in the city allocator; the snapshot retains scenario storage.
    RoadBuildInput* road_input;
    AgentSystem* agent_system;
    F32 all_agent_scale_factor;

    // handles
    PoolHandle camera_handle;
    PoolHandle tileset_handle;

    // async
    AsyncCityTaskList task_list;
    // Observer only; the task list collects completed and stale jobs.
    async::AsyncTaskStatus<RoadBuildTask>* road_build_task;
};

// global

void
city_build(City* city, Rng2F64 bbox, String8 tileset_url);
void
city_area_streaming_begin(City* city, const AreaConfig* area_config);
B32
city_area_streaming_end(City* city);
void
city_update(City* city, async::ThreadPool* thread_pool, RoadOverlayOption road_overlay_option, Vec2U32 framebuffer_dim,
            const AreaConfig* city_config, const simulation::NetworkGeometrySnapshot& network,
            const simulation::LinkOccupancyFrame& occupancy);
void
city_init(City* city);
void
city_release(City* city);
// Poll on the main thread, including inactive cities, to release completed GPU work safely.
void
city_tasks_collect(City* city, bool publish_results);

// coordinates from str list

g_internal Rng3F32
_agent_world_bounds_from_transform(Rng3F32 model_bounds, glm::mat4 model_transform);

// helpers
g_internal render::SamplerInfo
sampler_from_cgltf_sampler(gltfw_Sampler sampler);

g_internal async::AsyncTaskContinuation<AgentModelLoadTask>
agent_models_load_task(async::ThreadInfo info, async::AsyncTaskStatus<AgentModelLoadTask>* status);

g_internal void
_city_roads_reset(City* city);

g_internal void
_city_tile_batch_draw(City* city, cesium::TilesetRenderer* tileset, cesium::TileDrawBatch* batch,
                      RoadOverlayOption overlay_option);
} // namespace city
