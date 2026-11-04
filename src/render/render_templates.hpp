#pragma once

#include "render.hpp"

// Template implementations
namespace render
{
template <typename T>
render::BufferUploadInfo::BufferUploadInfo(Span<T> buffer, U32 buffer_type) noexcept
{
    U64 byte_count = buffer.size * sizeof(T);
    Span<U8> general_buffer = {.data = (U8*)buffer.data, .size = byte_count};
    this->buffer = general_buffer;
    this->type_size = sizeof(T);
    this->buffer_type = buffer_type;
    this->elem_count = buffer.size;
}

template <typename T>
render::BufferUploadInfo::BufferUploadInfo(Arena* arena, T* input, U32 buffer_type) noexcept
{
    T* node = PushStruct(arena, T);
    *node = *input;
    Span<U8> general_buffer = {.data = (U8*)node, .size = sizeof(T)};
    this->buffer = general_buffer;
    this->type_size = sizeof(T);
    this->buffer_type = buffer_type;
    this->elem_count = 1;
}

template <typename T>
Buffer
buffer_load_async(Span<T> data, U32 buffer_type) noexcept
{
    BufferUploadInfo buffer_info(data, buffer_type);
    return buffer_load_async(&buffer_info);
}

// Private typed adapters share the existing upload implementations.
template <typename T>
Buffer
_buffer_load_immediate(Span<T> data, U32 buffer_type, String8 debug_name) noexcept
{
    BufferUploadInfo buffer_info(data, buffer_type);
    return _buffer_load_immediate(&buffer_info, debug_name);
}

template <typename T>
Buffer
_buffer_load_sync(ThreadWorkerCmdCtx* thread_ctx, Span<T> data, U32 buffer_type, String8 debug_name) noexcept
{
    BufferUploadInfo buffer_info(data, buffer_type);
    return _buffer_load_sync(thread_ctx, &buffer_info, debug_name);
}

}
