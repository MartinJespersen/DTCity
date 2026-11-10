TEST_CASE("City visual cache rejects old terrain results after removal and reset")
{
    city::AgentVisualState state(1);
    simulation::EntityPose pose = {{1, 1}, simulation::AgentType::Car,
        {4000000, 3000000, 2000000}, {1, 0, 0}};
    simulation::SimulationFrame frame = {1, 100, simulation::FrameAvailability::Ready, {&pose, 1}};
    state.accept_frame(frame);
    PoolHandle old_handle = pose.handle;
    city::AgentVisual& visual = state.visuals[old_handle.idx];
    visual.height = 50;
    visual.height_request_id = 10;
    visual.model_matrix.w_basis = glm::vec4(1, 2, 3, 1);
    city::AgentHeightRequest old_request = {10, state.height_epoch, old_handle, pose.ecef_coord_cur, 200};
    city::TileHeightResult result = {10, 180, true, {1, 1}};

    SUBCASE("next frame removes the resident")
    {
        state.accept_frame({1, 101, simulation::FrameAvailability::Ready, {}});
    }
    SUBCASE("scenario reset before new events arrive")
    {
        ++frame.generation;
        state.accept_frame({frame.generation, 0, simulation::FrameAvailability::Unavailable, {}});
        CHECK(state.height_epoch == old_request.epoch + 1);
    }
    CHECK(visual.entity_handle.idx == 0);
    CHECK(visual.height_request_id == 0);
    ++pose.handle.gen_id;
    state.accept_frame(frame);
    CHECK(visual.entity_handle != old_handle);
    CHECK(visual.height == 0);
    CHECK(visual.model_matrix.w_basis == glm::vec4(0));
    CHECK_FALSE(city::agent_height_result_apply(&visual, pose, old_request, result, state.height_epoch));

    // A valid terrain result changes presentation, never the frame's position.
    visual.height_request_id = 11;
    city::AgentHeightRequest current = {11, state.height_epoch, pose.handle, pose.ecef_coord_cur, 200};
    result.request_id = 11;
    glm::dvec3 position = pose.ecef_coord_cur;
    CHECK(city::agent_height_result_apply(&visual, pose, current, result, state.height_epoch));
    CHECK(visual.height == 20);
    CHECK(pose.ecef_coord_cur == position);
    CHECK(visual.pose.ecef_coord_cur == position);
}

TEST_CASE("City visual cache tracks heading and model changes at an unchanged position")
{
    city::AgentVisualState state(1);
    simulation::EntityPose pose = {{1, 1}, simulation::AgentType::Car, {1, 2, 3}, {1, 0, 0}};
    simulation::SimulationFrame frame = {1, 0, simulation::FrameAvailability::Ready, {&pose, 1}};
    state.accept_frame(frame);
    city::AgentVisual& visual = state.visuals[pose.handle.idx];
    visual.height = 25;
    visual.height_request_id = 42;
    visual.transform_dirty = false;

    pose.ecef_dir = {0, 1, 0};
    pose.vehicle_type = simulation::AgentType::Bicycle;
    state.accept_frame(frame);
    CHECK(visual.transform_dirty);
    CHECK(visual.height == 25);
    CHECK(visual.height_request_id == 42);
    CHECK(visual.pose.ecef_coord_cur == pose.ecef_coord_cur);
    CHECK(visual.pose.ecef_dir == pose.ecef_dir);
    CHECK(visual.pose.vehicle_type == pose.vehicle_type);
    visual.transform_dirty = false;
    state.accept_frame(frame);
    CHECK_FALSE(visual.transform_dirty);
}

