#pragma once

#include "base/base_inc.hpp"

namespace cesium
{
struct TilesetRenderer;
struct TileRenderResources;
}

namespace city
{
// Owner-thread transitions shared by tile loading and its isolated tests.
g_internal void
_tile_load_road_binding_update(cesium::TilesetRenderer* tileset, PoolHandle bvh_handle) noexcept;
g_internal void
_tile_load_road_mesh_publish(cesium::TileRenderResources* tile, U64 current_generation) noexcept;
}
