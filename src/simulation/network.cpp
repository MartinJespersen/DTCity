#include "simulation/network.hpp"
#include "simulation/network_wire.hpp"
#include <cmath>

namespace simulation
{
static bool _simulation_validate_attributes(const wire::AttributeTable* table, U32 row_count) noexcept;

ArenaResource::ArenaResource(Allocator* allocator) noexcept : allocator(allocator) {}
void* ArenaResource::do_allocate(size_t bytes, size_t alignment) { return arena_push(this->allocator->arena, bytes, alignment); }
void ArenaResource::do_deallocate(void*, size_t, size_t) {}
bool ArenaResource::do_is_equal(const std::pmr::memory_resource& other) const noexcept { return this == &other; }
Network::Network() noexcept : allocator(Allocator::create()), memory(&this->allocator),
    nodes(&this->memory), links(&this->memory), node_ids(&this->memory), link_ids(&this->memory) {}

bool Network::load(String8 body, std::string& error, std::string_view expected_scenario) noexcept
{
    prof_scope_marker;
    if (!body.str || body.size < sizeof(flatbuffers::uoffset_t) + flatbuffers::kFileIdentifierLength ||
        body.size >= FLATBUFFERS_MAX_BUFFER_SIZE)
    { error = "Invalid network FlatBuffer"; return false; }

    // HTTP memory need not be aligned and is released after this callback. Copy
    // once into the scenario arena before verifying or reading typed structs.
    this->source_snapshot = str8(PushArrayNoZeroAligned(this->allocator.arena, U8, body.size, 8), body.size);
    MemoryCopy(this->source_snapshot.str, body.str, body.size);
    // Nodes/links are struct vectors, so table count depends on source columns,
    // not network size. The normal depth/table bounds permit large scenarios.
    flatbuffers::Verifier::Options options;
    options.max_depth = 64;
    options.max_tables = 1'000'000;
    flatbuffers::Verifier verifier(this->source_snapshot.str, this->source_snapshot.size, options);
    if (!wire::VerifyNetworkSnapshotBuffer(verifier))
    { error = "Invalid network FlatBuffer"; return false; }
    const wire::NetworkSnapshot* snapshot = wire::GetNetworkSnapshot(this->source_snapshot.str);
    if (snapshot->format_version() != 1)
    { error = "Unsupported network snapshot version"; return false; }
    if (snapshot->error())
    {
        error.assign(snapshot->error()->c_str(), snapshot->error()->size());
        if (error.empty()) error = "Network server returned an error";
        return false;
    }

    this->scenario = {snapshot->scenario()->c_str(), snapshot->scenario()->size()};
    const auto* source_revision = snapshot->revision();
    if (this->scenario.empty() || (!expected_scenario.empty() && this->scenario != expected_scenario) ||
        !source_revision || source_revision->size() == 0)
    { error = "Invalid network envelope"; return false; }
    this->revision = {source_revision->c_str(), source_revision->size()};

    const auto* positions = snapshot->node_positions();
    const auto* node_names = snapshot->node_ids();
    const auto* link_data = snapshot->links();
    const auto* link_names = snapshot->link_ids();
    const auto* origids = snapshot->origids();
    if (!positions || !node_names || !link_data || !link_names || !origids ||
        positions->size() != node_names->size() || link_data->size() != link_names->size() ||
        link_data->size() != origids->size() || !snapshot->nodes_source() ||
        !snapshot->links_source() || !snapshot->network_source())
    { error = "Invalid network snapshot arrays"; return false; }
    if (!_simulation_validate_attributes(snapshot->nodes_source(), positions->size()) ||
        !_simulation_validate_attributes(snapshot->links_source(), link_data->size()) ||
        !_simulation_validate_attributes(snapshot->network_source(), snapshot->network_source()->row_count()))
    { error = "Invalid network attribute table"; return false; }

    // IDs and source attributes remain views of the retained binary snapshot.
    // The known sizes also avoid repeated arena allocations while growing maps.
    this->nodes.reserve(positions->size());
    this->links.reserve(link_data->size());
    this->node_ids.reserve(positions->size());
    this->link_ids.reserve(link_data->size());
    for (U32 index = 0; index < positions->size(); ++index)
    {
        const auto* name = node_names->Get(index);
        const std::string_view id(name->c_str(), name->size());
        const auto* source_position = positions->Get(index);
        const glm::dvec3 position(source_position->x(), source_position->y(), source_position->z());
        if (id.empty() || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
        { error = "Node requires finite ECEF x/y/z; reimport the scenario database"; return false; }
        if (!this->node_ids.emplace(id, index).second)
        { error = "Duplicate node ID"; return false; }
        this->nodes.push_back({id, position});
    }
    for (U32 index = 0; index < link_data->size(); ++index)
    {
        const auto* name = link_names->Get(index);
        const std::string_view id(name->c_str(), name->size());
        const auto* data = link_data->Get(index);
        const U32 from = data->from_node(), to = data->to_node();
        const F64 length = data->length(), speed = data->freespeed();
        if (id.empty() || from >= this->nodes.size() || to >= this->nodes.size() ||
            !std::isfinite(length) || !std::isfinite(speed) || length < 0 || speed < 0)
        { error = "Invalid network link"; return false; }
        if (!this->link_ids.emplace(id, index).second)
        { error = "Duplicate link ID"; return false; }
        const F64 display_length = glm::length(this->nodes[to].position - this->nodes[from].position);
        if (!std::isfinite(display_length))
        { error = "Invalid network link geometry"; return false; }
        const auto* origid = origids->Get(index);
        this->links.push_back({id, from, to, length, speed, display_length, {origid->c_str(), origid->size()}});

        // Optional score errors do not invalidate topology or stop event replay.
        NetworkLink& link = this->links.back();
        const auto state = data->accessibility_state();
        if (state == wire::AccessibilityState::Missing)
            ++this->accessibility_diagnostics.missing_count;
        else if (state == wire::AccessibilityState::Valid || state == wire::AccessibilityState::Invalid)
        {
            const F64 score = data->accessibility();
            if (state == wire::AccessibilityState::Valid && std::isfinite(score) && score >= 0 && score <= 1)
            {
                link.accessibility = score;
                link.has_accessibility = true;
            }
            else
            {
                if (this->accessibility_diagnostics.invalid_count == 0)
                    this->accessibility_diagnostics.first_invalid_link_id = link.id;
                ++this->accessibility_diagnostics.invalid_count;
            }
        }
        else
        { error = "Invalid network accessibility state"; return false; }
    }

    // Compact projections are shared by all consumers for the network lifetime.
    this->geometry_positions = buffer_alloc<glm::dvec3>(this->allocator.arena, this->nodes.size());
    this->geometry_links = buffer_alloc<NetworkLinkView>(this->allocator.arena, this->links.size());
    for (U64 index = 0; index < this->nodes.size(); ++index)
        this->geometry_positions[index] = this->nodes[index].position;
    for (U64 index = 0; index < this->links.size(); ++index)
    {
        const NetworkLink& link = this->links[index];
        this->geometry_links[index] = {link.from, link.to, link.accessibility, link.has_accessibility, link.origid};
    }
    if (this->accessibility_diagnostics.missing_count || this->accessibility_diagnostics.invalid_count)
    {
        ScratchScope scratch = ScratchScope(&this->allocator.arena, 1);
        if (this->accessibility_diagnostics.missing_count)
            LogInfo(push_str8f(scratch.arena, "Scenario network: %llu links have no accessibility value\n",
                              this->accessibility_diagnostics.missing_count));
        if (this->accessibility_diagnostics.invalid_count)
        {
            const auto first = this->accessibility_diagnostics.first_invalid_link_id;
            log_user_error(push_str8f(scratch.arena,
                "Scenario network: %llu links have invalid accessibility; first link %.*s. "
                "Expected a finite value in [0, 1]; these scores are unavailable.\n",
                this->accessibility_diagnostics.invalid_count, (int)first.size(), first.data()));
        }
    }
    return true;
}

static bool _simulation_validate_attributes(const wire::AttributeTable* table, U32 row_count) noexcept
{
    prof_scope_marker;
    if (table->row_count() != row_count) return false;
    for (const auto* column : *table->columns())
    {
        if (column->name()->size() == 0 || column->values()->size() != row_count ||
            column->present()->size() != row_count)
            return false;
        for (U32 row = 0; row < row_count; ++row)
        {
            const U8 present = column->present()->Get(row);
            if (present > 1 || (!present && column->values()->Get(row)->size() != 0)) return false;
        }
    }
    return true;
}
}
