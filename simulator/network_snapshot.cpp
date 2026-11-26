#include "diagnostics.hpp"
#include "base/base_inc.hpp"
#include "third_party/sqlite/sqlite3.h"
#include "third_party/yyjson/yyjson.h"
#include "simulation/protocol.hpp"
#include <cmath>
#include <cctype>
#include <cstdlib>
#include "network_snapshot.hpp"

SimulatorNetworkSnapshot::SimulatorNetworkSnapshot() noexcept : allocator(Allocator::create()) {}
SimulatorNetworkMemory::SimulatorNetworkMemory(Arena* arena) noexcept : arena(arena) {}
uint8_t* SimulatorNetworkMemory::allocate(size_t size) noexcept
{
    return (uint8_t*)arena_push(this->arena, size, alignof(std::max_align_t));
}
void SimulatorNetworkMemory::deallocate(uint8_t*, size_t) noexcept {}
void* SimulatorNetworkMemory::do_allocate(size_t size, size_t alignment) noexcept
{
    return arena_push(this->arena, size, alignment);
}
void SimulatorNetworkMemory::do_deallocate(void*, size_t, size_t) noexcept {}
bool SimulatorNetworkMemory::do_is_equal(const std::pmr::memory_resource& other) const noexcept
{
    return this == &other;
}
SimulatorNetworkColumn::SimulatorNetworkColumn(SimulatorNetworkMemory* memory,
    flatbuffers::Offset<flatbuffers::String> name) noexcept : name(name), values(memory), present(memory) {}
SimulatorNetworkWriter::SimulatorNetworkWriter(Arena* arena) noexcept : memory(arena),
    builder(1024, &this->memory), node_positions(&this->memory), links(&this->memory),
    node_ids(&this->memory), link_ids(&this->memory), origids(&this->memory),
    node_indices(&this->memory), link_indices(&this->memory) {}

static SimulatorNetworkReply
simulator_network_reply(Arena* arena, sqlite3* db, String8 scenario, String8 revision)
{
    if (!db) return simulator_network_error_reply(arena, scenario, "unknown_scenario", 404);
    // Source tables, numeric projections and the revision share one SQLite snapshot.
    if (sqlite3_exec(db, "SAVEPOINT dtcity_network_reply", NULL, NULL, NULL) != SQLITE_OK)
        return simulator_network_error_reply(arena, scenario, "database_unavailable", 503);
    defer(sqlite3_exec(db, "RELEASE dtcity_network_reply", NULL, NULL, NULL));
    ScratchScope scratch = ScratchScope(&arena, 1);
    SimulatorNetworkWriter writer(scratch.arena);
    U64 hash = 14695981039346656037ULL;
    if (!_simulator_network_read(scratch.arena, db, &writer, revision.size ? NULL : &hash))
        return simulator_network_error_reply(arena, scenario, "invalid_network", 422);
    if (!revision.size) revision = push_str8f(scratch.arena, "%016llx", hash);

    auto& builder = writer.builder;
    auto node_positions = builder.CreateVectorOfStructs(writer.node_positions.data(), writer.node_positions.size());
    auto node_ids = builder.CreateVector(writer.node_ids.data(), writer.node_ids.size());
    auto links = builder.CreateVectorOfStructs(writer.links.data(), writer.links.size());
    auto link_ids = builder.CreateVector(writer.link_ids.data(), writer.link_ids.size());
    auto origids = builder.CreateVector(writer.origids.data(), writer.origids.size());
    auto scenario_offset = builder.CreateString((const char*)scenario.str, scenario.size);
    auto revision_offset = builder.CreateString((const char*)revision.str, revision.size);
    auto root = simulation::wire::CreateNetworkSnapshot(builder, 1, scenario_offset, revision_offset, 0,
        node_positions, node_ids, links, link_ids, origids, writer.tables[0], writer.tables[1], writer.tables[2]);
    simulation::wire::FinishNetworkSnapshotBuffer(builder, root);

    // Copy once into exact retained storage. Arena-backed builder growth cannot
    // reclaim old buffers individually; scratch release discards them together.
    auto owner = std::make_shared<SimulatorNetworkSnapshot>();
    owner->body = push_str8_copy(owner->allocator.arena, str8(builder.GetBufferPointer(), builder.GetSize()));
    owner->scenario = push_str8_copy(owner->allocator.arena, scenario);
    owner->revision = push_str8_copy(owner->allocator.arena, revision);
    return {owner->body, 200, owner->revision, std::move(owner)};
}

