#pragma once

#include <glm/glm.hpp>
#include "base/base_inc.hpp"
#include "shaders/shader_shared.h"

namespace async
{
struct ThreadPool;
}
// TODO: IO should not be a dependency of this layer
namespace io
{
struct IO;
};
namespace render
{

static const U32 MAX_FRAMES_IN_FLIGHT = 2;
////////////////////////////////
//~ mgj: Resource handles

enum class QueuedResourceKind : S32
{
    Undefined,
    Texture,
    Buffer
};

enum BufferType : U32
{
    BufferType_Invalid = 0,
    BufferType_Vertex = (1 << 0),
    BufferType_Index = (1 << 2),
    BufferType_Uniform = (1 << 3),
    BufferType_StorageBuffer = (1 << 4),
};

struct Image
{
    union
    {
        void* ptr;
        U64 u64;
        U32 u32[2];
        U16 u16[4];
        static_assert(sizeof(ptr) == 8, "ptr should be 8 bytes");
    };
    U64 gen_id;

    static Image
    texture_handle_create() noexcept;
};

struct Buffer
{
    union
    {
        void* ptr;
        U64 u64;
        U32 u32[2];
        U16 u16[4];
        static_assert(sizeof(ptr) == 8, "ptr should be 8 bytes");
    };
    U64 gen_id;

    static Buffer
    buffer_handle_create(BufferType buffer_type) noexcept;
};

// Internal transport for queues containing both resource kinds.
struct QueuedResource
{
    union
    {
        void* ptr;
        U64 u64;
        U32 u32[2];
        U16 u16[4];
        static_assert(sizeof(ptr) == 8, "ptr should be 8 bytes");
    };
    U64 gen_id;
    QueuedResourceKind type;

    QueuedResource() noexcept;
    QueuedResource(Image image) noexcept;
    QueuedResource(Buffer buffer) noexcept;
    explicit
    operator Image() const noexcept;
    explicit
    operator Buffer() const noexcept;
};

struct MeshHandle
{
    Buffer vertex_buffer_handle;
    Buffer index_buffer_handle;
};

template <typename T>
struct MappedHandleFrame
{
    T* data;
    render::Buffer handle;
};

template <typename T>
struct MappedHandle
{
    Span<MappedHandleFrame<T>> buffer;
};

template <typename T>
MappedHandle<void>
mapped_handle_erased(MappedHandle<T> handle)
{
    MappedHandle<void> result = {};
    result.buffer.data = (MappedHandleFrame<void>*)handle.buffer.data;
    result.buffer.size = handle.buffer.size;
    return result;
}

struct HandleNode
{
    HandleNode* next;
    B32 work_on_gpu_done;
    render::QueuedResource handle;
};

struct HandleList
{
    render::HandleNode* first;
    render::HandleNode* last;
    U32 count;
};

////////////////////////////////
struct ThreadWorkerCmdCtx;
typedef void (*ThreadLoadingFunc)(void* data, ThreadWorkerCmdCtx* thread_input);
typedef void (*ThreadGpuWorkDoneFunc)(ThreadWorkerCmdCtx* thread_input);
struct ThreadWorkerCmdCtx
{
    Arena* arena;
    async::ThreadPool* thread_pool;
    render::HandleList handles;

