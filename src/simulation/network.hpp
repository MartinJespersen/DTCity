#pragma once
#include "base/base_inc.hpp"
#include <memory_resource>
#include <unordered_map>
#include <vector>
#include <string_view>
#include <glm/glm.hpp>

namespace simulation
{
// Bulk library storage uses the owning scenario arena.
class ArenaResource : public std::pmr::memory_resource
{
    Allocator* allocator;
  public:
    explicit ArenaResource(Allocator* allocator) noexcept;
  private:
    void* do_allocate(size_t bytes, size_t alignment) override;
    void do_deallocate(void*, size_t, size_t) override;
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override;
};
struct NetworkNode { std::string_view id; glm::dvec3 position; };
struct NetworkLink
{
    std::string_view id;
    U32 from, to;
    F64 length, speed, display_length;
    std::string_view origid;
    F64 accessibility = {};
    B32 has_accessibility = {};
};

// Road construction consumes this projection without replay or transport state.
// Link indices preserve the original Network::links order.
struct NetworkLinkView
{
    U32 from_node, to_node;
    F64 accessibility;
    B32 has_accessibility;
    std::string_view origid;
};
struct NetworkGeometryView
{
    U64 generation;
    Buffer<const glm::dvec3> node_positions;
    Buffer<const NetworkLinkView> links;
};
struct NetworkAccessibilityDiagnostics
{
    U64 missing_count, invalid_count;
    std::string_view first_invalid_link_id;
};
struct Network
{
    Allocator allocator;
    ArenaResource memory;
    // Aligned snapshot storage retains all source columns and owns string views.
    String8 source_snapshot = {};
    std::string_view scenario, revision;
    std::pmr::vector<NetworkNode> nodes;
    std::pmr::vector<NetworkLink> links;
    std::pmr::unordered_map<std::string_view, U32> node_ids, link_ids;
    // Materialized once on the load worker, in the same scenario arena.
    Buffer<glm::dvec3> geometry_positions = {};
    Buffer<NetworkLinkView> geometry_links = {};
    NetworkAccessibilityDiagnostics accessibility_diagnostics = {};
    Network() noexcept;
    // A requested scenario also requires a matching response envelope and revision.
    bool load(String8 body, std::string& error, std::string_view expected_scenario = {}) noexcept;
};

// Async road tasks retain the owner; the view never borrows frame or HTTP memory.
struct NetworkGeometrySnapshot
{
    std::shared_ptr<const Network> owner;
    NetworkGeometryView view;
};
}
