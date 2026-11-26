#include "base/base_inc.hpp"
#include "city/agent.hpp"

namespace city
{

AgentVisualState::AgentVisualState(U32 max_agent_count) noexcept
    : allocator(Allocator::create()), visuals(&this->allocator, Max(max_agent_count, 1) + 1),
      height_updates_stop(false)
{
}

AgentVisualState::~AgentVisualState() noexcept
{
    if (this->height_sampler)
        this->height_sampler->destroy();
}

AgentSystem::AgentSystem(Arena* arena, U32 simulation_capacity) noexcept
    : simulations(arena, simulation_capacity)
{
}

PoolHandle
AgentSystem::simulation_create(U32 agent_capacity) noexcept
{
    PoolHandle handle = this->simulations.emplace(agent_capacity);
    if (!this->simulations.is_handle_valid(this->selected_simulation))
        this->selected_simulation = handle;
    return handle;
}

bool
AgentSystem::simulation_select(PoolHandle handle) noexcept
{
    AgentVisualState* simulation = {};
    if (!this->simulations.item_from_handle(handle, &simulation))
        return false;
    this->selected_simulation = handle;
    for (AgentVisual& agent : simulation->visuals)
        agent.transform_dirty = true;
    return true;
}

void
AgentSystem::simulation_remove(PoolHandle handle) noexcept
{
    this->simulations.item_free(handle);
    if (handle == this->selected_simulation)
        this->selected_simulation = {};
}

void
AgentVisualState::accept_frame(const simulation::SimulationFrame& frame) noexcept
{
    const bool ready = frame.availability == simulation::FrameAvailability::Ready;
    if (this->has_frame && this->frame_generation != frame.generation)
    {
        ++this->height_epoch;
        for (AgentVisual& visual : this->visuals)
        {
            // A new scenario may publish roads before its first event frame.
            // Do not retain the previous scenario's vehicles during that gap.
            if (!ready)
            {
                if (visual.entity_handle.idx) this->_visual_retire(visual.entity_handle);
                continue;
            }
            PoolHandle handle = visual.entity_handle;
            visual = {};
            visual.entity_handle = handle;
            visual.transform_dirty = true;
        }
        if (!ready)
        {
            this->positioned_entity_count = 0;
            this->has_frame = false;
            this->frame_generation = frame.generation;
        }
    }
    // Same-generation buffering/failure retains the last complete scene.
    if (!ready) return;
    U32 capacity = this->visuals.size;
    for (U64 index = 0; index < frame.entity_poses.size; ++index)
        capacity = Max(capacity, frame.entity_poses.data[index].handle.idx + 1);
    if (capacity > this->visuals.size)
    {
        Array<AgentVisual> expanded(&this->allocator, Max(capacity, this->visuals.size * 2));
        for (U32 i = 0; i < this->visuals.size; ++i) expanded[i] = this->visuals[i];
        this->visuals = std::move(expanded);
        ++this->height_epoch;
        for (AgentVisual& visual : this->visuals) visual.height_request_id = 0;
        if (this->height_sampler) this->height_sampler->destroy();
        this->height_sampler = {};
    }
    this->positioned_entity_count = frame.entity_poses.size;
    this->has_frame = true;
    this->frame_generation = frame.generation;
    ++this->frame_sequence;
    for (U64 index = 0; index < frame.entity_poses.size; ++index)
    {
        const simulation::EntityPose& pose = frame.entity_poses.data[index];
        Assert(pose.handle.idx > 0 && pose.handle.idx < this->visuals.size);
        AgentVisual& visual = this->visuals[pose.handle.idx];
        if (visual.entity_handle.idx != pose.handle.idx || visual.entity_handle.gen_id != pose.handle.gen_id)
        {
            if (visual.entity_handle.idx) this->_visual_retire(visual.entity_handle);
            visual = {};
            visual.entity_handle = pose.handle;
            visual.transform_dirty = true;
            this->height_updates_stop = false;
        }
        visual.transform_dirty |= visual.pose.ecef_coord_cur != pose.ecef_coord_cur ||
            visual.pose.ecef_dir != pose.ecef_dir || visual.pose.vehicle_type != pose.vehicle_type;
        visual.pose = pose;
        visual.frame_seen = this->frame_sequence;
    }
    for (AgentVisual& visual : this->visuals)
        if (visual.entity_handle.idx && visual.frame_seen != this->frame_sequence)
            this->_visual_retire(visual.entity_handle);
}

void
AgentVisualState::_visual_retire(PoolHandle handle) noexcept
{
    AgentVisual& visual = this->visuals[handle.idx];
    if (visual.entity_handle == handle)
    {
        visual = {};
    }
}

} // namespace city