    void* cmd_buffer;
    void* user_data;
    ThreadLoadingFunc loading_func;
    ThreadGpuWorkDoneFunc gpu_work_done_func;
};
/////////////////////////////////

enum ResourceKind
{
    ResourceKind_Static,
    ResourceKind_Dynamic,
    ResourceKind_Stream,
    ResourceKind_COUNT,
};

enum Tex2DFormat
{
    Tex2DFormat_R8,
    Tex2DFormat_RG8,
    Tex2DFormat_RGBA8,
    Tex2DFormat_BGRA8,
    Tex2DFormat_R16,
    Tex2DFormat_RGBA16,
    Tex2DFormat_R32,
    Tex2DFormat_RG32,
    Tex2DFormat_RGBA32,
    Tex2DFormat_COUNT,
};
// Pipeline

enum class DepthCompare
{
    LessOrEqual,
    Always,
    Equal,
};

// ~mgj: Sampler
enum MipMapMode
{
    MipMapMode_Nearest = 0,
    MipMapMode_Linear = 1,
};

enum Filter
{
    Filter_Nearest = 0,
    Filter_Linear = 1,
};

enum SamplerAddressMode
{
    SamplerAddressMode_Repeat,
    SamplerAddressMode_MirroredRepeat,
    SamplerAddressMode_ClampToEdge,
    SamplerAddressMode_ClampToBorder,
};

struct SamplerInfo
{
    Filter min_filter;
    Filter mag_filter;
    MipMapMode mip_map_mode;
    SamplerAddressMode address_mode_u;
    SamplerAddressMode address_mode_v;
    bool unnormalized_coordinates;
};

struct BufferUploadInfo
{
    Span<U8> buffer;
    U64 type_size;
    U32 buffer_type;
    U32 elem_count;

    BufferUploadInfo(Span<U8> buffer, U64 type_size, U32 buffer_type, U32 elem_count) noexcept;

    template <typename T>
    BufferUploadInfo(Span<T> buffer, U32 buffer_type) noexcept;

    template <typename T>
    BufferUploadInfo(Arena* arena, T* buffer, U32 buffer_type) noexcept;

    BufferUploadInfo
    copy_to_arena(Arena* arena) noexcept;
};

struct ModelLodGeometry
{
    Buffer vertex_buffer_handle;
    // Shared sphere/error header, followed by meshlets or ordinary indices for the selected backend.
    Buffer lod_buffer_handle;
    U32 lod_count;
    U32 meshlet_count;    // Maximum meshlets in any LOD, used to size task dispatches.
    F32 lod_error_pixels; // Zero keeps full detail; otherwise maximum projected simplification error.
};

struct AgentModelInfo
{
    render::Image texture_h;
    glm::vec4 color;
    ModelLodGeometry lod_geometry;
};

template <typename T>
struct AssetItem
{
    AssetItem* next;
    AssetItem* prev;

    U64 gen_id;
    B32 is_loaded;
    T item;
};

template <typename T>
struct AssetItemList
{
    AssetItem<T>* first;
    AssetItem<T>* last;
    U32 count;
};

struct TextureLoadingInfo
{
    String8 tex_path;
};

enum class TilePipelineBits
{
    None = 0,
    ColorDisable = 1 << 0,
    DepthWriteDisable = 1 << 1,
    OverlayEnabled = 1 << 2,
    IsMapTile = 1 << 3,
    ColormapEnable = 1 << 4
};

constexpr bool
enable_bitmask(TilePipelineBits)
{
    return true;
}

struct TileVertex
{
    glm::vec3 pos;
    glm::vec2 uv;
    glm::vec2 overlay_uv;
    U32 road_segment_idx;
};

enum class TileMeshKind : U32
{
    Surface,
    Road,
    Count
};

struct TilePipelineData
{
    Buffer vertex_buffer_render_handle;
    Buffer index_buffer_render_handle;
    Buffer road_segment_buffer_handle;
    MappedHandle<shader::LinkAgentCount> link_agent_count_buffer;
    Image texture_handle;
    Image overlay_texture_handle;
    Buffer colormap_handle;

    Vec2F32 overlay_translation;
    Vec2F32 overlay_scale;
    S32 overlay_texture_coordinate_id;

    U32 index_count;
    U32 index_offset;

    F32 height_offset;
    F32 lod_fade;
    B32 road_test_enabled;

    TilePipelineBits pipeline_bits;
    DepthCompare depth_test_compare;

