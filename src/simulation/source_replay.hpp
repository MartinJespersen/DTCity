#pragma once
#include "simulation/network.hpp"
#include "simulation/frame.hpp"

namespace simulation
{
enum class PersonState : U32 { None, Waiting, Parked, Travelling, Stuck };
enum class VehicleState : U32 { None, Driving, TrafficEntry, Endpoint };
struct SourceVehicle
{
    std::string_view id;
    U32 generation, link, previous, next, driver, active_index;
    VehicleState state;
    bool live, positioned;
    F64 time, fraction, speed;
    S64 event_id;
    glm::dvec3 endpoint, heading; // Anchors changed only by events.
    AgentType kind;
};
struct SourcePerson
{
    std::string_view id;
    U32 link, previous, next, boarded_vehicle;
    PersonState state;
};
struct LinkResidents
{
    U32 first, last, traffic_first, traffic_last, count, occupied_index;
    U32 waiting_first, waiting_last, waiting_count, parked_first, parked_last, parked_count;
};
struct ReplayState
{
    std::pmr::vector<SourceVehicle> vehicles;
    std::pmr::vector<SourcePerson> people;
    std::pmr::vector<LinkResidents> residents;
    std::pmr::vector<U32> occupied, active;
    std::pmr::unordered_map<std::string_view, U32> vehicle_ids, person_ids;
    S64 last_event_id = {};
    F64 last_event_time = {};
    B32 have_event = {};
    explicit ReplayState(std::pmr::memory_resource* memory) noexcept;
};
struct ReplayError
{
    B32 failed;
    S64 event_id;
    String8 event_type, reason; // Owned by the generator, independent of event batches.
};
class SnapshotGenerator
{
    Allocator allocator;
    ArenaResource memory;
    const std::shared_ptr<const Network> network;
    ReplayState replay;
    F64 spacing;
    ReplayError error = {};
  public:
    SnapshotGenerator(std::shared_ptr<const Network> network, F64 spacing = 0) noexcept;
    ReplayError apply_events(Buffer<const SimulationEvent> events) noexcept;
    Buffer<const EntityPose> evaluate(Arena* arena, F64 time) const noexcept;
    const ReplayState& get_state() const noexcept;
  private:
    ReplayError _fail(const SimulationEvent& event, String8 reason) noexcept;
    U32 _vehicle(String8 id) noexcept;
    U32 _person(String8 id) noexcept;
    void _unlink_vehicle(U32 index) noexcept;
    void _person_state(U32 index, U32 link, PersonState state) noexcept;
};
F64 simulation_queue_distance(F64 length, F64 display_length, F64 spacing, F64 time,
                              F64 entry, F64 fraction, F64 speed, F64* limit) noexcept;
}
