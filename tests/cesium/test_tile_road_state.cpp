#include "cesium/cesium_tileset.hpp"
#include "city/tile_road_state.cpp"

static U32 tile_road_registry_replacements = 0;

// The transition must update the query registry only for an accepted upload.
// This test target uses a deterministic render backend and no GPU query work.
namespace city
{
TileBvh::TileBvh(Allocator* allocator) : allocator(allocator)
{
}

void
TileBvh::replace(const TileMeshBvhEntry&)
{
    ++tile_road_registry_replacements;
}
}

TEST_CASE("Road classification invalidates reused BVH slots and scenario removal")
{
    cesium::TilesetRenderer tileset = {
        .allocator = Allocator::create(), .async_system = CesiumAsync::AsyncSystem(nullptr)};
    city::_tile_load_road_binding_update(&tileset, {});
    CHECK(tileset.tile_mesh_processor_generation.load() == 0);

    city::_tile_load_road_binding_update(&tileset, {3, 1});
    CHECK(tileset.tile_mesh_processor_generation.load() == 1);
    city::_tile_load_road_binding_update(&tileset, {3, 1});
    CHECK(tileset.tile_mesh_processor_generation.load() == 1);

    // Reusing a pool index must still invalidate all old road segment indices.
    city::_tile_load_road_binding_update(&tileset, {3, 2});
    CHECK(tileset.tile_mesh_processor_generation.load() == 2);
    CHECK(tileset.road_bvh_handle.gen_id == 2);
    city::_tile_load_road_binding_update(&tileset, {});
    CHECK(tileset.tile_mesh_processor_generation.load() == 3);
    city::_tile_load_road_binding_update(&tileset, {});
    CHECK(tileset.tile_mesh_processor_generation.load() == 3);
    city::_tile_load_road_binding_update(&tileset, {3, 3});
    CHECK(tileset.tile_mesh_processor_generation.load() == 4);
    CHECK_FALSE(tileset.tile_mesh_processor_enabled.load());
    CHECK(tileset.tile_mesh_processor.func == nullptr);
}

TEST_CASE("Road uploads publish complete current meshes and discard stale resources")
{
    road_renderer = {};
    tile_road_registry_replacements = 0;
    Allocator owner = Allocator::create();
    city::TileBvh registry(&owner);
    cesium::TileDrawBatch batch = {};
    cesium::TileRenderResources tile = {};
    tile.tile_bvh = &registry;
    tile.batch_first = &batch;
    tile.tile_mesh_processor_generation = 4;
    tile.tile_mesh_processor_pending_generation = 7;
    batch.has_load_replacement.store(true);
    for (U32 part = 0; part < ArrayCount(batch.mesh_bvh_entries); ++part)
    {
        auto& original = batch.mesh_bvh_entries[part];
        original.handle = {part + 1, 2};
        original.query_enabled = true;
        original.mesh_revision = 4;
        original.triangle_count = 3;
        original.mesh.vertex_buffer_handle = render::Handle((void*)(U64)(1 + part * 3), 1, render::HandleType::Buffer);
        original.mesh.index_buffer_handle = render::Handle((void*)(U64)(2 + part * 3), 1, render::HandleType::Buffer);
        original.triangle_bvh_buffer = render::Handle((void*)(U64)(3 + part * 3), 1, render::HandleType::Buffer);
        auto& replacement = batch.mesh_bvh_entries_load_temp[part];
        replacement.mesh_revision = 7;
        replacement.triangle_count = 9;
        replacement.mesh.vertex_buffer_handle = render::Handle((void*)(U64)(7 + part * 3), 1, render::HandleType::Buffer);
        replacement.mesh.index_buffer_handle = render::Handle((void*)(U64)(8 + part * 3), 1, render::HandleType::Buffer);
        replacement.triangle_bvh_buffer = render::Handle((void*)(U64)(9 + part * 3), 1, render::HandleType::Buffer);
    }

    U64 active_generation = 7;
    B32 accept = false;
    SUBCASE("current road replaces both mesh parts") { accept = true; }
    SUBCASE("another scenario became active while upload was pending") { active_generation = 8; }
    SUBCASE("tileset was removed while upload was pending") { active_generation = 0; }
    SUBCASE("tile was evicted while upload was pending") { tile.to_be_dealloced.store(true); }
    city::_tile_load_road_mesh_publish(&tile, active_generation);

    CHECK(tile.tile_mesh_processor_pending_generation == 0);
    CHECK(tile.tile_mesh_processor_generation == (accept ? 7 : 4));
    CHECK_FALSE(batch.has_load_replacement.load());
    CHECK(tile_road_registry_replacements == (accept ? 2 : 0));
    CHECK(road_renderer.destroyed == 6);
    for (U32 part = 0; part < ArrayCount(batch.mesh_bvh_entries); ++part)
    {
        const auto& entry = batch.mesh_bvh_entries[part];
        CHECK(entry.handle.idx == part + 1);
        CHECK(entry.handle.gen_id == 2);
        CHECK(entry.query_enabled);
        CHECK(entry.mesh_revision == (accept ? 7 : 4));
        CHECK(entry.triangle_count == (accept ? 9 : 3));
        CHECK(entry.mesh.vertex_buffer_handle.u64 == (accept ? 7 : 1) + part * 3);
        CHECK(batch.mesh_bvh_entries_load_temp[part].mesh.vertex_buffer_handle.u64 == 0);
    }
    for (U32 handle = 1; handle <= 12; ++handle)
        CHECK(road_renderer.released[handle] == (accept ? handle <= 6 : handle >= 7));
}
