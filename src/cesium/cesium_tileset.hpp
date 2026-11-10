#pragma once

#include "core_inc.hpp"
#include "base/base_container.hpp"
#include "base/base_core.hpp"
#include "render/render.hpp"
#include "city/tile_bvh.hpp"

namespace cesium
{

struct TilesetRenderer;

typedef B32 (*TileMeshProcessFunc)(Arena* arena, Buffer<render::TileVertex> vertices, Buffer<U32> indices,
                                   void* user_data, render::TileMeshParts* out_mesh);

struct TileMeshProcessor
{
    TileMeshProcessFunc func;
    void* user_data;
};

struct RasterTileInfo
{
    const CesiumGltf::ImageAsset& image;
    const std::any& renderer_options;

    RasterTileInfo(const CesiumGltf::ImageAsset& image, const std::any& renderer_options)
        : image(image), renderer_options(renderer_options)
    {
    }
};

struct TileRasterOverlayAttachment
{
    TileRasterOverlayAttachment* next;

    const CesiumRasterOverlays::RasterOverlayTile* raster_tile;
    void* raster_renderer_resources;

    render::Handle texture_handle;

    S32 overlay_texture_coordinate_id;
    glm::dvec2 translation;
    glm::dvec2 scale;
};

struct TileDrawBatch
{
    TileDrawBatch* next;

    Buffer<render::TileVertex> vertex_buffer_orig;
    Buffer<U32> index_buffer_orig;

    // Written to the load thread only
    city::TileMeshBvhEntry mesh_bvh_entries_load_temp[enum_idx(render::TileMeshKind::Count)];
    std::atomic<B32> has_load_replacement;

    render::TilePipelineData render_data; // Shared material, overlay, and draw state for both parts.
    // Prepared with the mesh on the worker and published by GPU completion.
    city::TileMeshBvhEntry mesh_bvh_entries[enum_idx(render::TileMeshKind::Count)];
};

struct TileLoadCompletion;

struct TileRenderResources
{
    TileRenderResources* next;
    TileRenderResources* prev;
    TileRenderResources* render_next;
    TileRenderResources* gpu_work_done_next;
    Arena* arena;
    PoolHandle tileset_handle;
    // Set on the owner thread after initial GPU upload completion.
    city::TileBvh* tile_bvh;
    // Owner-thread marker for membership in the current tile draw list.
    U64 bvh_draw_frame;
    U64 tile_mesh_processor_generation;
    U64 tile_mesh_processor_pending_generation;
    std::atomic<U32> to_be_dealloced; // this is set to true (not null) in cesium free

    TileDrawBatch* batch_first;
    TileDrawBatch* batch_last;

    TileRasterOverlayAttachment* raster_overlay_first;
    TileLoadCompletion* load_completion;

    // Owner-thread references keep the last displayed geometry and imagery resident.
    TileRenderResources* retained_next;
    const Cesium3DTilesSelection::Tile* retained_tile;
    const CesiumRasterOverlays::RasterOverlayTile* retained_raster_tile;
    const CesiumRasterOverlays::RasterOverlayTile* applied_raster_tile;
    U64 draw_selection_frame;
};

struct TileDrawSelection
{
    TileDrawSelection* next;
    const Cesium3DTilesSelection::Tile* tile;
    TileRenderResources* render_data;
    F32 lod_visibility;
    B32 is_fading_out;
    B32 ready;
    B32 fallback;
    B32 excluded;
};

struct TileLoadCompletion
{
    CesiumAsync::Promise<Cesium3DTilesSelection::TileLoadResultAndRenderResources> promise;
    Cesium3DTilesSelection::TileLoadResult tile_load_result;
};

struct RasterRenderResource
{
    render::BBoxDraw draw;
    RasterRenderResource* active_next;
};

struct TilesetRenderer
{
    Allocator allocator;
    city::TileBvh* tile_bvh;
    render::TileBvhHandle ready_tile_bvh;
    U64 bvh_draw_frame;

    TileMeshProcessor tile_mesh_processor;
    std::atomic<B32> tile_mesh_processor_enabled;
    std::atomic<U64> tile_mesh_processor_generation;
    // Owner-thread identity for tracked road reprocessing. Initial tile loads
    // never borrow this BVH; their original surface remains available.
    PoolHandle road_bvh_handle;

