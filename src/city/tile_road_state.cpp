#include "core_inc.hpp"
#include "city/tile_road_state.hpp"
#include "cesium/cesium_tileset.hpp"

namespace city
{
g_internal void
_tile_load_road_binding_update(cesium::TilesetRenderer* tileset, PoolHandle bvh_handle) noexcept
{
    // A changed BVH means all previous segment indices refer to another road
    // buffer, including when a pool slot is reused or the road is removed.
    PoolHandle previous = tileset->road_bvh_handle;
    if (previous.idx != bvh_handle.idx || previous.gen_id != bvh_handle.gen_id)
    {
        tileset->road_bvh_handle = bvh_handle;
        tileset->tile_mesh_processor_generation.fetch_add(1, std::memory_order_release);
    }
}

g_internal void
_tile_load_road_mesh_publish(cesium::TileRenderResources* tile, U64 current_generation) noexcept
{
    U64 completed_generation = tile->tile_mesh_processor_pending_generation;
    B32 publish = completed_generation != 0 && completed_generation == current_generation &&
                  !tile->to_be_dealloced.load();
    if (publish)
        tile->tile_mesh_processor_generation = completed_generation;
    tile->tile_mesh_processor_pending_generation = 0;

    for (cesium::TileDrawBatch* batch = tile->batch_first; batch; batch = batch->next)
    {
        if (!batch->has_load_replacement.load()) continue;
        // Complete surface/road pairs are published together. A stale upload
        // must not replace the current geometry or its query registry entries.
        for (U32 part = 0; part < ArrayCount(batch->mesh_bvh_entries); ++part)
        {
            TileMeshBvhEntry& entry = batch->mesh_bvh_entries[part];
            TileMeshBvhEntry& replacement = batch->mesh_bvh_entries_load_temp[part];
            TileMeshBvhEntry& discarded = publish ? entry : replacement;
            render::handle_destroy_deferred(discarded.mesh.vertex_buffer_handle);
            render::handle_destroy_deferred(discarded.mesh.index_buffer_handle);
            render::handle_destroy_deferred(discarded.triangle_bvh_buffer);
            if (publish)
            {
                replacement.handle = entry.handle;
                replacement.query_enabled = entry.query_enabled;
                entry = replacement;
                if (tile->tile_bvh)
                    tile->tile_bvh->replace(entry);
            }
            replacement = {};
        }
        batch->has_load_replacement.store(false);
    }
}
}
