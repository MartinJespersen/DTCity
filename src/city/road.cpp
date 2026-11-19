#include "base/base_inc.hpp"
#include "async/async_inc.hpp"
#include "city/road.hpp"
#include "generated/colormaps.h"
#include <algorithm>
#include <atomic>
#include <cmath>

namespace city
{
// Every build gets a distinct picking range, including repeated scenarios/areas.
static std::atomic<U64> _road_next_object_id = 1;
Road::Road() noexcept
    : allocator(Allocator::create({.reserve_size = GB(4), .commit_size = arena_default_commit_size, .flags = arena_default_flags}))
{
    Debug_SetName(this->allocator.arena, "city road data");
    this->pending_bvh.arena = arena_alloc();
    Debug_SetName(this->pending_bvh.arena, "city road BVH");
}

Road::Road(Road&& other) noexcept
    : allocator(std::move(other.allocator)), network(std::move(other.network)),
      object_id_base(other.object_id_base), link_counts(std::exchange(other.link_counts, {})),
      link_agent_count_buffer(std::exchange(other.link_agent_count_buffer, {})),
      pending_bvh(std::exchange(other.pending_bvh, {})), bvh_handle(std::exchange(other.bvh_handle, {})),
      overlay_option_cur(other.overlay_option_cur), ready(other.ready),
      colormap_handle(std::exchange(other.colormap_handle, {})),
      segment_buffer_handle(std::exchange(other.segment_buffer_handle, {}))
{
}

Road::~Road() noexcept
{
    // Unpublished results own their BVH. Published BVHs are released by RoadContext/tile loading.
    if (this->pending_bvh.arena) arena_release(this->pending_bvh.arena);
    render::handle_destroy_deferred(this->colormap_handle);
    render::handle_destroy_deferred(this->segment_buffer_handle);
    for (auto frame : this->link_agent_count_buffer.buffer)
        render::handle_destroy_deferred(frame.handle);
}

bool
Road::link_from_object(U64 object_id, U32* link_index) const noexcept
{
    if (object_id < this->object_id_base) return false;
    U64 index = object_id - this->object_id_base;
    if (index >= this->network.view.links.size) return false;
    *link_index = (U32)index;
    return true;
}

void
RoadContext::init(Arena* arena, U32 capacity) noexcept
{
    this->agent_count_reference = 50.0f;
    this->roads = ResourcePool<Road>::create(arena, capacity);
}

async::AsyncTaskStatus<RoadBuildTask>*
RoadContext::create(async::ThreadPool* thread_pool, const RoadBuildInput& input) noexcept
{
    Allocator allocator = Allocator::create();
    Debug_SetName(allocator.arena, "road build task");
    auto task = std::make_unique<RoadBuildTask>();
    task->input = input;
    return async::async_task_run(std::move(allocator), thread_pool, _road_build, std::move(task), "Road build task");
}

PoolHandle
RoadContext::publish(RoadBuildTask* task, ResourcePool<RoadBvh>* bvh_pool) noexcept
{
    Assert(task->result);
    PoolHandle handle = this->roads->emplace(std::move(*task->result));
    Road* road = {};
    this->roads->item_from_handle(handle, &road);
    RoadBvh* bvh = {};
    road->bvh_handle = bvh_pool->item_new(&bvh);
    *bvh = std::exchange(road->pending_bvh, {});
    return handle;
}

bool
RoadContext::get(PoolHandle handle, Road** out_road) noexcept
{
    return this->roads->item_from_handle(handle, out_road);
}

void
RoadContext::pipeline_add(PoolHandle handle, render::TilePipelineData* pipeline, RoadOverlayOption overlay) noexcept
{
    pipeline->mesh_kind = render::TileMeshKind::Road;
    Road* road = {};
    bool available = this->roads->item_from_handle(handle, &road) && road->ready &&
                     !render::is_handle_zero(road->segment_buffer_handle);
    pipeline->pipeline_bits &= ~render::TilePipelineBits::ColormapEnable;
    if (available && overlay != RoadOverlayOption_None)
        pipeline->pipeline_bits |= render::TilePipelineBits::ColormapEnable;
    pipeline->colormap_handle = available ? road->colormap_handle : render::Buffer{};
    pipeline->road_segment_buffer_handle = available ? road->segment_buffer_handle : render::Buffer{};
    pipeline->link_agent_count_buffer = available ? road->link_agent_count_buffer : render::MappedHandle<shader::LinkAgentCount>{};
    pipeline->road_test_enabled = available && overlay != RoadOverlayOption_None;
    pipeline->overlay_option_idx = overlay;
    pipeline->agent_count_reference = this->agent_count_reference > 0 ? this->agent_count_reference : 50.0f;
    render::tile_pipeline_add(pipeline);
}

bool
RoadContext::update(PoolHandle handle, RoadOverlayOption overlay) noexcept
{
    prof_scope_marker;

    Road* road = {};
    if (!this->roads->item_from_handle(handle, &road)) return false;
    road->overlay_option_cur = overlay;
    // Empty/degenerate networks are completed results, with no road draw resources.
    if (render::is_handle_zero(road->segment_buffer_handle))
    {
        road->ready = true;
        return true;
    }
    if (!road->ready)
    {
        // CPU completion does not imply that the submitted GPU uploads have completed.
        road->ready = render::is_resource_loaded(road->colormap_handle) &&
                      render::is_resource_loaded(road->segment_buffer_handle);
        for (auto frame : road->link_agent_count_buffer.buffer)
            road->ready &= render::is_resource_loaded(frame.handle);
    }
    return road->ready;
}

void
RoadContext::agent_counts_update(PoolHandle handle, const simulation::LinkOccupancyFrame& counts) noexcept
{
    prof_scope_marker;

    Road* road = {};
    if (!this->roads->item_from_handle(handle, &road)) return;
    if (counts.generation == road->network.view.generation &&
        counts.availability == simulation::FrameAvailability::Ready)
    {
        MemoryZero(road->link_counts.data, road->link_counts.size * sizeof(U32));
        for (U64 index = 0; index < counts.links.size; ++index)
        {
            const auto& count = counts.links.data[index];
            Assert(count.link_index < road->link_counts.size);
            if (count.link_index < road->link_counts.size) road->link_counts[count.link_index] = count.count;
        }
    }
    if (!road->ready || road->link_agent_count_buffer.buffer.size == 0) return;
    ScratchScope scratch = ScratchScope(&road->allocator.arena, 1);
    Span<shader::LinkAgentCount> output = span_alloc<shader::LinkAgentCount>(scratch.arena, road->link_counts.size);
    // Upload the retained complete counts to each frame's buffer, including while buffering.
    for (U64 index = 0; index < output.size; ++index)
        output[index].agent_count = road->link_counts[index];
    render::mapped_buffer_add(road->link_agent_count_buffer, output);
}

void
RoadContext::release(PoolHandle handle, ResourcePool<RoadBvh>* bvh_pool) noexcept
{
    Road* road = {};
    if (!this->roads->item_from_handle(handle, &road)) return;
    RoadBvh* bvh = {};
    if (bvh_pool->item_from_handle(road->bvh_handle, &bvh))
    {
        bvh->deletion_requested = true;
        if (bvh->loads_in_flight == 0)
        {
            arena_release(bvh->arena);
            bvh_pool->item_free(road->bvh_handle);
        }
    }
    this->roads->item_free(handle);
}

g_internal async::AsyncTaskContinuation<RoadBuildTask>
_road_build(async::ThreadInfo info, async::AsyncTaskStatus<RoadBuildTask>* status)
{
    (void)info;
    RoadBuildTask* task = status->user_data.get();
    auto road = std::make_unique<Road>();
    Arena* arena = road->allocator.arena;
    ScratchScope scratch = ScratchScope(&arena, 1);
    _road_build_cpu(scratch.arena, road.get(), task->input);
    _road_upload(road.get());
    task->result = std::move(road);
    return {};
}

g_internal void
_road_build_cpu(Arena* arena, Road* road, const RoadBuildInput& input)
{
    road->network = input.network;
    U64 link_count = input.network.view.links.size;
    Assert(link_count <= U32(-1));
    U64 first_id = _road_next_object_id.fetch_add(Max(link_count, U64(1)), std::memory_order_relaxed);
    Assert(first_id + link_count < (U64(1) << 63));
    road->object_id_base = (U64(1) << 63) | first_id;
    road->link_counts = span_alloc<U32>(road->allocator.arena, link_count);
    Span<RoadSegmentCorners> corners = _road_corners_build(arena, input.network.view,
                                                           input.default_road_width, input.ecef_to_local, road->object_id_base);
    _road_bvh_create(&road->pending_bvh, corners, 10);
}

g_internal void
_road_upload(Road* road)
{
    if (road->pending_bvh.road_segment_buffer_sorted.size == 0) return;
    render::ThreadWorkerCmdCtx* thread = render::thread_ctx_create();
    render::thread_cmd_buffer_record(thread);
    defer(render::thread_cmd_buffer_end(thread));
    // All staging copies finish before the worker scratch scope ends.
    Span<U8> colormap((U8*)g_red_yellow_green_colormap, sizeof(g_red_yellow_green_colormap));
    road->colormap_handle = render::buffer_load_sync(thread, colormap, render::BufferType_StorageBuffer, S("road colormap"));
    road->segment_buffer_handle = render::buffer_load_sync(thread, road->pending_bvh.road_segment_buffer_sorted, render::BufferType_StorageBuffer, S("road segments"));
    road->link_agent_count_buffer = render::mapped_buffer_create<shader::LinkAgentCount>(road->allocator.arena, thread,
                                                                                         render::BufferType_StorageBuffer, S("link agent counts"), road->link_counts.size);
}

// BVH functions /////////////////////////////

g_internal void
_road_quick_select(Span<BoundingBox> center_buffer, U32 split_axis, U32 start_idx, U32 end_idx, U32 k)
{
    Assert(start_idx <= k && k < end_idx && end_idx <= center_buffer.size);
    // Scenario networks can contain hundreds of thousands of ordered links.
    // A fixed last-element pivot degenerates on already spatially sorted input.
    std::nth_element(center_buffer.data + start_idx, center_buffer.data + k, center_buffer.data + end_idx,
                     [split_axis](const BoundingBox& a, const BoundingBox& b)
                     { return a.center.v[split_axis] < b.center.v[split_axis]; });
}

g_internal Rng2F32
_road_bounds_union(Rng2F32 a, Rng2F32 b)
{
    Rng2F32 result;
    result.min.v[0] = Min(a.min.v[0], b.min.v[0]);
    result.min.v[1] = Min(a.min.v[1], b.min.v[1]);

    result.max.v[0] = Max(a.max.v[0], b.max.v[0]);
    result.max.v[1] = Max(a.max.v[1], b.max.v[1]);
    return result;
}

g_internal Rng2F32
_road_bounds_union(Rng2F32 rng, Vec2F32 vec)
{
    Rng2F32 result;
    result.min.v[0] = Min(rng.min.v[0], vec.v[0]);
    result.min.v[1] = Min(rng.min.v[1], vec.v[1]);

    result.max.v[0] = Max(rng.max.v[0], vec.v[0]);
    result.max.v[1] = Max(rng.max.v[1], vec.v[1]);
    return result;
}

g_internal Rng2F32
_road_bounds_union(Span<BoundingBox> center_buffer, U32 start_idx, U32 end_idx)
{
    Rng2F32 bounds = rng2f32_inverted_inf();
    for (U32 i = start_idx; i < end_idx; ++i)
    {
        BoundingBox seg_center = center_buffer.data[i];
        bounds = _road_bounds_union(bounds, seg_center.bounds);
    }
    return bounds;
}

g_internal Axis2
_road_split_axis_find(Span<BoundingBox> bb_buffer, U32 start_idx, U32 end_idx)
{
    Rng2F32 bounds = rng2f32_inverted_inf();
    for (U32 i = start_idx; i < end_idx; ++i)
    {
        BoundingBox* seg_center = &bb_buffer[i];
        for (U32 ax_idx = 0; ax_idx < Axis2_COUNT; ++ax_idx)
        {
            if (seg_center->center.v[ax_idx] < bounds.min.v[ax_idx])
            {
                bounds.min.v[ax_idx] = seg_center->center.v[ax_idx];
            }

            if (seg_center->center.v[ax_idx] > bounds.max.v[ax_idx])
            {
                bounds.max.v[ax_idx] = seg_center->center.v[ax_idx];
            }
        }
    }

    Vec2F32 diff = sub_2f32(bounds.max, bounds.min);
    Axis2 split_axis = diff.x > diff.y ? Axis2_X : Axis2_Y;
    return split_axis;
}

g_internal void
_road_bvh_create(RoadBvh* bvh, Span<RoadSegmentCorners> road_segment_buffer, U32 leaf_bb_max)
{
    if (road_segment_buffer.size == 0) return;
    Arena* arena = bvh->arena;
    ScratchScope scratch = ScratchScope(&arena, 1);
    Span<BoundingBox> bb_buffer = span_alloc<BoundingBox>(scratch.arena, road_segment_buffer.size);

    // 1. for every element in the buffer, find the center point (used for segmentation)
    for (U32 i = 0; i < bb_buffer.size; i++)
    {
        // init idx to later point to RoadSegmentCorners*
        bb_buffer.data[i].idx = i;

        // create bounding box around road segment
        Rng2F32 bounds = rng2f32_inverted_inf();
        for (U32 j = 0; j < Corner_COUNT; ++j)
        {
            RoadSegmentCorners* seg = &road_segment_buffer[i];
            Vec2F32 corner = seg->corners[j];
            bounds = _road_bounds_union(bounds, corner);
        }
        bb_buffer.data[i].bounds = bounds;

        // find center point
        Vec2F32 center = {};
        for (U32 j = 0; j < Corner_COUNT; ++j)
        {
            RoadSegmentCorners* seg = &road_segment_buffer[i];
            Vec2F32 corner = seg->corners[j];
            center = add_2f32(center, corner);
        }
        bb_buffer.data[i].center = scale_2f32(center, 1.0f / (F32)Corner_COUNT);
    }

    RoadBvhContext* bvh_ctx = PushStruct(scratch.arena, RoadBvhContext);
    bvh_ctx->road_segment_buffer = road_segment_buffer;
    bvh_ctx->bb_buffer = bb_buffer;

    RoadSegmentNode* root = PushStruct(bvh->arena, RoadSegmentNode);
    bvh_ctx->root = root;
    root->bounds = _road_bounds_union(bb_buffer, 0, bb_buffer.size);
    root->start_idx = 0;
    root->end_idx = bb_buffer.size;

    SLLStackPush(bvh_ctx->stack, root);

    Span<RoadSegmentCorners> road_segment_buffer_sorted =
        span_alloc<RoadSegmentCorners>(bvh->arena, bvh_ctx->road_segment_buffer.size);
    while (bvh_ctx->stack)
    {
        RoadSegmentNode* node = bvh_ctx->stack;
        SLLStackPop(bvh_ctx->stack);

        U32 num_elem = node->end_idx - node->start_idx;

        if (num_elem <= leaf_bb_max)
        {
            for (U32 i = node->start_idx; i < node->end_idx; ++i)
            {
                // copy road segment corners from bb_buffer index to sorted buffer
                BoundingBox bb = bvh_ctx->bb_buffer.data[i];
                road_segment_buffer_sorted.data[i] = bvh_ctx->road_segment_buffer.data[bb.idx];
            }
            continue;
        }

        Axis2 split_axis = _road_split_axis_find(bvh_ctx->bb_buffer, node->start_idx, node->end_idx);
        U32 split_idx = node->start_idx + (num_elem) / 2;
        _road_quick_select(bb_buffer, (U32)split_axis, node->start_idx, node->end_idx, split_idx);

        Rng2F32 idx_range = rng_2f32(V2F32(node->start_idx, split_idx), V2F32(split_idx, node->end_idx));

        for (U32 i = 0; i < ArrayCount(idx_range.v); ++i)
        {
            node->children[i] = PushStruct(bvh->arena, RoadSegmentNode);
            node->children[i]->start_idx = idx_range.min.v[i];
            node->children[i]->end_idx = idx_range.max.v[i];
            node->children[i]->bounds =
                _road_bounds_union(bb_buffer, node->children[i]->start_idx, node->children[i]->end_idx);
        }

        SLLStackPush(bvh_ctx->stack, node->children[1]);
        SLLStackPush(bvh_ctx->stack, node->children[0]);
    }

    bvh->root = bvh_ctx->root;
    bvh->road_segment_buffer_sorted = road_segment_buffer_sorted;
}

g_internal bool
_road_link_key_less(const RoadLinkSortKey& a, const RoadLinkSortKey& b) noexcept
{
    if (a.from != b.from) return a.from < b.from;
    if (a.to != b.to) return a.to < b.to;
    if (a.origid != b.origid) return a.origid < b.origid;
    return a.link_index < b.link_index;
}

g_internal Span<RoadSegmentCorners>
_road_corners_build(Arena* arena, const simulation::NetworkGeometryView& network,
                    F32 default_road_width, const glm::dmat4& ecef_to_local, U64 object_id_base) noexcept
{
    prof_scope_marker;
    Assert(network.links.size <= U32(-1));
    ScratchScope scratch = ScratchScope(&arena, 1);
    Span<RoadLinkSortKey> keys = span_alloc<RoadLinkSortKey>(scratch.arena, network.links.size);
    Span<B32> paired = span_alloc<B32>(scratch.arena, network.links.size);
    for (U32 index = 0; index < keys.size; ++index)
    {
        const auto& link = network.links.data[index];
        keys[index] = {index, Min(link.from_node, link.to_node), Max(link.from_node, link.to_node), link.origid};
    }
    if (keys.size > 1) std::sort(keys.data, keys.data + keys.size, _road_link_key_less);
    U32 ambiguous_groups = 0;
    for (U64 begin = 0; begin < keys.size;)
    {
        U64 end = begin + 1;
        while (end < keys.size && keys[end].from == keys[begin].from && keys[end].to == keys[begin].to &&
               keys[end].origid == keys[begin].origid)
            ++end;
        if (end - begin == 2)
        {
            const auto& first = network.links.data[keys[begin].link_index];
            const auto& second = network.links.data[keys[begin + 1].link_index];
            if (first.from_node != first.to_node && first.from_node == second.to_node && first.to_node == second.from_node)
                paired[keys[begin].link_index] = paired[keys[begin + 1].link_index] = true;
            else ++ambiguous_groups;
        }
        else if (end - begin > 2) ++ambiguous_groups;
        begin = end;
    }
    if (ambiguous_groups) log_user_error(push_str8f(scratch.arena, "Road geometry: %u ambiguous endpoint/origid groups; links kept separate.\n", ambiguous_groups));

    // Offset in the city's tangent plane, so width is independent of ECEF axis orientation.
    Span<RoadSegmentCorners> corners = span_alloc<RoadSegmentCorners>(arena, network.links.size);
    U64 output_count = 0;
    U64 degenerate_count = 0;
    F64 half_width = (default_road_width > 0 ? default_road_width : 2.0f) * 0.5;
    for (U32 index = 0; index < network.links.size; ++index)
    {
        const auto& link = network.links.data[index];
        glm::dvec2 start(ecef_to_local * glm::dvec4(network.node_positions.data[link.from_node], 1.0));
        glm::dvec2 end(ecef_to_local * glm::dvec4(network.node_positions.data[link.to_node], 1.0));
        glm::dvec2 direction = end - start;
        F64 distance_squared = glm::dot(direction, direction);
        if (distance_squared <= 1e-12)
        {
            ++degenerate_count;
            continue;
        }
        glm::dvec2 offset = glm::dvec2(direction.y, -direction.x) * (half_width / std::sqrt(distance_squared));
        glm::dvec2 opposite = paired[index] ? glm::dvec2(0.0) : -offset;
        glm::dvec2 vertices[] = {start + offset, end + offset, end + opposite, start + opposite};
        RoadSegmentCorners& segment = corners[output_count++];
        segment.object_id = object_id_base + index;
        segment.link_index = index;
        segment.road_info.accessibility = (F32)link.accessibility;
        segment.road_info.has_accessibility = link.has_accessibility;
        for (U32 corner = 0; corner < RoadSegmentCornerCoord_Count; ++corner)
            segment.corners[corner] = vec_2f32((F32)vertices[corner].x, (F32)vertices[corner].y);
    }
    if (degenerate_count) log_user_error(push_str8f(scratch.arena,
                                                    "Road geometry: %llu links have no planar length; replay links retained.\n",
                                                    (unsigned long long)degenerate_count));
    corners.size = output_count;
    return corners;
}
} // namespace city
