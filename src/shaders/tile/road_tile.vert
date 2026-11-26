#version 450
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#extension GL_GOOGLE_include_directive : require

#include "../shader_shared.h"

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec2 in_overlay_uv;
layout(location = 3) in uint in_road_segment_index;

layout(location = 0) out vec2 out_uv;
layout(location = 1) out vec2 out_overlay_uv;
layout(location = 2) flat out uvec2 out_object_id;
layout(location = 3) flat out float out_accessibility;
layout(location = 4) flat out uint out_agent_count;
layout(location = 5) flat out uint out_has_accessibility;

layout(std140, set = 0, binding = 0) uniform UBO_Camera
{
    CameraUniformBuffer camera_ubo;
};

layout(push_constant, std430) uniform Constants
{
    TilePipelinePushConstants push_constants;
};

layout(std430, set = 0, binding = 1) readonly buffer RoadSegmentBuffer
{
    RoadSegmentCorners road_segments[];
};

// Each source directed link owns one count slot, independent of BVH order.
layout(std430, set = 0, binding = 2) readonly buffer LinkAgentCountBuffer
{
    LinkAgentCount link_agent_counts[];
};

void main() {
    vec3 pos = in_position;
    pos.z -= push_constants.height_offset;
    out_uv = in_uv;
    out_overlay_uv = in_overlay_uv;

    out_object_id = uvec2(0, 0);
    out_agent_count = 0u;
    out_accessibility = 0.0;
    out_has_accessibility = 0u;
    if (push_constants.road_test_enabled != 0 && in_road_segment_index != 0u)
    {
        uint segment_index = in_road_segment_index - 1u;
        RoadSegmentCorners segment = road_segments[segment_index];
        out_object_id = segment.object_id;
        out_accessibility = segment.road_info.accessibility;
        out_has_accessibility = segment.road_info.has_accessibility;
        if (push_constants.overlay_option_idx == road_overlay_agent_count)
            out_agent_count = link_agent_counts[segment.link_index].agent_count;
    }

    gl_Position = camera_ubo.proj * camera_ubo.view * vec4(pos, 1.0);
}
