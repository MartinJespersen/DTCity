#pragma once

#include "render/render.hpp"
#include "simulation/frame.hpp"
#include "gltfw/gltfw.hpp"
#include "city/tile_bvh.hpp"
#include "base/base_core.hpp"
#include "base/base_container.hpp"
#include "base/container.hpp"
#include <memory>
#include <glm/ext/vector_double3.hpp>

namespace ui
{
struct Camera;
}
namespace cesium
{
struct TilesetRenderer;
}

namespace city
{

constexpr F32 hover_icon_scale_factor = 10.0f;
constexpr F32 agent_hover_icon_offset = 100.0f;
constexpr glm::vec4 agent_hover_icon_color = glm::vec4(1.0f, 0.65f, 0.0f, 1.0f);

struct AgentModelRenderInfo
{
    // rendering
    Array<render::AgentModelInfo> geometry;
    Array<render::Image> texture_handles;
};
struct AgentVisual
{
    PoolHandle entity_handle;
    simulation::EntityPose pose;
    U64 frame_seen;
    glm::dvec2 cartographic_coords;
    F32 height;
    U64 height_request_id;
    B32 transform_dirty;
    Rng3F32 world_bounds;
    render::Transform model_matrix;
};

struct AgentConfig
{
    // static input
    String8 asset_file_name;
    glm::vec3 model_forward_dir; // +X is forward
    F32 model_to_world_scale;

    // computed
    Rng3F32 model_bounds;
};

struct AgentRenderResources
{
    String8 asset_dir;
    String8 texture_dir;
    AgentConfig agent_config[(S32)simulation::AgentType::Count];
    AgentModelRenderInfo models[(S32)simulation::AgentType::Count];
};

struct AgentHeightRequest
{
    U64 request_id;
    U64 epoch;
    PoolHandle agent_handle;
    glm::dvec3 sampled_ecef;
    F64 origin_height;
};

struct AgentVisualState
{
    Allocator allocator;

    Array<AgentVisual> visuals;
    B32 height_updates_stop;
    U64 positioned_entity_count = {};
    U64 frame_sequence = {};
    U64 frame_generation = {};
    B32 has_frame = {};

    TileHeightSampler* height_sampler = {};
    Array<AgentHeightRequest> height_requests = {};
    U64 height_request_sequence = {};
    U64 height_epoch = {};

    explicit AgentVisualState(U32 max_agent_count) noexcept;
    ~AgentVisualState() noexcept;
    void
    accept_frame(const simulation::SimulationFrame& frame) noexcept;

  protected:
    void
    _visual_retire(PoolHandle handle) noexcept;
};

struct AgentModelLoadTask
{
    AgentRenderResources config; // input
    ~AgentModelLoadTask();
};

// Applies only a matching generation/request/epoch. Completed misses and samples
// more than five metres behind the agent clear the request and keep its old height.
B32
agent_height_result_apply(AgentVisual* visual, const simulation::EntityPose& agent, const AgentHeightRequest& request,
                          const TileHeightResult& result, U64 epoch);

g_internal glm::dmat3
_gltf_rotation_to_world(glm::dvec3 world_dir, glm::dvec3 model_dir);

class AgentSystem
{
  public:
    ResourcePool<AgentVisualState> simulations;
    PoolHandle selected_simulation = {};
    std::unique_ptr<AgentRenderResources> render_resources;

    AgentSystem(Arena* arena, U32 simulation_capacity) noexcept;
    ~AgentSystem();
    PoolHandle simulation_create(U32 agent_capacity) noexcept;
    bool simulation_select(PoolHandle handle) noexcept;
    void simulation_remove(PoolHandle handle) noexcept;
    void destroy();
    void
    update(AgentVisualState& simulation, ui::Camera* camera,
           render::MeshHandle& hover_icon_mesh_handle, cesium::TilesetRenderer* tileset,
           const simulation::SimulationFrame& frame, F32 agent_scale_factor, glm::dmat4& ecef_to_local);

    void
    height_updates_start(AgentVisualState& simulation);
    void
    height_updates_stop(AgentVisualState& simulation);
  private:
    void
    agent_icon_add(AgentVisual& agent, render::MeshHandle hover_icon_mesh_handle, F32 icon_scale_factor) noexcept;
    void
    agent_draw(Array<render::AgentModelInfo>& meshes, render::BufferUploadInfo* instance_buffer_info);
    void height_update_async(AgentVisualState& simulation, cesium::TilesetRenderer* renderer);
};

AgentModelRenderInfo
agent_model_render_info_create(render::ThreadWorkerCmdCtx* t_ctx, gltfw_Result& glb_result, Vec3F32& model_pivot);
g_internal void
agent_models_load(AgentModelLoadTask* task);
g_internal void
_agent_models_release(AgentRenderResources* config);
} // namespace city
