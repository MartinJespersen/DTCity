#include "core_inc.hpp"
#include "base/base_container.hpp"
#include "base/base_container_templates.hpp"
#include "base/base_lists.hpp"
#include "base/base_lists_templates.hpp"
#include "utility/utility_inc.hpp"
#include "async/async_inc.hpp"
#include "render/render_inc.hpp"
#include "draw/draw.hpp"
#include "misc/misc_inc.hpp"
#include "gltfw/gltfw.hpp"
#include "cesium/cesium_tileset.hpp"
#include "city/city_inc.hpp"
#include "city/city.hpp"
#include "city/tile_bvh.hpp"
#include "base/base_allocator.hpp"
#include "base/base_core.hpp"
#include "base/base_arena.hpp"
#include "base/base_allocator_templates.hpp"
#include "render/tile_bvh.hpp"
#include "entrypoint.hpp"

namespace city
{

Vec2F64
city_area_wgs84_get(const AreaConfig* config)
{
    switch (config->coordinate_type)
    {
        case AreaCoordinateType::Wgs84: return config->wgs84;
        case AreaCoordinateType::Utm:
        {
            Vec2F64 wgs84 = util::util_wgs84_from_utm(config->utm);
            return wgs84;
        }
        default: InvalidPath;
    }
    return {};
}

void
city_init(City* city)
{
    // The city allocator owns the same lifetime as the original city arena.
    city->allocator = new Allocator({arena_default_reserve_size, arena_default_commit_size, arena_default_flags});
    Arena* arena = city->allocator->arena;
    Debug_SetName(arena, "city arena");
    city->arena = arena;
    city->road_input = city->allocator->make<RoadBuildInput>();
    city->tile_bvh = city->allocator->make<TileBvh>();
    city->all_agent_scale_factor = 1.0f;
    city->agent_system = new AgentSystem(arena, 16);
    city->agent_system->simulation_create(10000);
}

void
city_area_streaming_begin(City* city, const AreaConfig* area_config)
{
    Assert(city);
    Assert(area_config);

    String8 tileset_url = {};
    S64 ion_asset_id = 0;
    switch (area_config->tileset_source)
    {
        case AreaTilesetSource::Terrain: break;
        case AreaTilesetSource::Path:
        {
            tileset_url = area_config->tileset_path;
            Assert(tileset_url.size > 0);
        }
        break;
        case AreaTilesetSource::IonAsset:
        {
            ion_asset_id = area_config->tileset_ion_asset_id;
            Assert(ion_asset_id > 0);
        }
        break;
        default: InvalidPath;
    }

    Context* ctx = dt_ctx_get();
    PoolHandle tileset_handle =
        tile_load_streaming_begin(ctx->tile_load_state, tileset_url, city->bbox, ion_asset_id, MB(256));
    city->tileset_handle = tileset_handle;

    cesium::TilesetRenderer* tileset = {};
    B32 tileset_exists = ctx->tile_load_state->tileset_pool->item_from_handle(tileset_handle, &tileset);
    if (tileset_exists)
        tileset->tile_bvh = city->tile_bvh;
    if (tileset_exists)
    {
        for (AgentVisualState& simulation : city->agent_system->simulations)
            city->agent_system->height_updates_start(simulation);
    }
}

B32
city_area_streaming_end(City* city)
{
    Assert(city);

    Context* ctx = dt_ctx_get();
    _city_roads_reset(city);
    for (AgentVisualState& simulation : city->agent_system->simulations)
        city->agent_system->height_updates_stop(simulation);
    B32 destroyed = tile_load_streaming_end(ctx->tile_load_state, city->tileset_handle);
    return destroyed;
}

void
city_build(City* city, Rng2F64 bbox, String8 tileset_url)
{
    city->bbox = bbox;
    city->tileset_url = push_str8_copy(city->arena, tileset_url);

    // cesium init
    Vec2F64 bbox_center = {.x = (bbox.min.x + bbox.max.x) * 0.5, .y = (bbox.min.y + bbox.max.y) * 0.5};
    CesiumGeospatial::Cartographic origin_cartographic(glm::radians(bbox_center.x), glm::radians(bbox_center.y), 0);
    CesiumGeospatial::LocalHorizontalCoordinateSystem local_coord = CesiumGeospatial::LocalHorizontalCoordinateSystem(
        origin_cartographic, CesiumGeospatial::LocalDirection::East, CesiumGeospatial::LocalDirection::North,
        CesiumGeospatial::LocalDirection::Up);
    glm::dmat4 ecef_to_local = local_coord.getEcefToLocalTransformation();

    city->road_input->ecef_to_local = ecef_to_local;
    city->road_input->default_road_width = 2.0f;
    // Scenario roads have no OSM/MobilityAPI request or cache dependency.
}

void
city_update(City* city, async::ThreadPool* thread_pool, RoadOverlayOption road_overlay_option, Vec2U32 framebuffer_dim,
            const AreaConfig* city_config, const simulation::NetworkGeometrySnapshot& network,
            const simulation::LinkOccupancyFrame& occupancy)
{
    prof_scope_marker;
    Context* ctx = dt_ctx_get();
    draw::DrawFrame* draw_frame = draw::draw_frame_get();

    // Retire the previous network before publishing any completed road task.
    if (city->road_input->network.view.generation != network.view.generation ||
        city->road_input->network.owner != network.owner)
    {
        _city_roads_reset(city);
        city->road_input->network = network;
    }
    city_tasks_collect(city, true);

    U64 hovered_object_id = render::latest_hovered_object_id_get();

    if (network.owner && !city->road_building_started)
    {
        city->road_building_started = true;
        DEBUG_LOG("Scenario road build scheduled");
        async::AsyncTaskStatus<RoadBuildTask>* road_building_task =
            ctx->road_context->create(thread_pool, *city->road_input);
        city->road_build_task = road_building_task;
        AsyncCityTask* road_task_list_elem = PushStruct(city->arena, AsyncCityTask);
        road_task_list_elem->type = AsyncTaskType::Road;
        road_task_list_elem->road = road_building_task;
        DLLPushBack(city->task_list.first, city->task_list.last, road_task_list_elem);
    }

    // input:
    // - Bounding box (in 3D to include height)
    //  - Using local coordinates from cesium library?
    // - texture handle of texture to use
    //

    Road* road = {};
    bool road_exists = ctx->road_context->get(city->road, &road);
    B32 road_overlay_changed = road_exists && road->overlay_option_cur != road_overlay_option;
    city->road_building_done = ctx->road_context->update(city->road, road_overlay_option);
    ctx->road_context->agent_counts_update(city->road, occupancy);
    PoolHandle road_bvh = road_exists ? road->bvh_handle : PoolHandle{};
    F64 delta_time = ctx->time->time_delta_constant_sec;
    tile_load_update(ctx->tile_load_state, city->tileset_handle, road_bvh,
                     draw_frame->camera_resource_handle, city->road_building_done, road_overlay_changed,
                     road_overlay_option, delta_time);

    // Tile completion callbacks only queue registry changes. Advance the hierarchy
    // once per frame, including frames with no new entries, without waiting.
    render::TileBvhHandle ready_tile_bvh = city->tile_bvh->update({}, {});

    // Update and render Cesium 3D Tiles ////////////
    cesium::TilesetRenderer* tileset = {};
    B32 tileset_exists = ctx->tile_load_state->tileset_pool->item_from_handle(city->tileset_handle, &tileset);
    if (tileset_exists && !tileset->destruction_requested)
    {
        tileset->ready_tile_bvh = ready_tile_bvh;

        U32 hovered_link = 0;
        if (road_exists && !city->no_gui_focus && road->network.owner &&
            road->link_from_object(hovered_object_id, &hovered_link))
        {
            const simulation::Network& source = *road->network.owner;
            const simulation::NetworkLink& link = source.links[hovered_link];
            const auto from_id = source.nodes[link.from].id;
            const auto to_id = source.nodes[link.to].id;
            ImGui::PushFont(nullptr, 18.0f);
            ImGui::Begin("Road Info", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
            ImGui::Text("Scenario link: %.*s", (int)link.id.size(), link.id.data());
            ImGui::Text("From: %.*s", (int)from_id.size(), from_id.data());
            ImGui::Text("To: %.*s", (int)to_id.size(), to_id.data());
            if (link.has_accessibility) ImGui::Text("Accessibility: %.4f", link.accessibility);
            else ImGui::TextUnformatted("Accessibility: Unavailable");
            ImGui::Text("Vehicles: %u", road->link_counts[hovered_link]);
            ImGui::Text("Length: %.2f m", link.length);
            ImGui::Text("Free-flow speed: %.2f m/s", link.speed);
            if (!link.origid.empty())
                ImGui::Text("Source road: %.*s", (int)link.origid.size(), link.origid.data());
            ImVec2 window_size = ImGui::GetWindowSize();
            ImGui::SetWindowPos(ImVec2((F32)framebuffer_dim.x - window_size.x, 0), ImGuiCond_Always);
            ImGui::End();
            ImGui::PopFont();
        }
        // always drawn tiles
        for (cesium::TileRenderResources* tile = tileset->tile_to_show_first; tile; tile = tile->render_next)
        {
            prof_scope_marker_named("tile draw scope");
            for (cesium::TileDrawBatch* batch = tile->batch_first; batch; batch = batch->next)
            {
                B32 is_map_tile = has_flag(batch->render_data.pipeline_bits, render::TilePipelineBits::IsMapTile);
                if (is_map_tile)
                {
                    if (city_config->bbox_clipping_enabled)
                    {
                        batch->render_data.height_offset = -tileset->height_offset;
                    }

                    _city_tile_batch_draw(city, tileset, batch, road_overlay_option);
                }
            }
        }

        // custom tile draw
        {
            prof_scope_marker_named("custom tile draw scope");
            // custom tile depth only with depth compare always
            for (cesium::TileRenderResources* tile = tileset->tile_to_show_first; tile; tile = tile->render_next)
            {
                for (cesium::TileDrawBatch* batch = tile->batch_first; batch; batch = batch->next)
                {
                    B32 is_custom_tile =
                        has_flag(batch->render_data.pipeline_bits, render::TilePipelineBits::IsMapTile) == false;
                    if (is_custom_tile)
                    {
                        batch->render_data.pipeline_bits |= render::TilePipelineBits::ColorDisable;
                        batch->render_data.depth_test_compare = render::DepthCompare::Always;
                        _city_tile_batch_draw(city, tileset, batch, road_overlay_option);
                    }
                }
            }
            // draw custom tiles with depth diabled but color enabled
            for (cesium::TileRenderResources* tile = tileset->tile_to_show_first; tile; tile = tile->render_next)
            {
                for (cesium::TileDrawBatch* batch = tile->batch_first; batch; batch = batch->next)
                {
                    B32 is_custom_tile =
                        has_flag(batch->render_data.pipeline_bits, render::TilePipelineBits::IsMapTile) == false;
                    if (is_custom_tile)
                    {
                        batch->render_data.pipeline_bits &= (~render::TilePipelineBits::ColorDisable);
                        batch->render_data.depth_test_compare = render::DepthCompare::LessOrEqual;
                        _city_tile_batch_draw(city, tileset, batch, road_overlay_option);
                    }
                }
            }
        }

        // Vehicle model loading is independent of scenario road construction.
        if (city->agent_creation_started == false)
        {
            Debug_SetName(tileset->allocator.arena, "Cesium Tileset Allocator arena");
            auto model_load_task = std::make_unique<AgentModelLoadTask>();
            AgentRenderResources* render_resources = &model_load_task->config;
            render_resources->asset_dir = push_str8_copy(city->arena, ctx->data_subdirs.data[dt_DataDirType::Assets]);
            render_resources->texture_dir =
                push_str8_copy(city->arena, ctx->data_subdirs.data[dt_DataDirType::Texture]);
            render_resources->agent_config[enum_class_s32(simulation::AgentType::Car)] = {
                .asset_file_name = S("car.glb"), .model_forward_dir = glm::vec3(0.0, 0.0, 1.0)};
            render_resources->agent_config[enum_class_s32(simulation::AgentType::Bicycle)] = {.asset_file_name = S("bike.glb"),
                                                                                  .model_forward_dir =
                                                                                      glm::vec3(-1.0, 0.0, 0.0),
                                                                                  .model_to_world_scale = 1.0};
            async::AsyncTaskStatus<AgentModelLoadTask>* agent_task_state =
                async::async_task_run(ctx->thread_pool, agent_models_load_task, std::move(model_load_task), "Agent Model Load");

            AsyncCityTask* car_sim_task_list_elem = PushStruct(city->arena, AsyncCityTask);
            car_sim_task_list_elem->type = AsyncTaskType::CarSim;
            car_sim_task_list_elem->agent_sim_task = agent_task_state;
            DLLPushBack(city->task_list.first, city->task_list.last, car_sim_task_list_elem);

            city->agent_creation_started = true;
        }
    }
}

void
city_release(City* city)
{
    // Final shutdown has no frame loop, so drain GPU work explicitly here.
    B32 streaming_ended = false;
    while (!streaming_ended || city->task_list.first)
    {
        async::thread_pool_main_thread_queue_drain(dt_ctx_get()->thread_pool);
        render::gpu_work_update();
        streaming_ended = city_area_streaming_end(city);
        // Road tasks retain their input network. Discard late results on the
        // main thread before releasing the renderer and city task list.
        city_tasks_collect(city, false);
    }
    Assert(!city->task_list.first);
    dt_ctx_get()->road_context->release(city->road, dt_ctx_get()->tile_load_state->polygon_bvh_pool);
    city->road = {};
    delete city->agent_system;
    city->agent_system = {};

    if (city->tile_bvh)
    {
        // Pending tile reprocessing can drain after this city is released. Detach
        // callbacks before releasing the registry; worker BVH snapshots own their buffers.
        Context* ctx = dt_ctx_get();
        for (cesium::TileRenderResources* tile = ctx->tile_load_state->tile_first; tile; tile = tile->next)
        {
            if (tile->tile_bvh == city->tile_bvh)
                tile->tile_bvh = {};
        }
        city->tile_bvh->destroy();
        city->tile_bvh = {};
    }
    delete city->allocator;
    city->allocator = {};
    city->arena = {};
}

void
city_tasks_collect(City* city, bool publish_results)
{
    for (AsyncCityTask* task = city->task_list.first; task;)
    {
        AsyncCityTask* next_task = task->next;
        bool task_done = false;
        switch (task->type)
        {
            case AsyncTaskType::Road:
            {
                if (auto completed = async::async_task_take_completed(task->road))
                {
                    task_done = true;
                    const auto& completed_network = completed->user_data->input.network;
                    const auto& desired_network = city->road_input->network;
                    bool current = task->road == city->road_build_task &&
                                   completed_network.view.generation == desired_network.view.generation &&
                                   completed_network.owner == desired_network.owner;
                    if (current) city->road_build_task = {};
                    if (!completed->error && publish_results && current)
                    {
                        Context* ctx = dt_ctx_get();
                        city->road = ctx->road_context->publish(completed->user_data.get(),
                                                                ctx->tile_load_state->polygon_bvh_pool);
                    }
                    if (completed->error && publish_results && current)
                        ERROR_LOG("Scenario road build failed: %.*s", str8_varg(completed->error_message));
                }
            }
            break;
            case AsyncTaskType::CarSim:
            {
                if (auto completed = async::async_task_take_completed(task->agent_sim_task))
                {
                    task_done = true;
                    AgentModelLoadTask* model_load_task = completed->user_data.get();
                    if (!completed->error && publish_results)
                    {
                        city->agent_system->render_resources =
                            std::make_unique<AgentRenderResources>(std::move(model_load_task->config));
                        for (AgentVisualState& simulation : city->agent_system->simulations)
                            for (AgentVisual& agent : simulation.visuals)
                                agent.transform_dirty = true;
                    }
                }
            }
            break;
            case AsyncTaskType::None: InvalidPath; break;
        }
        if (task_done)
        {
            DLLRemove(city->task_list.first, city->task_list.last, task);
        }
        task = next_task;
    }
}

g_internal async::AsyncTaskContinuation<AgentModelLoadTask>
agent_models_load_task(async::ThreadInfo info, async::AsyncTaskStatus<AgentModelLoadTask>* status)
{
    (void)info;
    city::agent_models_load(status->user_data.get());
    return {};
}
g_internal Rng3F32
_agent_world_bounds_from_transform(Rng3F32 model_bounds, glm::mat4 model_transform)
{
    Rng3F32 world_bounds = {};
    for (U32 corner_idx = 0; corner_idx < 8; corner_idx++)
    {
        glm::vec4 model_corner = glm::vec4(corner_idx & 1 ? model_bounds.max.x : model_bounds.min.x,
                                           corner_idx & 2 ? model_bounds.max.y : model_bounds.min.y,
                                           corner_idx & 4 ? model_bounds.max.z : model_bounds.min.z, 1.0f);
        glm::vec4 world_corner = model_transform * model_corner;
        Vec3F32 world_pos = {world_corner.x, world_corner.y, world_corner.z};
        if (corner_idx == 0)
        {
            world_bounds = r3f32(world_pos, world_pos);
        }
        else
        {
            world_bounds.min.x = Min(world_bounds.min.x, world_pos.x);
            world_bounds.min.y = Min(world_bounds.min.y, world_pos.y);
            world_bounds.min.z = Min(world_bounds.min.z, world_pos.z);
            world_bounds.max.x = Max(world_bounds.max.x, world_pos.x);
            world_bounds.max.y = Max(world_bounds.max.y, world_pos.y);
            world_bounds.max.z = Max(world_bounds.max.z, world_pos.z);
        }
    }
    return world_bounds;
}

g_internal render::SamplerInfo
sampler_from_cgltf_sampler(gltfw_Sampler sampler)
{
    render::Filter min_filter = render::Filter_Nearest;
    render::Filter mag_filter = render::Filter_Nearest;
    render::MipMapMode mipmap_mode = render::MipMapMode_Nearest;
    render::SamplerAddressMode address_mode_u = render::SamplerAddressMode_Repeat;
    render::SamplerAddressMode address_mode_v = render::SamplerAddressMode_Repeat;

    switch (sampler.min_filter)
    {
        default: break;
        case cgltf_filter_type_nearest:
        {
            min_filter = render::Filter_Nearest;
            mag_filter = render::Filter_Nearest;
            mipmap_mode = render::MipMapMode_Nearest;
        }
        break;
        case cgltf_filter_type_linear:
        {
            min_filter = render::Filter_Linear;
            mag_filter = render::Filter_Linear;
            mipmap_mode = render::MipMapMode_Nearest;
        }
        break;
        case cgltf_filter_type_nearest_mipmap_nearest:
        {
            min_filter = render::Filter_Nearest;
            mag_filter = render::Filter_Nearest;
            mipmap_mode = render::MipMapMode_Nearest;
        }
        break;
        case cgltf_filter_type_linear_mipmap_nearest:
        {
            min_filter = render::Filter_Linear;
            mag_filter = render::Filter_Linear;
            mipmap_mode = render::MipMapMode_Nearest;
        }
        break;
        case cgltf_filter_type_nearest_mipmap_linear:
        {
            mag_filter = render::Filter_Nearest;
            min_filter = render::Filter_Nearest;
            mipmap_mode = render::MipMapMode_Linear;
        }
        break;
        case cgltf_filter_type_linear_mipmap_linear:
        {
            min_filter = render::Filter_Linear;
            mag_filter = render::Filter_Linear;
            mipmap_mode = render::MipMapMode_Linear;
        }
        break;
    }

    if (sampler.mag_filter != sampler.min_filter)
    {
        switch (sampler.mag_filter)
        {
            default: break;
            case cgltf_filter_type_nearest_mipmap_nearest:
            {
                mag_filter = render::Filter_Nearest;
            }
            break;
            case cgltf_filter_type_linear_mipmap_nearest:
            {
                mag_filter = render::Filter_Linear;
            }
            break;
            case cgltf_filter_type_nearest_mipmap_linear:
            {
                mag_filter = render::Filter_Nearest;
            }
            break;
            case cgltf_filter_type_linear_mipmap_linear:
            {
                mag_filter = render::Filter_Linear;
            }
            break;
            case cgltf_filter_type_nearest:
            {
                mag_filter = render::Filter_Nearest;
            }
            break;
            case cgltf_filter_type_linear:
            {
                mag_filter = render::Filter_Linear;
            }
            break;

                break;
        }
    }

    switch (sampler.wrap_s)
    {
        case cgltf_wrap_mode_clamp_to_edge: address_mode_u = render::SamplerAddressMode_ClampToEdge; break;
        case cgltf_wrap_mode_repeat: address_mode_u = render::SamplerAddressMode_Repeat; break;
        case cgltf_wrap_mode_mirrored_repeat: address_mode_u = render::SamplerAddressMode_MirroredRepeat; break;
    }
    switch (sampler.wrap_t)
    {
        case cgltf_wrap_mode_clamp_to_edge: address_mode_v = render::SamplerAddressMode_ClampToEdge; break;
        case cgltf_wrap_mode_repeat: address_mode_v = render::SamplerAddressMode_Repeat; break;
        case cgltf_wrap_mode_mirrored_repeat: address_mode_v = render::SamplerAddressMode_MirroredRepeat; break;
    }

    render::SamplerInfo sampler_info = {.min_filter = min_filter,
                                        .mag_filter = mag_filter,
                                        .mip_map_mode = mipmap_mode,
                                        .address_mode_u = address_mode_u,
                                        .address_mode_v = address_mode_v};

    return sampler_info;
}

g_internal void
_city_roads_reset(City* city)
{
    // Abandoned tasks stay in the main-thread completion list: their results may
    // own GPU handles, whose deferred deletion queues are main-thread owned.
    auto* ctx = dt_ctx_get();
    ctx->road_context->release(city->road, ctx->tile_load_state->polygon_bvh_pool);
    city->road = {};
    city->road_input->network = {};
    city->road_build_task = {};
    city->road_building_started = false;
    city->road_building_done = false;
}

g_internal void
_city_tile_batch_draw(City* city, cesium::TilesetRenderer* tileset, cesium::TileDrawBatch* batch,
                      RoadOverlayOption overlay_option)
{
    prof_frame_marker;
    for (U32 part = 0; part < ArrayCount(batch->mesh_bvh_entries); ++part)
    {
        TileMeshBvhEntry& entry = batch->mesh_bvh_entries[part];
        if (entry.triangle_count == 0)
            continue;

        render::TilePipelineData pipeline = batch->render_data;
        pipeline.mesh_kind = (render::TileMeshKind)part;
        pipeline.vertex_buffer_render_handle = entry.mesh.vertex_buffer_handle;
        pipeline.index_buffer_render_handle = entry.mesh.index_buffer_handle;
        pipeline.index_count = entry.triangle_count * 3;
        // A tile can still carry the previous scenario's classification while
        // its replacement loads. Draw it as surface until its indices match.
        Road* road = {};
        bool current_road = city->road_building_done &&
                            dt_ctx_get()->road_context->get(city->road, &road) &&
                            road->bvh_handle == tileset->road_bvh_handle &&
                            entry.mesh_revision == tileset->tile_mesh_processor_generation.load(std::memory_order_acquire);
        if (pipeline.mesh_kind == render::TileMeshKind::Road && current_road)
            dt_ctx_get()->road_context->pipeline_add(city->road, &pipeline, overlay_option);
        else
        {
            pipeline.mesh_kind = render::TileMeshKind::Surface;
            render::tile_pipeline_add(&pipeline);
        }
    }
}

} // namespace city
