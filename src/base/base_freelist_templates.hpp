#pragma once

#include "base_freelist.hpp"

// Template implementations
template <typename T>
SpanHandle<T>
span_from_pow2_freelist(Arena* arena, Pow2Freelist* freelist, U64 count)
{
    U64 element_byte_size = sizeof(T);
    U64 requested_capacity = Max(count, 1ULL);
    Assert(requested_capacity <= UINT64_MAX / element_byte_size);

    U64 arr_offset = _pow2_freelist_offset_calc<T>();
    U64 requested_byte_size = requested_capacity * element_byte_size;
    U64 alloc_size = _pow2_freelist_alloc_size_find(requested_byte_size, arr_offset, freelist->exponent_min);
    U32 free_list_idx = _pow2_freelist_idx_from_alloc_size(alloc_size, freelist->exponent_min, freelist->exponent_count);

    Pow2FreelistNode* dyn_arr_node = freelist->free_list[free_list_idx];
    if (dyn_arr_node)
    {
        SLLStackPop(freelist->free_list[free_list_idx]);
    }
    else
    {
        dyn_arr_node = (Pow2FreelistNode*)PushArrayNoZeroAligned(arena, U8, alloc_size, POW2_FREELIST_ALIGN);
        dyn_arr_node->next = nullptr;
        dyn_arr_node->gen_id = 1;
    }

    T* data = (T*)((U8*)dyn_arr_node + arr_offset);
    MemoryZero(data, requested_byte_size);

    SpanHandle<T> buffer_handle = SpanHandle(data, requested_capacity, dyn_arr_node->gen_id);

    return buffer_handle;
}

template <typename T>
bool
span_push_to_freelist(Pow2Freelist* freelist, SpanHandle<T>& handle)
{
    bool result = false;
    if (handle.gen_id)
    {
        U64 arr_offset = _pow2_freelist_offset_calc<T>();
        U64 alloc_size = _pow2_freelist_alloc_size_find(handle.buffer.size * sizeof(T), arr_offset, freelist->exponent_min);
        U64 free_list_idx = _pow2_freelist_idx_from_alloc_size(alloc_size, freelist->exponent_min, freelist->exponent_count);

        Pow2FreelistNode* dyn_arr_node = (Pow2FreelistNode*)((U8*)handle.buffer.data - arr_offset);
        if (handle.gen_id == dyn_arr_node->gen_id)
        {
            SLLStackPush(freelist->free_list[free_list_idx], dyn_arr_node);
            dyn_arr_node->gen_id += 1;
            if (dyn_arr_node->gen_id == 0)
            {
                dyn_arr_node->gen_id = 1;
            }
            handle.buffer = {};
            handle.gen_id = 0;
            result = true;
        }
    }
    return result;
}

template <typename T>
U32
_pow2_freelist_offset_calc()
{
    Assert(Max(8, AlignOf(T)) <= POW2_FREELIST_ALIGN);
    return POW2_FREELIST_ALIGN;
}

template <typename T>
bool
SpanHandle<T>::span_try_get(Span<T>* out)
{
    bool result = false;
    if (this->gen_id)
    {
        U32 arr_offset = _pow2_freelist_offset_calc<T>();
        Pow2FreelistNode* dyn_arr_node = (Pow2FreelistNode*)((U8*)this->buffer.data - arr_offset);
        if (this->gen_id == dyn_arr_node->gen_id)
        {
            result = true;
            *out = this->buffer;
        }
    }
    return result;
}