TEST_CASE("Frame rendering state needs no replay and retains no frame pointers")
{
    city::AgentVisualState visuals(2);
    {
        Allocator memory = Allocator::create();
        auto poses = buffer_alloc<simulation::EntityPose>(memory.arena, 1);
        poses[0] = {{1, 2}, simulation::AgentType::Car, {1, 2, 3}, {0, 1, 0}};
        simulation::SimulationFrame frame = {4, 12, simulation::FrameAvailability::Ready, {poses.data, 1}};
        visuals.accept_frame(frame);
        poses[0].ecef_coord_cur = {9, 9, 9};
    }
    CHECK(visuals.visuals[1].pose.ecef_coord_cur == glm::dvec3(1, 2, 3));
    visuals.visuals[1].height = 20;
    visuals.visuals[1].height_request_id = 99;
    visuals.accept_frame({4, 12, simulation::FrameAvailability::Unavailable, {}});
    CHECK(visuals.visuals[1].height_request_id == 99);
    simulation::EntityPose replacement = {{1, 3}, simulation::AgentType::Bicycle, {4, 5, 6}, {1, 0, 0}};
    simulation::SimulationFrame frame = {4, 13, simulation::FrameAvailability::Ready, {&replacement, 1}};
    visuals.accept_frame(frame);
    CHECK(visuals.visuals[1].height == 0);
    CHECK(visuals.visuals[1].height_request_id == 0);
    visuals.visuals[1].height_request_id = 100;
    U64 epoch = visuals.height_epoch;
    frame.generation = 5;
    visuals.accept_frame(frame);
    CHECK(visuals.height_epoch == epoch + 1);
    CHECK(visuals.visuals[1].height_request_id == 0);
    frame.entity_poses = {};
    visuals.accept_frame(frame);
    CHECK(visuals.visuals[1].entity_handle.idx == 0);
}

TEST_CASE("A new scenario clears old agents before its first ready event frame")
{
    city::AgentVisualState visuals(2);
    simulation::EntityPose pose = {{1, 2}, simulation::AgentType::Car, {1, 2, 3}, {0, 1, 0}};
    visuals.accept_frame({4, 12, simulation::FrameAvailability::Ready, {&pose, 1}});
    visuals.visuals[1].height = 20;
    visuals.visuals[1].height_request_id = 99;
    U64 previous_epoch = visuals.height_epoch;

    // Buffering or a failure within the same scenario must still freeze the scene.
    visuals.accept_frame({4, 12, simulation::FrameAvailability::Unavailable, {}});
    CHECK(visuals.has_frame);
    CHECK(visuals.positioned_entity_count == 1);
    CHECK(visuals.visuals[1].height_request_id == 99);
    CHECK(visuals.height_epoch == previous_epoch);

    visuals.accept_frame({5, 0, simulation::FrameAvailability::Unavailable, {}});
    CHECK_FALSE(visuals.has_frame);
    CHECK(visuals.frame_generation == 5);
    CHECK(visuals.positioned_entity_count == 0);
    CHECK(visuals.visuals[1].entity_handle.idx == 0);
    CHECK(visuals.visuals[1].height_request_id == 0);
    CHECK(visuals.height_epoch == previous_epoch + 1);
    visuals.accept_frame({5, 0, simulation::FrameAvailability::Unavailable, {}});
    CHECK(visuals.height_epoch == previous_epoch + 1);

    // Reused entity handles in another scenario must not recover the old height.
    pose.ecef_coord_cur = {4, 5, 6};
    visuals.accept_frame({5, 10, simulation::FrameAvailability::Ready, {&pose, 1}});
    CHECK(visuals.has_frame);
    CHECK(visuals.positioned_entity_count == 1);
    CHECK(visuals.visuals[1].pose.ecef_coord_cur == pose.ecef_coord_cur);
    CHECK(visuals.visuals[1].height == 0);
    CHECK(visuals.visuals[1].height_request_id == 0);
}

TEST_CASE("Growing the visual cache preserves poses and invalidates terrain requests")
{
    city::AgentVisualState visuals(1);
    simulation::EntityPose poses[] = {
        {{1, 0}, simulation::AgentType::Car, {1, 2, 3}, {1, 0, 0}},
        {{16, 0}, simulation::AgentType::Bicycle, {4, 5, 6}, {0, 1, 0}},
    };
    visuals.accept_frame({1, 0, simulation::FrameAvailability::Ready, {poses, 1}});
    visuals.visuals[1].height = 20;
    visuals.visuals[1].height_request_id = 99;
    U64 epoch = visuals.height_epoch;
    visuals.accept_frame({1, 1, simulation::FrameAvailability::Ready, {poses, 2}});
    CHECK(visuals.visuals.size >= 17);
    CHECK(visuals.height_epoch == epoch + 1);
    CHECK(visuals.visuals[1].height == 20);
    CHECK(visuals.visuals[1].height_request_id == 0);
    CHECK(visuals.visuals[1].pose.ecef_coord_cur == poses[0].ecef_coord_cur);
    CHECK(visuals.visuals[16].pose.ecef_coord_cur == poses[1].ecef_coord_cur);
    CHECK(visuals.positioned_entity_count == 2);
}
