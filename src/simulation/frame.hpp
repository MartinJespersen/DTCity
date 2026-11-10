#pragma once
#include "simulation/messages.hpp"

namespace simulation
{
enum class FrameAvailability : U32 { Unavailable, Ready };

struct EntityPose
{
    PoolHandle handle;
    AgentType vehicle_type;
    glm::dvec3 ecef_coord_cur;
    glm::dvec3 ecef_dir;
};

// Complete snapshot. The caller's frame arena owns the pose array.
struct SimulationFrame
{
    U64 generation;
    F64 evaluated_time;
    FrameAvailability availability;
    Buffer<const EntityPose> entity_poses;
};

struct LinkOccupancy
{
    U32 link_index;
    U32 count;
};
// Zero-based scenario link indices; unavailable preserves the last complete counts.
// The caller's frame arena owns the array. Ready with an empty array clears counts.
struct LinkOccupancyFrame
{
    U64 generation;
    F64 evaluated_time;
    FrameAvailability availability;
    Buffer<const LinkOccupancy> links;
};
}
