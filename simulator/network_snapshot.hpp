#pragma once

#include <memory>
#include <memory_resource>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "simulation/network_wire.hpp"

// An HTTP writer retains this owner after the database mutex is released.
struct SimulatorNetworkSnapshot
{
    Allocator allocator;
    String8 body = {};
    String8 scenario = {};
    String8 revision = {};

    SimulatorNetworkSnapshot() noexcept;
};

struct SimulatorNetworkReply
{
    String8 body;
    int status;
    String8 revision;
    std::shared_ptr<const SimulatorNetworkSnapshot> owner;
};

// Builder growth and temporary lookup/vector storage share one scratch lifetime.
class SimulatorNetworkMemory : public flatbuffers::Allocator, public std::pmr::memory_resource
{
    Arena* arena;

public:
    explicit SimulatorNetworkMemory(Arena* arena) noexcept;
    uint8_t* allocate(size_t size) noexcept override;
    void deallocate(uint8_t*, size_t) noexcept override;

private:
    void* do_allocate(size_t size, size_t alignment) noexcept override;
    void do_deallocate(void*, size_t, size_t) noexcept override;
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override;
};

struct SimulatorNetworkColumn
{
    flatbuffers::Offset<flatbuffers::String> name;
    std::pmr::vector<flatbuffers::Offset<flatbuffers::String>> values;
    std::pmr::vector<uint8_t> present;

    SimulatorNetworkColumn(SimulatorNetworkMemory* memory, flatbuffers::Offset<flatbuffers::String> name) noexcept;
};

struct SimulatorNetworkWriter
{
    SimulatorNetworkMemory memory;
    flatbuffers::FlatBufferBuilder builder;
    std::pmr::vector<simulation::wire::NodePosition> node_positions;
    std::pmr::vector<simulation::wire::LinkData> links;
    std::pmr::vector<flatbuffers::Offset<flatbuffers::String>> node_ids, link_ids, origids;
    std::pmr::unordered_map<std::string_view, U32> node_indices;
    std::pmr::unordered_map<std::string_view, U32> link_indices;
    flatbuffers::Offset<simulation::wire::AttributeTable> tables[3] = {};

    explicit SimulatorNetworkWriter(Arena* arena) noexcept;
};

static SimulatorNetworkReply
simulator_network_reply(Arena* arena, sqlite3* db, String8 scenario, String8 revision = {});
static SimulatorNetworkReply
simulator_network_error_reply(Arena* arena, String8 scenario, const char* error, int status);
static String8
simulator_network_revision(Arena* arena, sqlite3* db);
static String8
simulator_error_reply(Arena* arena, String8 scenario, U64 request_id, const char* error);
static bool
_simulator_network_read(Arena* arena, sqlite3* db, SimulatorNetworkWriter* writer, U64* hash);
static bool
_simulator_network_validate(sqlite3* db);
static bool
_simulator_network_utf8(const U8* text, U64 size);
static bool
_simulator_number(sqlite3_stmt* stmt, int column, F64* out);
static String8
_simulator_json_write(Arena* arena, yyjson_mut_doc* doc);
