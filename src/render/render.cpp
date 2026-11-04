#include "core_inc.hpp"
#include "base/base_container.hpp"
#include "base/base_container_templates.hpp"
#include "base/base_lists.hpp"
#include "base/base_lists_templates.hpp"
#include "async/thread_pool.hpp"
#include "render/render_inc.hpp"
#include "draw/draw.hpp"
#include "misc/io.hpp"
#include "entrypoint.hpp"

namespace render
{
////////////////////////////////////////////////////////
// ~mgj: ThreadInput
render::ThreadWorkerCmdCtx*
thread_ctx_create()
{
    Context* ctx = dt_ctx_get();
    Arena* arena = arena_alloc();
    Debug_SetName(arena, "render thread command arena");
    Assert(arena);
    render::ThreadWorkerCmdCtx* thread_input = PushStruct(arena, render::ThreadWorkerCmdCtx);
    thread_input->arena = arena;
    thread_input->thread_pool = ctx->thread_pool;

    return thread_input;
}

void
thread_input_destroy(render::ThreadWorkerCmdCtx* thread_input)
{
    arena_release(thread_input->arena);
}

////////////////////////////////////////////////////////
// ~mgj: Handles
QueuedResource::QueuedResource() noexcept : ptr(0), gen_id(0), type(QueuedResourceKind::Undefined) {}
QueuedResource::QueuedResource(Image image) noexcept
    : ptr(image.ptr), gen_id(image.gen_id), type(QueuedResourceKind::Texture) {}
QueuedResource::QueuedResource(Buffer buffer) noexcept
    : ptr(buffer.ptr), gen_id(buffer.gen_id), type(QueuedResourceKind::Buffer) {}
QueuedResource::operator Image() const noexcept
{
    Assert(this->type == QueuedResourceKind::Texture);
    return {this->ptr, this->gen_id};
}
QueuedResource::operator Buffer() const noexcept
{
    Assert(this->type == QueuedResourceKind::Buffer);
    return {this->ptr, this->gen_id};
}

bool
is_handle_zero(Image handle)
{
    return handle.ptr == 0;
}

bool
is_handle_zero(Buffer handle)
{
    return handle.ptr == 0;
}

void
handle_list_push(ThreadWorkerCmdCtx* thread_ctx, render::QueuedResource handle)
{
    Assert(handle.u64);
    render::HandleNode* node = PushStruct(thread_ctx->arena, render::HandleNode);
    node->handle = handle;
    SLLQueuePush(thread_ctx->handles.first, thread_ctx->handles.last, node);
    thread_ctx->handles.count++;
}

render::QueuedResource
handle_list_first_handle(render::HandleList* list)
{
    Assert(list->first);
    return list->first->handle;
}

BufferUploadInfo::BufferUploadInfo(Span<U8> buffer, U64 type_size, U32 buffer_type, U32 elem_count) noexcept
    : buffer(buffer), type_size(type_size), buffer_type(buffer_type), elem_count(elem_count)
{
}

BufferUploadInfo
BufferUploadInfo::copy_to_arena(Arena* arena) noexcept
{
    BufferUploadInfo buffer_info = *this;
    buffer_info.buffer = span_alloc<U8>(arena, this->type_size * this->elem_count);
    return buffer_info;
}

} // namespace render