    // One entry: custom geometry from URL/ion asset ID, otherwise default ion terrain.
    Buffer<Cesium3DTilesSelection::Tileset*> tilesets;
    CesiumAsync::ITaskProcessor* task_processor;
    CesiumUtility::CreditSystem* credit_system;
    CesiumAsync::AsyncSystem async_system;

    glm::dmat4 ecef_to_local;
    glm::dmat4 local_to_ecef;

    // Reserved for terrain/custom height alignment; sampling is disabled with one tileset.
    F64 height_offset;
    // Main-thread teardown state: stop view updates while outstanding loads drain.
    B32 destruction_requested;

    // tiles access from main thread
    TileRenderResources* tile_to_show_first;
    TileRenderResources* tile_to_show_last;
    U32 tiles_to_show_count;
    U64 tile_draw_batch_id_counter;

    RasterRenderResource* active_raster_resource_first;
    TileRenderResources* retained_tile_first;
    U64 draw_selection_frame;
};

// Lifecycle
void
tileset_renderer_create(TilesetRenderer* tileset, PoolHandle tileset_handle, async::ThreadPool* threads,
                        String8 url, F64 origin_longitude, F64 origin_latitude, F64 origin_height,
                        S64 tileset_ion_asset_id, U64 cache_byte_size);
// Poll on the render thread until true; keep the renderer alive between calls.
B32
tileset_renderer_destroy(TilesetRenderer* renderer);
void
tileset_tile_mesh_processor_set(TilesetRenderer* renderer, TileMeshProcessor processor);
void
tileset_tile_mesh_processor_enabled_set(TilesetRenderer* renderer, B32 enabled);
// Update and rendering
void
tileset_pump_async(TilesetRenderer* renderer);
void
tileset_update_view(TilesetRenderer* renderer, PoolHandle camera_handle, F64 delta_time);

void
tileset_render_resources_release(TileRenderResources* list);

void
tile_draw_selection_push(Arena* arena, TileDrawSelection** first, TileDrawSelection** last,
                          const Cesium3DTilesSelection::Tile& tile, B32 is_fading_out,
                          B32 raster_overlay_enabled);

void
tile_draw_selection_resolve(Arena* arena, TileDrawSelection** first, TileDrawSelection** last,
                             TileRenderResources* retained_first, B32 raster_overlay_enabled);

void
tile_draw_selection_commit(TilesetRenderer* renderer, TileDrawSelection* selection);

void
tileset_renderer_retained_tiles_prune(TilesetRenderer* renderer, U64 draw_frame);

// Private functions
g_internal TileRenderResources*
_tile_render_data_from_gltf(const CesiumGltf::Model& model, const glm::dmat4& ecef_to_local,
                            const glm::dmat4& tile_transform, CesiumGeometry::Axis gltf_up_axis,
                            render::ThreadWorkerCmdCtx* thread_input, TileMeshProcessor mesh_processor,
                            U64 mesh_processor_generation);

g_internal RasterRenderResource*
_render_raster_tile_record(render::ThreadWorkerCmdCtx* thread_input, RasterTileInfo* tile_info);

g_internal Rng3F32
_tile_local_bounds_get(const Cesium3DTilesSelection::Tile& tile, const CesiumGeospatial::Ellipsoid& ellipsoid,
                       const glm::dmat4& ecef_to_local);

g_internal void
_tileset_renderer_initialize(TilesetRenderer* tileset, async::ThreadPool* threads, F64 origin_longitude,
                             F64 origin_latitude, F64 origin_height);

g_internal Cesium3DTilesSelection::TilesetExternals
_tileset_externals_create(TilesetRenderer* tileset, PoolHandle tileset_handle);

g_internal Cesium3DTilesSelection::TilesetOptions
_tileset_options_create(U64 cache_byte_size);

g_internal void
_tileset_renderer_raster_resource_track(TilesetRenderer* renderer, RasterRenderResource* resource);

g_internal B32
_tileset_renderer_raster_resource_untrack(TilesetRenderer* renderer, RasterRenderResource* resource);

g_internal void
_tile_load_gpu_work_done(render::ThreadWorkerCmdCtx* thread_input);
} // namespace cesium