    F32 agent_count_reference;
    U32 overlay_option_idx;
    TileMeshKind mesh_kind;
};

struct TilePipelineDataNode
{
    TilePipelineData handles;
    TilePipelineDataNode* next;
};

struct TilePipelineDataList
{
    TilePipelineDataNode* first;
    TilePipelineDataNode* last;
};

struct Blend3DPipelineData
{
    Buffer vertex_buffer_handle;
    Buffer index_buffer_handle;
    Image texture_handle;
    Image colormap_handle;
    MappedHandle<void> camera_handle;
};

struct TileMesh
{
    Span<TileVertex> vertices;
    Span<U32> indices;
};

// A partition of the original tile: every triangle belongs to exactly one part.
struct TileMeshParts
{
    // Disjoint triangle sets. Together they cover the original tile surface.
    TileMesh meshes[enum_idx(TileMeshKind::Count)];
};

struct PrimitiveVertex
{
    glm::vec3 pos;
    glm::vec3 normal;
    glm::vec4 color;
    glm::vec2 uv;
};

struct PrimitiveMesh
{
    Span<PrimitiveVertex> vertices;
    Span<U16> indices;
};

struct Vertex3DBlend
{
    Vec3F32 pos;
    Vec2F32 uv;
    Vec2U32 object_id;
    Vec2F32 blend_factor;
};

struct Transform
{
    glm::vec4 x_basis;
    glm::vec4 y_basis;
    glm::vec4 z_basis;
    glm::vec4 w_basis;
};

struct Quad2F64
{
    glm::vec3 btm_lt_pos;
    glm::vec2 size;
    F64 height;
};

struct BBoxDraw
{
    Arena* arena;
    Image tex;
};

struct Line
{
    glm::vec3 from;
    glm::vec3 to;
    glm::vec3 color;
};

struct LineVertex
{
    glm::vec3 pos;
    glm::vec3 color;
};

struct PrimitiveInstance
{
    Span<glm::vec3> locations;
    F32 scale_factor;
    MeshHandle mesh_handle;
};

// Mesh handles must be created by render_model_lod_upload.
// Uses PrimitiveVertex meshes and one non-singular, orientation-preserving
// affine model-to-world transform per instance (translation, rotation, scale).
struct AgentMeshInstanceBatch
{
    Span<Transform> transforms;
    AgentModelInfo agent_model_info;
    Image texture_handle;
    B32 textured;
};

struct TextureUploadData
{
    U32 width;
    U32 height;
    U32 num_channels;
    U32 bytes_per_channel;
    U8* data;
    U32 data_byte_size;

    static TextureUploadData
    init(U8* data, U32 width, U32 height, U32 num_channels, U32 bytes_per_channel, U32 data_byte_size)
    {
        TextureUploadData result = {};
        result.width = width;
        result.height = height;
        result.num_channels = num_channels;
        result.bytes_per_channel = bytes_per_channel;
        result.data = data;
        result.data_byte_size = data_byte_size;
        return result;
    }