static SimulatorNetworkReply
simulator_network_error_reply(Arena* arena, String8 scenario, const char* error, int status)
{
    SimulatorNetworkMemory memory(arena);
    flatbuffers::FlatBufferBuilder builder(256, &memory);
    auto scenario_offset = builder.CreateString((const char*)scenario.str, scenario.size);
    auto error_offset = builder.CreateString(error);
    auto root = simulation::wire::CreateNetworkSnapshot(builder, 1, scenario_offset, 0, error_offset);
    simulation::wire::FinishNetworkSnapshotBuffer(builder, root);
    return {str8(builder.GetBufferPointer(), builder.GetSize()), status, {}, {}};
}

static String8
simulator_network_revision(Arena* arena, sqlite3* db)
{
    U64 hash = 14695981039346656037ULL;
    if (!db || !_simulator_network_validate(db) || !_simulator_network_read(arena, db, NULL, &hash)) return {};
    return push_str8f(arena, "%016llx", hash);
}

static String8
simulator_error_reply(Arena* arena, String8 scenario, U64 request_id, const char* error)
{
    yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
    if (!doc) return {};
    defer(yyjson_mut_doc_free(doc));
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_uint(doc, root, "msg_id", (U64)simulation::SimulationMessageKind::EventStream);
    yyjson_mut_obj_add_uint(doc, root, "request_id", request_id);
    yyjson_mut_obj_add_strncpy(doc, root, "scenario", (char*)scenario.str, scenario.size);
    yyjson_mut_obj_add_strcpy(doc, root, "error", error);
    return _simulator_json_write(arena, doc);
}

