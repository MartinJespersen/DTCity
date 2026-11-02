#pragma once

#include "render.hpp"

// Template implementations
namespace render
{
template <typename T>
render::BufferInfo::BufferInfo(Span<T> buffer, U32 buffer_type)
{
    U64 byte_count = buffer.size * sizeof(T);
    Span<U8> general_buffer = {.data = (U8*)buffer.data, .size = byte_count};
    this->buffer = general_buffer;
    this->type_size = sizeof(T);
    this->buffer_type = buffer_type;
    this->elem_count = buffer.size;
}

template <typename T>
render::BufferInfo::BufferInfo(Arena* arena, T* input, U32 buffer_type)
{
    T* node = PushStruct(arena, T);
    *node = *input;
    Span<U8> general_buffer = {.data = (U8*)node, .size = sizeof(T)};
    this->buffer = general_buffer;
    this->type_size = sizeof(T);
    this->buffer_type = buffer_type;
    this->elem_count = 1;
}

}
