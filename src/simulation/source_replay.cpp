#include "simulation/source_replay.hpp"
#include <algorithm>
#include <cmath>

namespace simulation
{
ReplayState::ReplayState(std::pmr::memory_resource* memory) noexcept
    : vehicles(memory), people(memory), residents(memory), occupied(memory), active(memory),
      vehicle_ids(memory), person_ids(memory)
{
    this->vehicles.push_back({});
    this->people.push_back({});
}
SnapshotGenerator::SnapshotGenerator(std::shared_ptr<const Network> network, F64 spacing) noexcept
    : allocator(Allocator::create()), memory(&this->allocator), network(std::move(network)),
      replay(&this->memory), spacing(spacing == 0 ? 7.5 : spacing)
{
    Assert(std::isfinite(this->spacing) && this->spacing > 0);
    this->replay.residents.resize(this->network->links.size() + 1);
}
F64 simulation_queue_distance(F64 length, F64 display_length, F64 spacing, F64 time,
                              F64 entry, F64 fraction, F64 speed, F64* limit) noexcept
{
    F64 desired = std::clamp(fraction * length + Max(time - entry, 0.0) * speed, 0.0, length);
    F64 distance = Min(desired, *limit);
    *limit = Max(0.0, distance - (display_length > 0 ? spacing * length / display_length : 0));
    return distance;
}
ReplayError SnapshotGenerator::apply_events(Buffer<const SimulationEvent> events) noexcept
{
    if (this->error.failed) return this->error;
    for (const SimulationEvent& event : events)
    {
        // Resolve and validate before changing the current event's state.
        std::string_view type((char*)event.event_type.str, event.event_type.size);
        bool enter = type == "entered link", leave = type == "left link";
        bool traffic_enter = type == "vehicle enters traffic", traffic_leave = type == "vehicle leaves traffic";
        bool boarding = type == "PersonEntersVehicle", alighting = type == "PersonLeavesVehicle";
        bool departure = type == "departure", arrival = type == "arrival";
        bool activity_start = type == "actstart", activity_end = type == "actend", stuck = type == "stuckAndAbort";
        bool travelled = type == "travelled";
        // Explicit nonspatial handlers: these do not touch movement anchors or membership.
        bool nonspatial = type == "personMoney" || type == "personScore" || travelled;
        bool vehicle_event = enter || leave || traffic_enter || traffic_leave || boarding || alighting;
        bool person_event = departure || arrival || activity_start || activity_end || stuck || boarding || alighting;
        if (!vehicle_event && !person_event && !nonspatial)
            return this->_fail(event, S("Unknown event type: no registered replay handler"));
        if (!std::isfinite(event.time)) return this->_fail(event, S("Event time must be finite"));
        if (this->replay.have_event && (event.time < this->replay.last_event_time ||
            (event.time == this->replay.last_event_time && event.event_id <= this->replay.last_event_id)))
            return this->_fail(event, S("Events must be applied once in (time,event_id) order"));
        if ((vehicle_event && !event.has_vehicle_id) || (event.has_vehicle_id && !event.vehicle_id.size))
            return this->_fail(event, S("Missing required vehicle ID"));
        if (((person_event || travelled) && !event.has_person_id) || (event.has_person_id && !event.person_id.size))
            return this->_fail(event, S("Missing required person ID"));
        if (event.has_relative_position && (!std::isfinite(event.relative_position) ||
            event.relative_position < 0 || event.relative_position > 1))
            return this->_fail(event, S("Relative position must be finite and within [0,1]"));
        if (event.has_freeflow_speed && (!std::isfinite(event.freeflow_speed) || event.freeflow_speed < 0))
            return this->_fail(event, S("Free-flow speed must be finite and nonnegative"));
        U32 link = 0;
        if (event.has_link_id)
        {
            auto found = this->network->link_ids.find({(char*)event.link_id.str, event.link_id.size});
            if (found == this->network->link_ids.end())
                return this->_fail(event, S("Supplied link ID does not exist in the scenario network"));
            link = found->second + 1;
            const NetworkLink& road = this->network->links[link - 1];
            if (!std::isfinite(road.length) || road.length < 0 || !std::isfinite(road.speed) || road.speed < 0)
                return this->_fail(event, S("Network link length and speed must be finite and nonnegative"));
        }
        if ((enter || leave || traffic_enter) && !link)
            return this->_fail(event, S("Movement event requires a network link"));

        U32 person = event.has_person_id && (person_event || traffic_enter || traffic_leave)
            ? this->_person(event.person_id) : 0;
        U32 vehicle = vehicle_event ? this->_vehicle(event.vehicle_id) : 0;
        if (person)
        {
            if (departure) this->_person_state(person, link, PersonState::Waiting);
            else if (arrival || activity_start) this->_person_state(person, link, PersonState::Parked);
            else if (activity_end) this->_person_state(person, 0, PersonState::None);
            else if (stuck)
            {
                this->_person_state(person, 0, PersonState::Stuck);
                this->replay.people[person].boarded_vehicle = 0;
            }
            else if (boarding)
            {
                this->_person_state(person, 0, PersonState::Travelling);
                this->replay.people[person].boarded_vehicle = vehicle;
            }
            else if (alighting) this->replay.people[person].boarded_vehicle = 0;
        }
        if (vehicle && !boarding && !alighting)
        {
            SourceVehicle& agent = this->replay.vehicles[vehicle];
            this->_unlink_vehicle(vehicle);
            if (traffic_leave)
            {
                if (agent.live)
                {
                    U32 last = this->replay.active.back();
                    this->replay.active[agent.active_index] = last;
                    this->replay.vehicles[last].active_index = agent.active_index;
                    this->replay.active.pop_back();
                }
                agent.live = agent.positioned = false;
                agent.state = VehicleState::None;
                agent.driver = 0;
                ++agent.generation;
            }
            else
            {
                if (traffic_enter)
                {
                    agent.driver = person;
                    if (person) this->_person_state(person, 0, PersonState::Travelling);
                }
                if (!agent.live)
                {
                    agent.active_index = (U32)this->replay.active.size();
                    this->replay.active.push_back(vehicle);
                }
                agent.live = true;
                agent.link = link;
                agent.time = event.time;
                agent.event_id = event.event_id;
                const NetworkLink& road = this->network->links[link - 1];
                agent.speed = road.speed;
                agent.fraction = traffic_enter && event.has_relative_position ? event.relative_position : 0;
                agent.state = leave ? VehicleState::Endpoint : traffic_enter ? VehicleState::TrafficEntry : VehicleState::Driving;
                agent.positioned = !traffic_enter || event.has_relative_position;
                if (agent.positioned)
                {
                    glm::dvec3 direction = this->network->nodes[road.to].position - this->network->nodes[road.from].position;
                    if (road.display_length > 0) agent.heading = direction / road.display_length;
                    if (leave) agent.endpoint = this->network->nodes[road.to].position;
                    else
                    {
                        LinkResidents& queue = this->replay.residents[link];
                        if (!queue.count)
                        {
                            queue.occupied_index = (U32)this->replay.occupied.size();
                            this->replay.occupied.push_back(link);
                        }
                        U32& first = traffic_enter ? queue.traffic_first : queue.first;
                        U32& last = traffic_enter ? queue.traffic_last : queue.last;
                        agent.previous = last;
                        if (last) this->replay.vehicles[last].next = vehicle;
                        else first = vehicle;
                        last = vehicle;
                        ++queue.count;
                    }
                }
            }
        }
        this->replay.have_event = true;
        this->replay.last_event_time = event.time;
        this->replay.last_event_id = event.event_id;
    }
    return {};
}
Buffer<const EntityPose> SnapshotGenerator::evaluate(Arena* arena, F64 time) const noexcept
{
    Assert(!this->error.failed);
    // Index temporary poses by active slot, preserving stable output order without
    // scanning historical vehicles or writing calculated positions to replay.
    Buffer<EntityPose> poses = buffer_alloc<EntityPose>(arena, this->replay.active.size());
    for (U32 link_index : this->replay.occupied)
    {
        const NetworkLink& link = this->network->links[link_index - 1];
        F64 limit = link.length;
        U32 driving = this->replay.residents[link_index].first, traffic = this->replay.residents[link_index].traffic_first;
        while (driving || traffic)
        {
            bool use_driving = !traffic || (driving &&
                (this->replay.vehicles[driving].time < this->replay.vehicles[traffic].time ||
                 (this->replay.vehicles[driving].time == this->replay.vehicles[traffic].time &&
                  this->replay.vehicles[driving].event_id < this->replay.vehicles[traffic].event_id)));
            U32 index = use_driving ? driving : traffic;
            const SourceVehicle& agent = this->replay.vehicles[index];
            if (use_driving) driving = agent.next; else traffic = agent.next;
            F64 distance = simulation_queue_distance(link.length, link.display_length, this->spacing, time,
                agent.time, agent.fraction, agent.speed, &limit);
            F64 fraction = link.length > 0 ? distance / link.length : 1;
            glm::dvec3 from = this->network->nodes[link.from].position;
            poses[agent.active_index] = {{index, agent.generation}, agent.kind,
                from + fraction * (this->network->nodes[link.to].position - from), agent.heading};
        }
    }
    U64 count = 0;
    for (U32 index : this->replay.active)
    {
        const SourceVehicle& agent = this->replay.vehicles[index];
        if (!agent.positioned) continue;
        poses[count++] = agent.state == VehicleState::Endpoint
            ? EntityPose{{index, agent.generation}, agent.kind, agent.endpoint, agent.heading}
            : poses[agent.active_index];
    }
    return {poses.data, count};
}
const ReplayState& SnapshotGenerator::get_state() const noexcept { return this->replay; }
ReplayError SnapshotGenerator::_fail(const SimulationEvent& event, String8 reason) noexcept
{
    this->error = {true, event.event_id, push_str8_copy(this->allocator.arena, event.event_type),
        push_str8_copy(this->allocator.arena, reason)};
    return this->error;
}
U32 SnapshotGenerator::_vehicle(String8 id) noexcept
{
    std::string_view key((char*)id.str, id.size);
    auto found = this->replay.vehicle_ids.find(key);
    if (found != this->replay.vehicle_ids.end()) return found->second;
    String8 owned = push_str8_copy(this->allocator.arena, id);
    SourceVehicle agent = {};
    agent.id = {(char*)owned.str, owned.size};
    agent.heading = {1, 0, 0};
    agent.kind = key.find("_bicycle") == std::string_view::npos ? AgentType::Car : AgentType::Bicycle;
    U32 index = (U32)this->replay.vehicles.size();
    this->replay.vehicles.push_back(agent);
    this->replay.vehicle_ids.emplace(agent.id, index);
    return index;
}
U32 SnapshotGenerator::_person(String8 id) noexcept
{
    std::string_view key((char*)id.str, id.size);
    auto found = this->replay.person_ids.find(key);
    if (found != this->replay.person_ids.end()) return found->second;
    String8 owned = push_str8_copy(this->allocator.arena, id);
    SourcePerson person = {};
    person.id = {(char*)owned.str, owned.size};
    U32 index = (U32)this->replay.people.size();
    this->replay.people.push_back(person);
    this->replay.person_ids.emplace(person.id, index);
    return index;
}
void SnapshotGenerator::_unlink_vehicle(U32 index) noexcept
{
    SourceVehicle& agent = this->replay.vehicles[index];
    if (!agent.positioned || !agent.link ||
        (agent.state != VehicleState::Driving && agent.state != VehicleState::TrafficEntry)) return;
    LinkResidents& queue = this->replay.residents[agent.link];
    U32& first = agent.state == VehicleState::TrafficEntry ? queue.traffic_first : queue.first;
    U32& last = agent.state == VehicleState::TrafficEntry ? queue.traffic_last : queue.last;
    if (agent.previous) this->replay.vehicles[agent.previous].next = agent.next;
    else first = agent.next;
    if (agent.next) this->replay.vehicles[agent.next].previous = agent.previous;
    else last = agent.previous;
    agent.previous = agent.next = 0;
    agent.positioned = false;
    if (--queue.count == 0)
    {
        U32 last_link = this->replay.occupied.back();
        this->replay.occupied[queue.occupied_index] = last_link;
        this->replay.residents[last_link].occupied_index = queue.occupied_index;
        this->replay.occupied.pop_back();
    }
}
void SnapshotGenerator::_person_state(U32 index, U32 link, PersonState state) noexcept
{
    SourcePerson& person = this->replay.people[index];
    if (person.link && (person.state == PersonState::Waiting || person.state == PersonState::Parked))
    {
        LinkResidents& old = this->replay.residents[person.link];
        U32& first = person.state == PersonState::Waiting ? old.waiting_first : old.parked_first;
        U32& last = person.state == PersonState::Waiting ? old.waiting_last : old.parked_last;
        if (person.previous) this->replay.people[person.previous].next = person.next; else first = person.next;
        if (person.next) this->replay.people[person.next].previous = person.previous; else last = person.previous;
        U32& count = person.state == PersonState::Waiting ? old.waiting_count : old.parked_count;
        --count;
    }
    person.previous = person.next = 0;
    person.link = link;
    person.state = state;
    if (link && (state == PersonState::Waiting || state == PersonState::Parked))
    {
        LinkResidents& queue = this->replay.residents[link];
        U32& first = state == PersonState::Waiting ? queue.waiting_first : queue.parked_first;
        U32& last = state == PersonState::Waiting ? queue.waiting_last : queue.parked_last;
        person.previous = last;
        if (last) this->replay.people[last].next = index; else first = index;
        last = index;
        U32& count = state == PersonState::Waiting ? queue.waiting_count : queue.parked_count;
        ++count;
    }
}
}