static bool
_simulator_network_read(Arena* arena, sqlite3* db, SimulatorNetworkWriter* writer, U64* hash)
{
    const char* queries[] = {"SELECT * FROM nodes ORDER BY id", "SELECT * FROM links ORDER BY id",
                             "SELECT * FROM network ORDER BY record_type"};
    const char* counts[] = {"SELECT count(*) FROM nodes", "SELECT count(*) FROM links", "SELECT count(*) FROM network"};
    const char* field_names[] = {"id", "x", "y", "z", "from", "to", "length", "freespeed", "origid", "accessibility"};
    // Hash exact source values with length boundaries, in stable table/row order.
    // This token detects dataset changes; it is not an authentication checksum.
    for (U32 table = 0; table < ArrayCount(queries); ++table)
    {
        sqlite3_stmt* stmt = NULL;
        int result = sqlite3_prepare_v2(db, queries[table], -1, &stmt, NULL);
        defer(sqlite3_finalize(stmt));
        if (result != SQLITE_OK) return false;
        int column_count = sqlite3_column_count(stmt);
        for (int column = 0; column < column_count; ++column)
        {
            const char* name = sqlite3_column_name(stmt, column);
            if (!_simulator_network_utf8((const U8*)name, strlen(name))) return false;
        }
        int fields[ArrayCount(field_names)];
        for (int& field : fields) field = -1;
        std::pmr::vector<SimulatorNetworkColumn> columns(writer ? &writer->memory : std::pmr::get_default_resource());
        U32 row_count = 0;
        flatbuffers::Offset<flatbuffers::String> empty;
        if (writer)
        {
            // Reserve row vectors once rather than retaining successive capacities
            // in an arena. count(*) uses SQLite's table count without decoding cells.
            sqlite3_stmt* count = NULL;
            result = sqlite3_prepare_v2(db, counts[table], -1, &count, NULL);
            defer(sqlite3_finalize(count));
            if (result != SQLITE_OK || sqlite3_step(count) != SQLITE_ROW) return false;
            sqlite3_int64 rows = sqlite3_column_int64(count, 0);
            if (rows < 0 || rows > UINT32_MAX) return false;
            size_t capacity = (size_t)rows;
            columns.reserve((size_t)column_count);
            empty = writer->builder.CreateString("");
            for (int column = 0; column < column_count; ++column)
            {
                const char* name = sqlite3_column_name(stmt, column);
                for (U32 field = 0; field < ArrayCount(fields); ++field)
                    if (strcmp(name, field_names[field]) == 0) fields[field] = column;
                columns.emplace_back(&writer->memory, writer->builder.CreateString(name));
                columns.back().values.reserve(capacity);
                columns.back().present.reserve(capacity);
            }
            if (table == 0)
            {
                if (fields[0] < 0) return false;
                writer->node_positions.reserve(capacity);
                writer->node_ids.reserve(capacity);
                writer->node_indices.reserve(capacity);
            }
            if (table == 1)
            {
                writer->links.reserve(capacity);
                writer->link_ids.reserve(capacity);
                writer->origids.reserve(capacity);
                writer->link_indices.reserve(capacity);
            }
        }
        if (hash) *hash = (*hash ^ (table + 1)) * 1099511628211ULL;
        while ((result = sqlite3_step(stmt)) == SQLITE_ROW)
        {
            if (row_count == UINT32_MAX) return false;
            if (writer && table < 2)
            {
                // Typed projections and topology validation use the same source row
                // being serialized. IDs retain their exact text, including zeros.
                if (fields[0] < 0) return false;
                const U8* id = sqlite3_column_text(stmt, fields[0]);
                U64 id_size = (U64)sqlite3_column_bytes(stmt, fields[0]);
                if (!id || !id_size) return false;
                String8 owned_id = push_str8_copy(arena, str8((U8*)id, id_size));
                std::string_view identity((const char*)owned_id.str, owned_id.size);
                if (table == 0)
                {
                    F64 position[3] = {};
                    for (U32 axis = 0; axis < 3; ++axis)
                        if (fields[axis + 1] < 0 || !_simulator_number(stmt, fields[axis + 1], &position[axis])) return false;
                    if (!writer->node_indices.emplace(identity, row_count).second) return false;
                    writer->node_positions.emplace_back(position[0], position[1], position[2]);
                }
                else
                {
                    for (U32 field = 4; field <= 7; ++field)
                        if (fields[field] < 0) return false;
                    U32 endpoints[2] = {};
                    for (U32 endpoint = 0; endpoint < 2; ++endpoint)
                    {
                        int column = fields[endpoint + 4];
                        const U8* text = sqlite3_column_text(stmt, column);
                        if (!text) return false;
                        auto found = writer->node_indices.find(std::string_view((const char*)text, sqlite3_column_bytes(stmt, column)));
                        if (found == writer->node_indices.end()) return false;
                        endpoints[endpoint] = found->second;
                    }
                    F64 length = 0, speed = 0;
                    if (!_simulator_number(stmt, fields[6], &length) || !_simulator_number(stmt, fields[7], &speed) ||
                        length < 0 || speed < 0 || !writer->link_indices.emplace(identity, row_count).second) return false;
                    F64 accessibility = 0;
                    auto state = simulation::wire::AccessibilityState::Missing;
                    int score_column = fields[9];
                    if (score_column >= 0 && sqlite3_column_type(stmt, score_column) != SQLITE_NULL)
                    {
                        if (_simulator_number(stmt, score_column, &accessibility) && accessibility >= 0 && accessibility <= 1)
                            state = simulation::wire::AccessibilityState::Valid;
                        else
                        {
                            state = simulation::wire::AccessibilityState::Invalid;
                            accessibility = 0;
                        }
                    }
                    writer->links.emplace_back(endpoints[0], endpoints[1], length, speed, accessibility, state);
                }
            }
            if (hash) *hash = (*hash ^ 0xff) * 1099511628211ULL;
            for (int column = 0; column < column_count; ++column)
            {
                const char* name = sqlite3_column_name(stmt, column);
                const U8* value = sqlite3_column_text(stmt, column);
                U64 size = (U64)sqlite3_column_bytes(stmt, column);
                bool missing = sqlite3_column_type(stmt, column) == SQLITE_NULL;
                if (!_simulator_network_utf8(value, size)) return false;
                if (hash)
                {
                    const U8* source_fields[] = {(const U8*)name, value};
                    U64 sizes[] = {(U64)strlen(name), size};
                    *hash = (*hash ^ (missing ? 1 : 2)) * 1099511628211ULL;
                    for (U32 field = 0; field < 2; ++field)
                    {
                        U64 length = sizes[field];
                        for (U32 byte = 0; byte < 8; ++byte)
                            *hash = (*hash ^ ((length >> (byte * 8)) & 0xff)) * 1099511628211ULL;
                        for (U64 byte = 0; byte < length; ++byte)
                            *hash = (*hash ^ source_fields[field][byte]) * 1099511628211ULL;
                    }
                }
                if (writer)
                {
                    auto offset = size ? writer->builder.CreateString((const char*)value, size) : empty;
                    columns[column].values.push_back(offset);
                    columns[column].present.push_back(missing ? 0 : 1);
                    if (table == 0 && column == fields[0]) writer->node_ids.push_back(offset);
                    if (table == 1 && column == fields[0]) writer->link_ids.push_back(offset);
                    if (table == 1 && column == fields[8]) writer->origids.push_back(offset);
                }
            }
            if (writer && table == 1 && fields[8] < 0) writer->origids.push_back(empty);
            ++row_count;
        }
        if (result != SQLITE_DONE) return false;
        if (writer)
        {
            std::pmr::vector<flatbuffers::Offset<simulation::wire::AttributeColumn>> offsets(&writer->memory);
            offsets.reserve(columns.size());
            for (auto& column : columns)
            {
                auto values = writer->builder.CreateVector(column.values.data(), column.values.size());
                auto present = writer->builder.CreateVector(column.present.data(), column.present.size());
                offsets.push_back(simulation::wire::CreateAttributeColumn(writer->builder, column.name, values, present));
            }
            auto source_columns = writer->builder.CreateVector(offsets.data(), offsets.size());
            writer->tables[table] = simulation::wire::CreateAttributeTable(writer->builder, row_count, source_columns);
        }
    }
    return true;
}

