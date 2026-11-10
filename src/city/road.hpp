#pragma once

#include "base/base_inc.hpp"
#include "async/async_task.hpp"
#include "simulation/network.hpp"
#include "simulation/frame.hpp"
#include "tessellation.hpp"
#include <memory>

namespace city
{
struct RoadBuildInput
{
    // The task retains the immutable source until completion or retirement.
    simulation::NetworkGeometrySnapshot network;
    glm::dmat4 ecef_to_local;
    F32 default_road_width;
};

struct Road
{
    Allocator allocator;
    simulation::NetworkGeometrySnapshot network;
    U64 object_id_base = {};
    Buffer<U32> link_counts = {};
    render::MappedHandle<shader::LinkAgentCount> link_agent_count_buffer = {};
    // Private until publication; the tile loader then owns the BVH arena lifetime.
    RoadBvh pending_bvh = {};
    PoolHandle bvh_handle = {};
    RoadOverlayOption overlay_option_cur = {};
    bool ready = {};
    render::Handle colormap_handle = {};
    render::Handle segment_buffer_handle = {};

    Road() noexcept;
    Road(Road&& other) noexcept;
    ~Road() noexcept;
    bool link_from_object(U64 object_id, U32* link_index) const noexcept;
};

struct RoadBuildTask
{
    RoadBuildInput input;
    std::unique_ptr<Road> result;
};

class RoadContext
{
    ResourcePool<Road>* roads = {};

  public:
    F32 agent_count_reference = 50.0f;

    void
    init(Arena* arena, U32 capacity) noexcept;
    async::AsyncTaskStatus<RoadBuildTask>*
    create(async::ThreadPool* thread_pool, const RoadBuildInput& input) noexcept;
    PoolHandle
    publish(RoadBuildTask* task, ResourcePool<RoadBvh>* bvh_pool) noexcept;
    bool
    get(PoolHandle handle, Road** out_road) noexcept;
    void
    pipeline_add(PoolHandle handle, render::TilePipelineData* pipeline, RoadOverlayOption overlay) noexcept;
    bool
    update(PoolHandle handle, RoadOverlayOption overlay) noexcept;
    void
    agent_counts_update(PoolHandle handle, const simulation::LinkOccupancyFrame& counts) noexcept;
    void
    release(PoolHandle handle, ResourcePool<RoadBvh>* bvh_pool) noexcept;
};

// Private geometry and task stages.
struct RoadLinkSortKey
{
    U32 link_index;
    U32 from;
    U32 to;
    std::string_view origid;
};

g_internal bool
_road_link_key_less(const RoadLinkSortKey& a, const RoadLinkSortKey& b) noexcept;
g_internal async::AsyncTaskContinuation<RoadBuildTask>
_road_build(async::ThreadInfo info, async::AsyncTaskStatus<RoadBuildTask>* status);
g_internal void
_road_build_cpu(Arena* arena, Road* road, const RoadBuildInput& input);
g_internal void
_road_upload(Road* road);
g_internal Buffer<RoadSegmentCorners>
_road_corners_build(Arena* arena, const simulation::NetworkGeometryView& network,
                    F32 default_road_width, const glm::dmat4& ecef_to_local, U64 object_id_base) noexcept;
g_internal void
_road_quick_select(Buffer<BoundingBox> center_buffer, U32 split_axis, U32 start_idx, U32 end_idx, U32 k);
g_internal Rng2F32
_road_bounds_union(Rng2F32 a, Rng2F32 b);
g_internal Rng2F32
_road_bounds_union(Rng2F32 rng, Vec2F32 vec);
g_internal Rng2F32
_road_bounds_union(Buffer<BoundingBox> center_buffer, U32 start_idx, U32 end_idx);
g_internal Axis2
_road_split_axis_find(Buffer<BoundingBox> bb_buffer, U32 start_idx, U32 end_idx);
g_internal void
_road_bvh_create(RoadBvh* bvh, Buffer<RoadSegmentCorners> road_segment_buffer, U32 leaf_bb_max);
} // namespace city