    static TextureUploadData
    init(U8* data, U32 width, U32 height, U32 num_channels, U32 bytes_per_channel)
    {
        TextureUploadData result = {};
        result.width = width;
        result.height = height;
        result.num_channels = num_channels;
        result.bytes_per_channel = bytes_per_channel;
        result.data = data;
        result.data_byte_size = width * height * num_channels * bytes_per_channel;
        return result;
    }
};

void
thread_cmd_buffer_end(ThreadWorkerCmdCtx* cmd_ctx);
void
thread_cmd_buffer_record(ThreadWorkerCmdCtx* thread_ctx);

ThreadWorkerCmdCtx*
thread_ctx_create();
void
thread_input_destroy(ThreadWorkerCmdCtx* thread_input);

bool
is_handle_zero(Image handle);
bool
is_handle_zero(Buffer handle);
void
handle_list_push(ThreadWorkerCmdCtx* thread_ctx, render::QueuedResource handle);
QueuedResource
handle_list_first_handle(HandleList* list);

//////////////////////////////////////////////////////////////////////////
// ~mgj: function declaration to be implemented by backend

void
render_ctx_create(String8 shader_path, io::IO* io_ctx, async::ThreadPool* thread_pool);
void
render_ctx_destroy();
void
render_frame(Vec2U32 framebuffer_dim, B32* in_out_framebuffer_resized, Vec2S64 mouse_cursor_pos,
             MappedHandle<void> camera_handle_void);
void
render_frame_wait();
void
gpu_work_update();
void
gpu_work_done_wait();
void
new_frame();
U64
latest_hovered_object_id_get();

// ~mgj: Texture loading interface
Image
texture_zero_handle_get();
Image
texture_handle_create(SamplerInfo* sampler_info);
Image
texture_load_async(SamplerInfo* sampler_info, String8 texture_path);

Image
texture_load_sync(render::SamplerInfo* sampler_info, TextureUploadData* tex_data, void* cmd);
Image
texture_load_sync(render::ThreadWorkerCmdCtx* thread_ctx, render::SamplerInfo* sampler_info, Span<U8> tex_buf);
void
handle_destroy(Image handle);
void
handle_destroy(Buffer handle);
void
handle_destroy_deferred(Image handle);
void
handle_destroy_deferred(Buffer handle);
// Retain a buffer before its owner releases it. Release with handle_destroy_deferred().
void
buffer_retain(Buffer handle);

void
handle_done_loading(render::HandleList handles);

void
blend_3d_draw(Blend3DPipelineData pipeline_input);

void
tile_pipeline_add(render::TilePipelineData* pipeline_input);
Buffer
buffer_load_async(BufferUploadInfo* buffer_info);

template <typename T>
Buffer
buffer_load_async(Span<T> data, U32 buffer_type) noexcept;

// Source data is consumed during the call, including the async worker's arena copy.
#if BUILD_DEBUG
#define buffer_load_immediate(data, buffer_type, name) _buffer_load_immediate(data, buffer_type, name)
#else
#define buffer_load_immediate(data, buffer_type, name) _buffer_load_immediate(data, buffer_type, S(""))
#endif

#if BUILD_DEBUG
#define buffer_load_sync(thread_ctx, data, buffer_type, name) _buffer_load_sync(thread_ctx, data, buffer_type, name)
#else
#define buffer_load_sync(thread_ctx, data, buffer_type, name) _buffer_load_sync(thread_ctx, data, buffer_type, S(""))
#endif

template <typename T>
MappedHandle<T>
mapped_buffer_create(Arena* arena, render::ThreadWorkerCmdCtx* thread_ctx, BufferType buffer_type, String8 debug_name);

template <typename T>
MappedHandle<T>
mapped_buffer_create(Arena* arena, render::ThreadWorkerCmdCtx* thread_ctx, BufferType buffer_type,
                     String8 debug_name, U64 element_count);

template <typename T>
void
mapped_buffer_destroy(MappedHandle<T> mapped_handle);
template <typename T>
void
mapped_buffer_add(MappedHandle<T> mut_handle, T* data);

template <typename T>
void
mapped_buffer_add(MappedHandle<T> mut_handle, Span<T> data);

template <typename T, typename H>
bool
is_resource_loaded(H handle, AssetItem<T>** out_asset);
bool
is_resource_loaded(Image handle);
bool
is_resource_loaded(Buffer handle);

// handle helpers

render::MeshHandle
mesh_handles_create_and_upload(render::PrimitiveMesh& prim_mesh);
ModelLodGeometry
render_model_lod_upload(PrimitiveMesh& mesh);
ModelLodGeometry
render_model_lod_upload(Span<PrimitiveVertex> vertices, Span<U32> indices, Arena* source_arena);
void
render_model_lod_destroy(ModelLodGeometry mesh);

// Private buffer upload implementations.
Buffer
_buffer_load_immediate(BufferUploadInfo* buffer_info, String8 debug_name);
Buffer
_buffer_load_sync(ThreadWorkerCmdCtx* thread_ctx, BufferUploadInfo* buffer_info, String8 debug_name);

template <typename T>
Buffer
_buffer_load_immediate(Span<T> data, U32 buffer_type, String8 debug_name) noexcept;
template <typename T>
Buffer
_buffer_load_sync(ThreadWorkerCmdCtx* thread_ctx, Span<T> data, U32 buffer_type, String8 debug_name) noexcept;
} // namespace render