static bool
_simulator_network_validate(sqlite3* db)
{
    sqlite3_stmt* nodes = NULL;
    int result = sqlite3_prepare_v2(db, "SELECT * FROM nodes ORDER BY id", -1, &nodes, NULL);
    defer(sqlite3_finalize(nodes));
    if (result != SQLITE_OK) return false;
    int id = -1;
    int coordinates[] = {-1, -1, -1};
    const char* coordinate_names[] = {"x", "y", "z"};
    for (int column = 0; column < sqlite3_column_count(nodes); ++column)
    {
        const char* name = sqlite3_column_name(nodes, column);
        if (strcmp(name, "id") == 0) id = column;
        for (U32 i = 0; i < ArrayCount(coordinates); ++i)
            if (strcmp(name, coordinate_names[i]) == 0) coordinates[i] = column;
    }
    if (id < 0) return false;
    while ((result = sqlite3_step(nodes)) == SQLITE_ROW)
    {
        const char* identity = (const char*)sqlite3_column_text(nodes, id);
        if (!identity || !*identity) return false;
        bool present[3] = {};
        for (U32 i = 0; i < ArrayCount(coordinates); ++i)
        {
            int column = coordinates[i];
            if (column < 0 || sqlite3_column_type(nodes, column) == SQLITE_NULL) continue;
            F64 number = 0;
            if (!_simulator_number(nodes, column, &number)) return false;
            present[i] = true;
        }
        if (!(present[0] && present[1] && present[2])) return false;
    }
    if (result != SQLITE_DONE) return false;
    sqlite3_stmt* count = NULL;
    result = sqlite3_prepare_v2(db, "SELECT count(*) FROM links", -1, &count, NULL);
    defer(sqlite3_finalize(count));
    if (result != SQLITE_OK || sqlite3_step(count) != SQLITE_ROW) return false;
    // An empty imported table has only its id column.
    if (sqlite3_column_int64(count, 0) == 0) return true;
    sqlite3_stmt* stmt = NULL;
    result = sqlite3_prepare_v2(db,
        "SELECT l.length,l.freespeed,n1.id,n2.id,l.id FROM links l "
        "LEFT JOIN nodes n1 ON n1.id=l.\"from\" LEFT JOIN nodes n2 ON n2.id=l.\"to\"", -1, &stmt, NULL);
    defer(sqlite3_finalize(stmt));
    if (result != SQLITE_OK) return false;
    while ((result = sqlite3_step(stmt)) == SQLITE_ROW)
    {
        const char* link_id = (const char*)sqlite3_column_text(stmt, 4);
        if (!link_id || !*link_id) return false;
        F64 length = 0, speed = 0;
        if (!_simulator_number(stmt, 0, &length) || !_simulator_number(stmt, 1, &speed) ||
            length < 0 || speed < 0 || sqlite3_column_type(stmt, 2) == SQLITE_NULL ||
            sqlite3_column_type(stmt, 3) == SQLITE_NULL) return false;
    }
    return result == SQLITE_DONE;
}

static bool
_simulator_network_utf8(const U8* text, U64 size)
{
    for (U64 offset = 0; offset < size;)
    {
        if (text[offset] < 0x80)
        {
            ++offset;
            continue;
        }
        // SQLite supplies a trailing NUL byte. Include it in the decode bound:
        // the base decoder requires a lookahead for a final two-byte sequence.
        UnicodeDecode decoded = utf8_decode((U8*)text + offset, size - offset + 1);
        U32 value = decoded.codepoint;
        if (value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff) ||
            (decoded.inc == 2 && value < 0x80) || (decoded.inc == 3 && value < 0x800) ||
            (decoded.inc == 4 && value < 0x10000)) return false;
        offset += decoded.inc;
    }
    return true;
}

static bool
_simulator_number(sqlite3_stmt* stmt, int column, F64* out)
{
    const char* text = (const char*)sqlite3_column_text(stmt, column);
    if (!text || !*text) return false;
    const char* limit = text + sqlite3_column_bytes(stmt, column);
    char* end = NULL;
    F64 value = strtod(text, &end);
    if (end == text || !std::isfinite(value)) return false;
    while (end < limit && std::isspace((unsigned char)*end)) ++end;
    if (end != limit) return false;
    *out = value;
    return true;
}

static String8
_simulator_json_write(Arena* arena, yyjson_mut_doc* doc)
{
    size_t size = 0;
    char* text = yyjson_mut_write(doc, 0, &size);
    if (!text) return {};
    defer(free(text));
    return push_str8_copy(arena, str8((U8*)text, size));
}
