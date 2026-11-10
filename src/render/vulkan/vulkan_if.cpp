#include "core_inc.hpp"
#include "asset_manager.hpp"
#include "tile_height.hpp"
#include "base/base_core.hpp"
#include "render/render.hpp"
#include <atomic>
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

static void
null_texture_create(vulkan::Context* vk_ctx)
{
    render::SamplerInfo sampler_info = {
        .min_filter = render::Filter_Nearest,
        .mag_filter = render::Filter_Nearest,
        .mip_map_mode = render::MipMapMode_Nearest,
        .address_mode_u = render::SamplerAddressMode_Repeat,
        .address_mode_v = render::SamplerAddressMode_Repeat,
    };
    // Create a 1x1 RGBA8 image
    VmaAllocationCreateInfo vma_info = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    vulkan::ImageAllocation image_alloc = vulkan::image_allocation_create(
        1, 1, VK_SAMPLE_COUNT_1_BIT, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 1, vma_info, "null_texture image");

    vulkan::ImageViewResource image_view_resource = vulkan::image_view_resource_create(
        vk_ctx->device, image_alloc.image, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_ASPECT_COLOR_BIT, 1);

    // Transition image to SHADER_READ_ONLY_OPTIMAL
    VkCommandBuffer cmd;
    VkCommandBufferAllocateInfo alloc_info{};
    alloc_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc_info.commandPool = vk_ctx->command_pool;
    alloc_info.commandBufferCount = 1;
    vkAllocateCommandBuffers(vk_ctx->device, &alloc_info, &cmd);

    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin_info);

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image_alloc.image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr,
                         0, nullptr, 1, &barrier);

    vkEndCommandBuffer(cmd);

    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &cmd;
    vkQueueSubmit(vk_ctx->graphics_queue, 1, &submit_info, VK_NULL_HANDLE);
    vkQueueWaitIdle(vk_ctx->graphics_queue);

    vkFreeCommandBuffers(vk_ctx->device, vk_ctx->command_pool, 1, &cmd);

    vk_ctx->null_texture_handle = render::texture_handle_create(&sampler_info);
    render::AssetItem<vulkan::TextureHandle>* tex_asset =
        vulkan::asset_manager_texture_item_get(vk_ctx->null_texture_handle);
    AssertAlways(tex_asset);
    tex_asset->item.image_resource = vulkan::ImageResource(image_alloc, image_view_resource);
    tex_asset->item.staging_allocation = {};
    tex_asset->is_loaded = 1;

    vulkan::descriptor_set_update_bindless_texture(tex_asset->item.descriptor_set_idx, image_view_resource.image_view,
                                                   tex_asset->item.sampler);
}

// ~mgj: Vulkan Interface
void
render_ctx_create(String8 shader_path, io::IO* io_ctx, async::ThreadPool* thread_pool)
{
    ScratchScope scratch = ScratchScope(0, 0);

    Arena* arena = arena_alloc();
    Debug_SetName(arena, "vulkan context arena");

    vulkan::Context* vk_ctx = PushStruct(arena, vulkan::Context);
    vulkan::ctx_set(vk_ctx);
    vk_ctx->arena = arena;
    vk_ctx->render_thread_id = os_tid();

    const char* validation_layers[] = {"VK_LAYER_KHRONOS_validation"};
    vk_ctx->validation_layers = buffer_alloc<String8>(vk_ctx->arena, ArrayCount(validation_layers));
    for (U32 i = 0; i < ArrayCount(validation_layers); i++)
    {
        vk_ctx->validation_layers.data[i] = {str8_c_string(validation_layers[i])};
    }

    const char* device_extensions[] = {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
        VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME,
        VK_EXT_COLOR_WRITE_ENABLE_EXTENSION_NAME,
        VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME,
        VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
        VK_EXT_MEMORY_BUDGET_EXTENSION_NAME,
        VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME,
        VK_EXT_MESH_SHADER_EXTENSION_NAME,
#if BUILD_DEBUG && SHADER_DEBUG
        VK_KHR_SHADER_RELAXED_EXTENDED_INSTRUCTION_EXTENSION_NAME,
#endif
    };
    vk_ctx->device_extensions = buffer_alloc<String8>(vk_ctx->arena, ArrayCount(device_extensions));
    for (U32 i = 0; i < ArrayCount(device_extensions); i++)
    {
        vk_ctx->device_extensions.data[i] = {str8_c_string(device_extensions[i])};
    }

    vulkan::create_instance(vk_ctx);
    vulkan::debug_messenger_setup(vk_ctx);
    vulkan::surface_create(vk_ctx, io_ctx);
    vulkan::physical_device_pick(vk_ctx);
    vulkan::logical_device_create(scratch.arena, vk_ctx);

    // ~mgj: Blitting format
    vk_ctx->blit_format = VK_FORMAT_R8G8B8A8_SRGB;
    VkFormatProperties formatProperties;
    vkGetPhysicalDeviceFormatProperties(vk_ctx->physical_device, vk_ctx->blit_format, &formatProperties);
    if (!(formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
    {
        exit_with_error("texture image format does not support linear blitting!");
    }

    vk_ctx->object_id_format = VK_FORMAT_R32G32_UINT;

    vk_ctx->max_texture_count = 5000;
    vulkan::descriptor_pool_create(vk_ctx, vk_ctx->max_texture_count);

    // ~mgj: Create asset manager (includes VMA allocator)
    vk_ctx->asset_manager = vulkan::asset_manager_create(
        vk_ctx->physical_device, vk_ctx->device, vk_ctx->instance, vk_ctx->graphics_queue,
        vk_ctx->queue_family_indices.graphicsFamilyIndex, thread_pool, GB(1), vk_ctx->descriptor_pool);

    constexpr U64 dummy_storage_buffer_size = 64;
    U8 dummy_storage_buffer_data[dummy_storage_buffer_size] = {};
    Buffer<U8> dummy_storage_buffer = {.data = dummy_storage_buffer_data, .size = dummy_storage_buffer_size};
    render::BufferInfo dummy_storage_buffer_info =
        render::BufferInfo(dummy_storage_buffer, render::BufferType_StorageBuffer);
    vk_ctx->dummy_storage_buffer_handle =
        render::buffer_load_immediate(&dummy_storage_buffer_info, S("dummy storage buffer"));

    Vec2S32 vk_framebuffer_dim_s32 = io::wait_for_valid_framebuffer_size(io_ctx);
    Vec2U32 vk_framebuffer_dim_u32 = {(U32)vk_framebuffer_dim_s32.x, (U32)vk_framebuffer_dim_s32.y};
    vulkan::SwapChainSupportDetails swapchain_details =
        vulkan::query_swapchain_support(scratch.arena, vk_ctx->physical_device, vk_ctx->surface);
    VkExtent2D swapchain_extent = vulkan::choose_swap_extent(vk_framebuffer_dim_u32, swapchain_details.capabilities);
    vk_ctx->swapchain_resources = vulkan::swapchain_create(vk_ctx, &swapchain_details, swapchain_extent);

    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = vk_ctx->queue_family_indices.graphicsFamilyIndex;
    vk_ctx->command_pool = vulkan::command_pool_create(vk_ctx->device, &poolInfo);

    vulkan::command_buffers_create(vk_ctx);

    vulkan::profile_buffers_create(vk_ctx);

    // ~mgj: Drawing (TODO: Move out of vulkan context to own module)

    vk_ctx->texture_binding = 0;
    vk_ctx->bindless_descriptor_set_layout = vulkan::descriptor_set_layout_create_bindless_textures(
        vk_ctx->device, vk_ctx->texture_binding, vk_ctx->max_texture_count,
        VK_SHADER_STAGE_ALL); // TODO: VK_SHADER_STAGE_ALL is probably not the best flag
    vk_ctx->bindless_descriptor_set = vulkan::descriptor_set_allocate_bindless(
        vk_ctx->device, vk_ctx->descriptor_pool, vk_ctx->bindless_descriptor_set_layout, vk_ctx->max_texture_count);
    camera_descriptor_set_layout_create(vk_ctx);

    null_texture_create(vk_ctx);

    vk_ctx->render_frame_arena = arena_alloc();
    Debug_SetName(vk_ctx->render_frame_arena, "vulkan render frame arena");
    vk_ctx->tile_pipeline = vulkan::tile_pipeline_create(vk_ctx, shader_path);
    vk_ctx->road_tile_pipeline = vulkan::road_tile_pipeline_create(vk_ctx, shader_path);
    vulkan::_tile_height_pipeline_initialize(shader_path);
    vk_ctx->blend_3d_pipeline = vulkan::blend_3d_pipeline_create(shader_path);
    vk_ctx->primitive_pipeline = vulkan::primitive_pipeline_create(shader_path);
    vk_ctx->line_pipeline = vulkan::line_pipeline_create(vk_ctx, shader_path);
    vk_ctx->model_instance_pipeline = vulkan::model_instance_pipeline_create(shader_path);

    // sync objects
    VkSemaphoreTypeCreateInfo type_create_info{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type_create_info.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type_create_info.initialValue = 0;

    VkSemaphoreCreateInfo fence_sem_info{};
    fence_sem_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    fence_sem_info.pNext = &type_create_info;
    VK_CHECK_RESULT(
        vkCreateSemaphore(vk_ctx->device, &fence_sem_info, nullptr, &vk_ctx->in_flight_fence_sem.semaphore));
    vk_ctx->in_flight_fence_sem.count = 0;

    vk_ctx->image_available_semaphores = buffer_alloc<VkSemaphore>(vk_ctx->arena, MAX_FRAMES_IN_FLIGHT);
    VkSemaphoreCreateInfo semaphore_info{};
    semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (U32 i = 0; i < vk_ctx->image_available_semaphores.size; i++)
    {
        VK_CHECK_RESULT(
            vkCreateSemaphore(vk_ctx->device, &semaphore_info, nullptr, &vk_ctx->image_available_semaphores.data[i]));
    }
}

void
render_ctx_destroy()
{
    vulkan::Context* vk_ctx = vulkan::ctx_get();
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();

    vkDeviceWaitIdle(vk_ctx->device);

    vulkan::_tile_height_retire_poll();

    vulkan::profile_buffers_destroy(vk_ctx);

    // Asset manager must be destroyed first — it flushes pending GPU commands
    // that reference descriptor sets, pipelines, and other Vulkan resources

    for (U32 i = 0; i < ArrayCount(vk_ctx->model_3D_instance_buffer); i++)
    {
        render::handle_destroy_deferred(vk_ctx->model_3D_instance_buffer[i]);
        render::handle_destroy_deferred(vk_ctx->primitive_instance_buffer[i]);
        render::handle_destroy_deferred(vk_ctx->mesh_instance_buffer[i]);
        render::handle_destroy_deferred(vk_ctx->model_indirect_buffer[i]);
        render::handle_destroy_deferred(vk_ctx->line_buffer_handle[i]);
    }

    vulkan::swapchain_cleanup(vk_ctx->device, vk_ctx->swapchain_resources);

    render::handle_destroy(vk_ctx->null_texture_handle);
    render::handle_destroy(vk_ctx->dummy_storage_buffer_handle);
    vulkan::asset_manager_destroy(vk_ctx->asset_manager);
    vkDestroyCommandPool(vk_ctx->device, vk_ctx->command_pool, nullptr);

    vkDestroySurfaceKHR(vk_ctx->instance, vk_ctx->surface, nullptr);

    vkDestroyDescriptorPool(vk_ctx->device, vk_ctx->descriptor_pool, 0);

    vulkan::pipeline_destroy(&vk_ctx->tile_pipeline);
    vulkan::pipeline_destroy(&vk_ctx->road_tile_pipeline);
    vulkan::pipeline_destroy(&vk_ctx->blend_3d_pipeline);
    vulkan::pipeline_destroy(&vk_ctx->primitive_pipeline);
    vkDestroyPipeline(vk_ctx->device, vk_ctx->model_lod_compute_pipeline, nullptr);
    vkDestroyPipeline(vk_ctx->device, vk_ctx->tile_height_pipeline.pipeline, nullptr);
    vkDestroyPipelineLayout(vk_ctx->device, vk_ctx->tile_height_pipeline.layout, nullptr);
    vulkan::pipeline_destroy(&vk_ctx->model_instance_pipeline);
    vulkan::pipeline_destroy(&vk_ctx->line_pipeline);
    vulkan::pipeline_destroy(&vk_ctx->bbox_pipeline);

    vkDestroyDescriptorSetLayout(vk_ctx->device, vk_ctx->model_instance_descriptor_set_layout, nullptr);
    vkDestroyDescriptorSetLayout(vk_ctx->device, vk_ctx->bindless_descriptor_set_layout, nullptr);
    vkDestroyDescriptorSetLayout(vk_ctx->device, vk_ctx->camera_descriptor_set_layout, nullptr);
    vkDestroyDescriptorSetLayout(vk_ctx->device, vk_ctx->road_segment_descriptor_set_layout, nullptr);
    vkDestroyDescriptorSetLayout(vk_ctx->device, vk_ctx->storage_buffer_descriptor_set_layout, nullptr);
    vkDestroyDescriptorSetLayout(vk_ctx->device, vk_ctx->car_height_calculate_descriptor_set_layout, nullptr);

    // sync object destroy
    vkDestroySemaphore(vk_ctx->device, vk_ctx->in_flight_fence_sem.semaphore, nullptr);
    for (U32 i = 0; i < vk_ctx->image_available_semaphores.size; i++)
    {
        vkDestroySemaphore(vk_ctx->device, vk_ctx->image_available_semaphores.data[i], nullptr);
    }

    vkDestroyDevice(vk_ctx->device, nullptr);
    if (vk_ctx->enable_validation_layers)
    {
        vulkan::destroy_debug_utils_messenger_ext(vk_ctx->instance, vk_ctx->debug_messenger, nullptr);
    }
    vkDestroyInstance(vk_ctx->instance, nullptr);

    arena_release(vk_ctx->render_frame_arena);
    arena_release(vk_ctx->arena);
    vulkan::ctx_release();
}

void
render_frame(Vec2U32 framebuffer_dim, B32* in_out_framebuffer_resized, Vec2S64 mouse_cursor_pos,
             MappedHandle<void> camera_handle_void)
{
    prof_scope_marker;
    prof_frame_marker;
    ScratchScope scratch = ScratchScope(0, 0);
    vulkan::Context* vk_ctx = vulkan::ctx_get();

    U64 frame_index = vk_ctx->current_frame;
    vmaSetCurrentFrameIndex(vk_ctx->asset_manager->allocator, frame_index);

    U64 frame_wait_value = 0;
    if (vk_ctx->in_flight_fence_sem.count >= MAX_FRAMES_IN_FLIGHT)
    {
        frame_wait_value = vk_ctx->in_flight_fence_sem.count - MAX_FRAMES_IN_FLIGHT + 1;
    }
    if (frame_wait_value != 0)
    {
        prof_scope_marker_named("Wait for frame");
        VkSemaphoreWaitInfo fence_wait_info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        fence_wait_info.pSemaphores = &vk_ctx->in_flight_fence_sem.semaphore;
        fence_wait_info.semaphoreCount = 1;
        fence_wait_info.pValues = &frame_wait_value;
        VK_CHECK_RESULT(vkWaitSemaphores(vk_ctx->device, &fence_wait_info, UINT64_MAX));
    }

    // delete everyting in the deletion queue as all the command using its ressource have
    // finished execution at this point
    vulkan::deletion_queue_empty_next();
    vulkan::mapped_buffers_update();

    vulkan::SwapchainResources* swapchain_resources = vk_ctx->swapchain_resources;
    if (!swapchain_resources)
    {
        vulkan::SwapChainSupportDetails swapchain_details =
            vulkan::query_swapchain_support(scratch.arena, vk_ctx->physical_device, vk_ctx->surface);
        VkExtent2D swapchain_extent = vulkan::choose_swap_extent(framebuffer_dim, swapchain_details.capabilities);
        if (swapchain_extent.width != 0 && swapchain_extent.height != 0)
            vk_ctx->swapchain_resources = vulkan::swapchain_create(vk_ctx, &swapchain_details, swapchain_extent);
        return;
    }
    U32 image_idx = 0;
    {
        if (*in_out_framebuffer_resized)
        {
            *in_out_framebuffer_resized = false;
            vulkan::swapchain_recreate(framebuffer_dim);
            return;
        }

        {
            VkSemaphore image_available_semaphore = vk_ctx->image_available_semaphores.data[frame_index];
            prof_scope_marker_named("Acquire Next Image");
            VkResult result = vkAcquireNextImageKHR(vk_ctx->device, vk_ctx->swapchain_resources->swapchain, UINT64_MAX,
                                                    image_available_semaphore, VK_NULL_HANDLE, &image_idx);
            if (result == VK_ERROR_OUT_OF_DATE_KHR)
            {
                vulkan::swapchain_recreate(framebuffer_dim);
                return;
            }
            else if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
            {
                exit_with_error("failed to acquire swap chain image!");
            }
        }
    }

    VkCommandBuffer cmd_buffer = vk_ctx->command_buffers.data[frame_index];
    VK_CHECK_RESULT(vkResetCommandBuffer(cmd_buffer, 0));

    vulkan::command_buffer_record(image_idx, (U32)frame_index, mouse_cursor_pos, camera_handle_void);

    VkSemaphore image_available_semaphore = vk_ctx->image_available_semaphores.data[frame_index];
    VkSemaphore render_finished_semaphore = swapchain_resources->render_finished_semaphores.data[image_idx];

    VkSemaphoreSubmitInfo wait_semaphore_info{};
    wait_semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    wait_semaphore_info.semaphore = image_available_semaphore;
    wait_semaphore_info.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkSemaphoreSubmitInfo signal_info{};
    signal_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    signal_info.semaphore = render_finished_semaphore;
    signal_info.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    U64 fence_signal_value = ++vk_ctx->in_flight_fence_sem.count;
    VkSemaphoreSubmitInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    fence_info.semaphore = vk_ctx->in_flight_fence_sem.semaphore;
    fence_info.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    fence_info.value = fence_signal_value;

    VkCommandBufferSubmitInfo commandBufferInfo{};
    commandBufferInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    commandBufferInfo.commandBuffer = cmd_buffer;

    VkSemaphoreSubmitInfo submit_semaphore_info[] = {signal_info, fence_info};
    VkSubmitInfo2 submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit_info.waitSemaphoreInfoCount = 1;
    submit_info.pWaitSemaphoreInfos = &wait_semaphore_info;
    submit_info.signalSemaphoreInfoCount = ArrayCount(submit_semaphore_info);
    submit_info.pSignalSemaphoreInfos = submit_semaphore_info;
    submit_info.commandBufferInfoCount = 1;
    submit_info.pCommandBufferInfos = &commandBufferInfo;

    VK_CHECK_RESULT(vkQueueSubmit2(vk_ctx->graphics_queue, 1, &submit_info, NULL));
    vk_ctx->current_frame = (frame_index + 1) % MAX_FRAMES_IN_FLIGHT;

    VkSwapchainKHR swapchains[] = {vk_ctx->swapchain_resources->swapchain};
    VkPresentInfoKHR present_info{};
    present_info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present_info.waitSemaphoreCount = 1;
    present_info.pWaitSemaphores = &render_finished_semaphore;
    present_info.swapchainCount = 1;
    present_info.pSwapchains = swapchains;
    present_info.pImageIndices = &image_idx;
    present_info.pResults = nullptr; // Optional

    VkResult result = vkQueuePresentKHR(vk_ctx->present_queue, &present_info);
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR || *in_out_framebuffer_resized)
    {
        *in_out_framebuffer_resized = 0;
        vulkan::swapchain_recreate(framebuffer_dim);
    }
    else if (result != VK_SUCCESS)
    {
        exit_with_error("failed to present swap chain image!");
    }

    // Finish commands for the next render frame.
    gpu_work_update();
}

void
gpu_work_update()
{
    vulkan::asset_manager_execute_cmds();
    vulkan::asset_manager_cmd_done_check();
    vulkan::_tile_height_retire_poll();
}

void
gpu_work_done_wait()
{
    vulkan::Context* vk_ctx = vulkan::ctx_get();
    vkDeviceWaitIdle(vk_ctx->device);
}

void
new_frame()
{
    vulkan::Context* vk_ctx = vulkan::ctx_get();
    vk_ctx->mapped_handle_list = {};
    arena_clear(vk_ctx->render_frame_arena);
    vk_ctx->render_frame = PushStruct(vk_ctx->render_frame_arena, vulkan::RenderFrame);
    ImGui_ImplVulkan_NewFrame();
}

U64
latest_hovered_object_id_get()
{
    vulkan::Context* vk_ctx = vulkan::ctx_get();
    return vk_ctx->hovered_object_id;
}

// ~mgj: Texture interface functions
Handle
texture_zero_handle_get()
{
    vulkan::Context* vk_ctx = vulkan::ctx_get();
    return vk_ctx->null_texture_handle;
}

Handle
texture_handle_create(SamplerInfo* sampler_info)
{
    vulkan::Context* vk_ctx = vulkan::ctx_get();
    vulkan::AssetManager* asset_manager = vk_ctx->asset_manager;
    // ~mgj: Create sampler
    VkSamplerCreateInfo sampler_create_info = {};
    vulkan::sampler_create_info_from_sampler_info(sampler_info, &sampler_create_info);
    sampler_create_info.anisotropyEnable = VK_TRUE;
    sampler_create_info.maxAnisotropy = 4;
    VkSampler vk_sampler = vulkan::sampler_create(vk_ctx->device, &sampler_create_info);

    // ~mgj: Assign values to texture
    render::Handle asset_handle = render::Handle::texture_handle_create();
    os_mutex_scope_w(asset_manager->texture_mutex)
    {
        AssetItem<vulkan::TextureHandle>* asset_item = (AssetItem<vulkan::TextureHandle>*)asset_handle.ptr;
        vulkan::TextureHandle* texture = &asset_item->item;
        texture->descriptor_set_idx = vulkan::descriptor_index_allocate(&asset_manager->descriptor_index_allocator);
        texture->sampler = vk_sampler;
    }

    return asset_handle;
}

render::Handle
texture_load_async(render::SamplerInfo* sampler_info, String8 texture_path)
{
    ScratchScope scratch = ScratchScope(0, 0);
    render::ThreadWorkerCmdCtx* thread_input = render::thread_ctx_create();

    // ~mgj: make input ready for texture loading on thread
    render::TextureLoadingInfo* texture_load_info = PushStruct(thread_input->arena, render::TextureLoadingInfo);
    texture_load_info->tex_path = push_str8_copy(thread_input->arena, texture_path);
    thread_input->user_data = texture_load_info;
    render::Handle handle = render::texture_handle_create(sampler_info);
    render::handle_list_push(thread_input, handle);

    thread_input->loading_func = vulkan::texture_loading_from_path_thread;

    async::WorkerItem item = async::WorkerItem(thread_input, vulkan::thread_main);
    async::thread_pool_push(thread_input->thread_pool, &item);

    return handle;
}

Handle
texture_load_sync(render::ThreadWorkerCmdCtx* thread_ctx, render::SamplerInfo* sampler_info, Buffer<U8> tex_buf)
{
    ScratchScope scratch = ScratchScope(0, 0);

    Assert(tex_buf.size > 0 && "Texture file not found");
    render::Handle tex_handle = render::texture_handle_create(sampler_info);
    B32 err = vulkan::texture_gpu_upload_cmd_recording((VkCommandBuffer)thread_ctx->cmd_buffer, tex_handle, tex_buf);
    if (err)
    {
        ERROR_LOG("Error when uploading texture - Error id: %d\n", err);
    }
    render::handle_list_push(thread_ctx, tex_handle);

    return tex_handle;
}

Handle
texture_load_sync(render::SamplerInfo* sampler_info, TextureUploadData* tex_data, void* cmd)
{
    prof_scope_marker;
    ScratchScope scratch = ScratchScope(0, 0);

    // ~mgj: make input ready for texture loading on thread
    render::Handle handle = render::texture_handle_create(sampler_info);

    {
        Assert(tex_data);
        vulkan::ImageAllocationResource image_allocation_resource =
            vulkan::texture_upload_with_blitting((VkCommandBuffer)cmd, tex_data);

        render::AssetItem<vulkan::TextureHandle>* tex_asset =
            vulkan::asset_manager_item_get<vulkan::TextureHandle>(handle);
        if (tex_asset)
        {
            tex_asset->item.image_resource = image_allocation_resource.image_resource;
            tex_asset->item.staging_allocation = image_allocation_resource.staging_buffer_alloc;
        }
        else
        {
            buffer_destroy(&image_allocation_resource.staging_buffer_alloc);
            image_resource_destroy(image_allocation_resource.image_resource);
        }
    }
    return handle;
}

void
handle_destroy(render::Handle handle)
{
    handle_destroy_deferred(handle);
}

void
handle_destroy_deferred(render::Handle handle)
{
    if (render::is_handle_zero(handle) == false)
    {
        if (handle.type == HandleType::Buffer)
        {
            auto* item = vulkan::asset_manager_buffer_item_get(handle);
            Assert(item);
            U32 previous = item->item.reference_count.fetch_sub(1, std::memory_order_acq_rel);
            Assert(previous > 0);
            if (previous > 1)
                return;
        }
        vulkan::deletion_queue_push(handle);
    }
}

void
buffer_retain(render::Handle handle)
{
    if (render::is_handle_zero(handle))
        return;
    Assert(handle.type == HandleType::Buffer);
    auto* item = vulkan::asset_manager_buffer_item_get(handle);
    Assert(item);
    U32 previous = item->item.reference_count.fetch_add(1, std::memory_order_relaxed);
    Assert(previous > 0);
}

Handle
_buffer_load_sync(render::ThreadWorkerCmdCtx* thread_ctx, render::BufferInfo* buffer_info, String8 debug_name)
{
    prof_scope_marker;
    if (buffer_info->buffer.size == 0)
    {
        DEBUG_LOG("Zero handle created for buffer\n");
        InvalidPath;
        return render::handle_zero();
    }

    VmaAllocationCreateInfo vma_info = {0};
    vma_info.usage = VMA_MEMORY_USAGE_AUTO;
    vma_info.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

    Handle handle = vulkan::asset_manager_buffer_allocation_create(thread_ctx, buffer_info, vma_info);
    render::AssetItem<vulkan::BufferHandle>* asset_item_buffer = vulkan::asset_manager_buffer_item_get(handle);
    vulkan::BufferHandle* buffer_handle = &asset_item_buffer->item;

    // ~mgj: Create staging buffer allocation
    buffer_handle->staging_buffer = vulkan::asset_manager_buffer_from_staging(
        (VkCommandBuffer)thread_ctx->cmd_buffer, buffer_info, buffer_handle->buffer_alloc.buffer);

#if BUILD_DEBUG
    ScratchScope scratch = ScratchScope(0, 0);
    vulkan::asset_manager_debug_name_set(buffer_handle->buffer_alloc.allocation, debug_name);
    String8 staging_debug_name = str8_concat(scratch.arena, debug_name, S("(staging buffer)"));
    vulkan::asset_manager_debug_name_set(buffer_handle->staging_buffer.allocation, staging_debug_name);
#endif

    return handle;
}

Handle
_buffer_load_immediate(render::BufferInfo* buffer_info, String8 debug_name)
{
    if (buffer_info->buffer.size == 0)
    {
        DEBUG_LOG("Zero handle created for buffer\n");
        InvalidPath;
        return render::handle_zero();
    }

    render::Handle handle = vulkan::asset_manager_buffer_immediate_create(buffer_info, debug_name);
    return handle;
}

render::Handle
buffer_load_async(render::BufferInfo* buffer_info)
{
    prof_scope_marker;
    if (buffer_info->buffer.size == 0)
    {
        DEBUG_LOG("Zero handle created for buffer\n");
        InvalidPath;
        return render::handle_zero();
    }

    vulkan::Context* vk_ctx = vulkan::ctx_get();
    vulkan::AssetManager* asset_manager = vk_ctx->asset_manager;
    render::BufferType buffer_type = (render::BufferType)buffer_info->buffer_type;
    render::Handle asset_handle = render::Handle::buffer_handle_create(buffer_type);

    // ~mgj: Create buffer allocation
    VmaAllocationCreateInfo vma_info = {0};
    vma_info.usage = VMA_MEMORY_USAGE_AUTO;
    vma_info.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    VkBufferUsageFlags usage_flags = {};
    if (buffer_type & render::BufferType_Vertex)
        usage_flags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (buffer_type & render::BufferType_Index)
        usage_flags |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (buffer_type & render::BufferType_Uniform)
        usage_flags |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (buffer_type & render::BufferType_StorageBuffer)
        usage_flags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    Assert(usage_flags != 0);
    vulkan::BufferAllocation buffer = vulkan::_buffer_allocation_create(
        buffer_info->buffer.size, usage_flags | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &vma_info, nullptr);

    // ~mgj: Prepare buffer asset item
    os_mutex_scope_w(asset_manager->buffer_mutex)
    {
        AssetItem<vulkan::BufferHandle>* asset_item = (AssetItem<vulkan::BufferHandle>*)asset_handle.ptr;
        vulkan::BufferHandle* asset_buffer = (vulkan::BufferHandle*)&asset_item->item;
        asset_buffer->buffer_alloc = buffer;
        asset_buffer->item_byte_size = buffer_info->type_size;
        asset_buffer->elem_count = buffer_info->elem_count;
    }

    // ~mgj: Preparing buffer loading for another thread
    render::ThreadWorkerCmdCtx* thread_input = render::thread_ctx_create();
    render::handle_list_push(thread_input, asset_handle);

    // Copy buffer_info to thread_input arena to ensure it persists for async execution
    render::BufferInfo* buffer_info_copy = PushStruct(thread_input->arena, render::BufferInfo);
    *buffer_info_copy = *buffer_info;
    buffer_info_copy->buffer = buffer_alloc<U8>(thread_input->arena, buffer_info->buffer.size);
    MemoryCopy(buffer_info_copy->buffer.data, buffer_info->buffer.data, buffer_info->buffer.size);

    thread_input->user_data = buffer_info_copy;
    thread_input->loading_func = vulkan::buffer_loading_thread;

    async::WorkerItem item = async::WorkerItem(thread_input, vulkan::thread_main);
    async::thread_pool_push(thread_input->thread_pool, &item);

    return asset_handle;
}

void
tile_pipeline_add(render::TilePipelineData* pipeline_input)
{
    vulkan::Context* vk_ctx = vulkan::ctx_get();
    vulkan::RenderFrame* render_frame = vk_ctx->render_frame;

    render::AssetItem<vulkan::BufferHandle>* asset_vertex_buffer = 0;
    render::AssetItem<vulkan::BufferHandle>* asset_index_buffer = 0;
    render::AssetItem<vulkan::BufferHandle>* asset_road_segment_buffer = 0;
    render::AssetItem<vulkan::BufferHandle>* asset_dummy_storage_buffer = 0;
    render::AssetItem<vulkan::TextureHandle>* asset_base_texture = 0;
    render::AssetItem<vulkan::BufferHandle>* asset_colormap = 0;
    render::AssetItem<vulkan::TextureHandle>* overlay_tex = 0;

    B32 overlay_tex_loaded = render::is_resource_loaded(pipeline_input->overlay_texture_handle, &overlay_tex);
    B32 vertex_loaded = render::is_resource_loaded(pipeline_input->vertex_buffer_render_handle, &asset_vertex_buffer);
    B32 index_loaded = render::is_resource_loaded(pipeline_input->index_buffer_render_handle, &asset_index_buffer);
    B32 road_segment_loaded =
        render::is_resource_loaded(pipeline_input->road_segment_buffer_handle, &asset_road_segment_buffer);
    render::AssetItem<vulkan::BufferHandle>* asset_link_agent_counts = {};
    B32 link_agent_counts_loaded = false;
    if (pipeline_input->link_agent_count_buffer.buffer.size)
    {
        render::Handle count_handle = pipeline_input->link_agent_count_buffer.buffer[vk_ctx->current_frame].handle;
        link_agent_counts_loaded = render::is_resource_loaded(count_handle, &asset_link_agent_counts);
    }
    B32 dummy_storage_buffer_loaded =
        render::is_resource_loaded(vk_ctx->dummy_storage_buffer_handle, &asset_dummy_storage_buffer);
    AssertAlways(dummy_storage_buffer_loaded);
    B32 base_texture_loaded = render::is_resource_loaded(pipeline_input->texture_handle, &asset_base_texture);
    B32 colormap_loaded = render::is_resource_loaded(pipeline_input->colormap_handle, &asset_colormap);

    B32 overlay_enabled = false;
    B32 colormap_enabled = has_flag(pipeline_input->pipeline_bits, render::TilePipelineBits::ColormapEnable);
    B32 colormap_ready = colormap_loaded || colormap_enabled == false;
    if (vertex_loaded && index_loaded && base_texture_loaded && colormap_ready)
    {
        B32 overlay_uv_enabled = has_flag(pipeline_input->pipeline_bits, render::TilePipelineBits::OverlayEnabled);
        if (overlay_uv_enabled && pipeline_input->overlay_texture_coordinate_id == 0 &&
            render::is_handle_zero(pipeline_input->overlay_texture_handle) == false)
        {
            overlay_enabled = overlay_tex_loaded;
        }

        vulkan::TilePipelinePushConstants push_constants = {};
        push_constants.tex_idx = asset_base_texture->item.descriptor_set_idx;
        push_constants.overlay_tex_idx = overlay_tex_loaded ? overlay_tex->item.descriptor_set_idx : 0;
        push_constants.overlay_enabled = overlay_enabled;
        if (colormap_enabled)
        {
            push_constants.colormap_address = asset_colormap->item.buffer_alloc.device_address;
            push_constants.colormap_len = asset_colormap->item.buffer_alloc.size / (3 * sizeof(F32));
        }
        push_constants.overlay_translation_x = pipeline_input->overlay_translation.x;
        push_constants.overlay_translation_y = pipeline_input->overlay_translation.y;
        push_constants.overlay_scale_x = pipeline_input->overlay_scale.x;
        push_constants.overlay_scale_y = pipeline_input->overlay_scale.y;
        push_constants.height_offset = pipeline_input->height_offset;
        push_constants.lod_fade = pipeline_input->lod_fade;
        push_constants.road_test_enabled = pipeline_input->road_test_enabled && road_segment_loaded;
        push_constants.overlay_option_idx = pipeline_input->overlay_option_idx;
        push_constants.agent_count_reference = pipeline_input->agent_count_reference;
        if (pipeline_input->overlay_option_idx == shader::road_overlay_agent_count && !link_agent_counts_loaded)
            push_constants.road_test_enabled = false;

        vulkan::TilePipelineNode* node = PushStruct(vk_ctx->render_frame_arena, vulkan::TilePipelineNode);
        node->mesh_kind = pipeline_input->mesh_kind;
        node->vertex_alloc = asset_vertex_buffer->item.buffer_alloc;
        node->index_alloc = asset_index_buffer->item.buffer_alloc;
        node->road_segment_alloc = asset_dummy_storage_buffer->item.buffer_alloc;
        node->link_agent_count_alloc = link_agent_counts_loaded ? asset_link_agent_counts->item.buffer_alloc
                                                            : asset_dummy_storage_buffer->item.buffer_alloc;
        if (road_segment_loaded)
        {
            node->road_segment_alloc = asset_road_segment_buffer->item.buffer_alloc;
        }
        node->push_constants = push_constants;
        node->index_count = pipeline_input->index_count;
        node->index_buffer_offset = pipeline_input->index_offset;
        node->pipeline_bits = pipeline_input->pipeline_bits;
        node->depth_compare = pipeline_input->depth_test_compare;

        SLLQueuePush(render_frame->model_3D_list.first, render_frame->model_3D_list.last, node);
    }
    else
    {
        static U32 count = 0;
        count++;
        INFO_LOG("overlay texture: %d, vertex buffer: %d, index buffer: %d, base texture: %d, colormap texture: %d, "
                 "count: %d",
                 overlay_tex_loaded, vertex_loaded, index_loaded, base_texture_loaded, colormap_loaded, count);
    }
}

void
blend_3d_draw(render::Blend3DPipelineData pipeline_input)
{
    render::AssetItem<vulkan::BufferHandle>* asset_vertex_buffer = 0;
    render::AssetItem<vulkan::BufferHandle>* asset_index_buffer = 0;
    render::AssetItem<vulkan::TextureHandle>* asset_texture = 0;
    render::AssetItem<vulkan::TextureHandle>* asset_colormap = 0;
    if (render::is_resource_loaded(pipeline_input.index_buffer_handle, &asset_index_buffer) &&
        render::is_resource_loaded(pipeline_input.vertex_buffer_handle, &asset_vertex_buffer) &&
        render::is_resource_loaded(pipeline_input.texture_handle, &asset_texture) &&
        render::is_resource_loaded(pipeline_input.colormap_handle, &asset_colormap))
    {
        vulkan::blend_3d_bucket_add(&asset_vertex_buffer->item.buffer_alloc, &asset_index_buffer->item.buffer_alloc,
                                    pipeline_input.texture_handle, pipeline_input.colormap_handle,
                                    pipeline_input.camera_handle);
    }
}

render::AssetItem<vulkan::BufferHandle>*
_render_asset_item_get(render::Handle handle, vulkan::BufferHandle*)
{
    return handle.type == render::HandleType::Buffer ? vulkan::asset_manager_buffer_item_get(handle) : 0;
}

render::AssetItem<vulkan::TextureHandle>*
_render_asset_item_get(render::Handle handle, vulkan::TextureHandle*)
{
    return handle.type == render::HandleType::Texture ? vulkan::asset_manager_texture_item_get(handle) : 0;
}

bool
is_resource_loaded(render::Handle handle)
{
    switch (handle.type)
    {
        case render::HandleType::Buffer:
        {
            render::AssetItem<vulkan::BufferHandle>* asset = 0;
            return is_resource_loaded(handle, &asset);
        }
        case render::HandleType::Texture:
        {
            render::AssetItem<vulkan::TextureHandle>* asset = 0;
            return is_resource_loaded(handle, &asset);
        }
        default: break;
    }

    return false;
}

Handle
Handle::texture_handle_create()
{
    vulkan::AssetManager* asset_manager = vulkan::asset_manager_get();
    os_rw_mutex_take_w(asset_manager->texture_mutex);
    Handle handle = asset_manager_item_create(&asset_manager->texture_list, &asset_manager->texture_free_list,
                                              render::HandleType::Texture);
    os_rw_mutex_drop_w(asset_manager->texture_mutex);
    return handle;
}

Handle
Handle::buffer_handle_create(BufferType buffer_type)
{
    vulkan::AssetManager* asset_manager = vulkan::asset_manager_get();
    os_rw_mutex_take_w(asset_manager->buffer_mutex);
    Handle handle = asset_manager_item_create(&asset_manager->buffer_list, &asset_manager->buffer_free_list,
                                              render::HandleType::Buffer);
    render::AssetItem<vulkan::BufferHandle>* asset_item = (render::AssetItem<vulkan::BufferHandle>*)handle.ptr;
    asset_item->item.type = buffer_type;
    asset_item->item.reference_count.store(1, std::memory_order_relaxed);

    os_rw_mutex_drop_w(asset_manager->buffer_mutex);
    return handle;
}

void
thread_cmd_buffer_record(ThreadWorkerCmdCtx* thread_ctx)
{
    vulkan::AssetManager* asset_manager = vulkan::asset_manager_get();

    U32 thread_local_id = async::t_cur_thread_id;
    // ~mgj: Record the command buffer
    vulkan::AssetManagerCommandPool thread_cmd_pool =
        vulkan::asset_manager_cmd_pool_get(asset_manager, thread_local_id);
    thread_ctx->cmd_buffer = begin_command(asset_manager->device, &thread_cmd_pool);
}

void
thread_cmd_buffer_end(ThreadWorkerCmdCtx* cmd_ctx)
{
    U32 thread_local_id = async::t_cur_thread_id;
    vulkan::AssetManager* asset_manager = vulkan::asset_manager_get();
    vulkan::AssetManagerCommandPool thread_cmd_pool =
        vulkan::asset_manager_cmd_pool_get(asset_manager, thread_local_id);
    end_command(&thread_cmd_pool, (VkCommandBuffer)cmd_ctx->cmd_buffer);
    // Empty tile uploads still carry completion callbacks. Submit every ended
    // command buffer so callbacks run on the render thread and the context is freed.
    vulkan::asset_cmd_queue_item_enqueue(thread_local_id, cmd_ctx);
}

void
handle_done_loading(render::HandleList handles)
{
    for (render::HandleNode* node = handles.first; node; node = node->next)
    {
        render::Handle handle = node->handle;
        switch (handle.type)
        {
            case render::HandleType::Buffer:
            {
                render::AssetItem<vulkan::BufferHandle>* asset = vulkan::asset_manager_buffer_item_get(handle);
                if (asset)
                {
                    buffer_destroy(&asset->item.staging_buffer);
                    asset->item.staging_buffer.buffer = 0;
                    asset->is_loaded = 1;
                    node->work_on_gpu_done = 1;
                }
            }
            break;
            case render::HandleType::Texture:
            {
                render::AssetItem<vulkan::TextureHandle>* asset = vulkan::asset_manager_texture_item_get(handle);
                if (asset)
                {
                    vulkan::TextureHandle* texture = &asset->item;
                    vulkan::descriptor_set_update_bindless_texture(
                        texture->descriptor_set_idx, texture->image_resource.image_view_resource.image_view,
                        texture->sampler);
                    buffer_destroy(&asset->item.staging_allocation);
                    asset->is_loaded = 1;
                    node->work_on_gpu_done = 1;
                }
            }
            break;
            default: InvalidPath; break;
        }
    }
}

// handle helpers
MeshHandle
mesh_handles_create_and_upload(PrimitiveMesh& prim_mesh)
{
    BufferInfo vertex_buffer_info = BufferInfo(prim_mesh.vertices, BufferType_Vertex);
    BufferInfo index_buffer_info = BufferInfo(prim_mesh.indices, BufferType_Index);

    ThreadWorkerCmdCtx* thread_ctx = thread_ctx_create();
    thread_cmd_buffer_record(thread_ctx);
    defer(thread_cmd_buffer_end(thread_ctx));

    Handle vertex_handle = buffer_load_sync(thread_ctx, &vertex_buffer_info, S("Primitive Vertex Buffer Handle"));
    Handle index_handle = buffer_load_sync(thread_ctx, &index_buffer_info, S("Primitive Index Buffer Handle"));

    return render::MeshHandle{vertex_handle, index_handle};
}

ModelLodGeometry
render_model_lod_upload(PrimitiveMesh& mesh)
{
    ScratchScope scratch = ScratchScope(0, 0);
    Assert(mesh.indices.size % 3 == 0);
    // Expand the convenience PrimitiveMesh indices for the meshlet builder.
    Buffer<U32> indices = buffer_alloc<U32>(scratch.arena, mesh.indices.size);
    for (U64 i = 0; i < mesh.indices.size; ++i)
    {
        Assert(mesh.indices.data[i] < mesh.vertices.size);
        indices.data[i] = mesh.indices.data[i];
    }
    ModelLodGeometry result = render_model_lod_upload(mesh.vertices, indices, scratch.arena);
    return result;
}

ModelLodGeometry
render_model_lod_upload(Buffer<PrimitiveVertex> vertices, Buffer<U32> indices, Arena* source_arena)
{
    prof_scope_marker;
    ScratchScope scratch = ScratchScope(&source_arena, 1);
    bool mesh_shading = vulkan::ctx_get()->mesh_shading_enabled;
    if (indices.size == 0)
    {
        return {};
    }
    Assert(vertices.size > 0 && indices.size % 3 == 0);
    for (U32 index : indices)
    {
        Assert(index < vertices.size);
    }
    // Output limits match mesh_instance.mesh. Build once, not per instance.
    constexpr U32 max_vertices = 64;
    constexpr U32 max_triangles = 64;
    constexpr U32 max_lods = MODEL_LOD_MAX_COUNT;
    constexpr U32 header_words = MODEL_GEOMETRY_HEADER_WORD_COUNT;
    Buffer<meshopt_Meshlet> lod_meshlets[max_lods] = {};
    Buffer<U32> lod_vertex_refs[max_lods] = {};
    Buffer<U8> lod_triangles[max_lods] = {};
    F32 lod_errors[max_lods] = {};
    Buffer<U32> indexed_lods[max_lods] = {};
    U32 lod_count = 0;
    U32 max_meshlet_count = 0;
    U64 word_count = header_words;
    F32 error_scale = meshopt_simplifyScale(&vertices.data[0].pos.x, vertices.size, sizeof(PrimitiveVertex));
    U64 previous_index_count = indices.size + 1;
    for (U32 lod = 0; lod < max_lods; ++lod)
    {
        Buffer<U32> lod_indices = indices;
        if (lod > 0)
        {
            lod_indices = buffer_alloc<U32>(scratch.arena, indices.size);
            U64 target_count = (indices.size >> lod) / 3 * 3;
            if (target_count < 3)
            {
                break;
            }
            // Simplify against the original so errors do not accumulate between LODs.
            // Locked borders retain material boundaries and UV seams.
            F32 relative_error = 0;
            lod_indices.size = meshopt_simplify(lod_indices.data, indices.data, indices.size, &vertices.data[0].pos.x,
                                                vertices.size, sizeof(PrimitiveVertex), target_count, 0.05f,
                                                meshopt_SimplifyLockBorder, &relative_error);
            lod_errors[lod] = relative_error * error_scale;
        }
        if (lod_indices.size == 0 || lod_indices.size >= previous_index_count)
        {
            break;
        }
        previous_index_count = lod_indices.size;
        if (!mesh_shading)
        {
            indexed_lods[lod] = lod_indices;
            word_count += lod_indices.size;
            ++lod_count;
            continue;
        }
        U64 capacity = meshopt_buildMeshletsBound(lod_indices.size, max_vertices, max_triangles);
        lod_meshlets[lod] = buffer_alloc<meshopt_Meshlet>(scratch.arena, capacity);
        lod_vertex_refs[lod] = buffer_alloc<U32>(scratch.arena, capacity * max_vertices);
        lod_triangles[lod] = buffer_alloc<U8>(scratch.arena, capacity * max_triangles * 3);
        lod_meshlets[lod].size =
            meshopt_buildMeshlets(lod_meshlets[lod].data, lod_vertex_refs[lod].data, lod_triangles[lod].data,
                                  lod_indices.data, lod_indices.size, &vertices.data[0].pos.x, vertices.size,
                                  sizeof(PrimitiveVertex), max_vertices, max_triangles, 0.0f);
        max_meshlet_count = Max(max_meshlet_count, (U32)lod_meshlets[lod].size);
        for (meshopt_Meshlet& meshlet : lod_meshlets[lod])
        {
            word_count += MODEL_MESHLET_DESCRIPTOR_WORD_COUNT + meshlet.vertex_count + meshlet.triangle_count;
        }
        ++lod_count;
    }
    Assert(word_count <= max_U32 / sizeof(U32));
    Buffer<U32> meshlet_words = buffer_alloc<U32>(scratch.arena, word_count);
    glm::vec3 minimum = vertices.data[0].pos;
    glm::vec3 maximum = minimum;
    for (PrimitiveVertex& vertex : vertices)
    {
        minimum = (glm::min)(minimum, vertex.pos);
        maximum = (glm::max)(maximum, vertex.pos);
    }
    glm::vec3 center = (minimum + maximum) * 0.5f;
    F32 radius = glm::length(maximum - center);
    // Header: bounding sphere, LOD count, then [descriptor offset, count, error, reserved].
    MemoryCopy(meshlet_words.data + MODEL_GEOMETRY_CENTER_X_OFFSET, &center.x,
               MODEL_GEOMETRY_CENTER_COMPONENT_COUNT * sizeof(F32));
    MemoryCopy(meshlet_words.data + MODEL_GEOMETRY_RADIUS_OFFSET, &radius, sizeof(F32));
    meshlet_words.data[MODEL_GEOMETRY_LOD_COUNT_OFFSET] = lod_count;
    U32 offset = header_words;
    for (U32 lod = 0; lod < lod_count; ++lod)
    {
        U32 lod_entry = MODEL_GEOMETRY_LOD_TABLE_OFFSET + lod * MODEL_LOD_ENTRY_WORD_COUNT;
        if (!mesh_shading)
        {
            // The index buffer shares the metadata allocation; firstIndex skips its header.
            meshlet_words.data[lod_entry + MODEL_LOD_DATA_OFFSET] = offset;
            meshlet_words.data[lod_entry + MODEL_LOD_ELEMENT_COUNT_OFFSET] = (U32)indexed_lods[lod].size;
            MemoryCopy(meshlet_words.data + lod_entry + MODEL_LOD_ERROR_OFFSET, &lod_errors[lod], sizeof(F32));
            MemoryCopy(meshlet_words.data + offset, indexed_lods[lod].data, indexed_lods[lod].size * sizeof(U32));
            offset += (U32)indexed_lods[lod].size;
            continue;
        }
        U32 descriptors = offset;
        meshlet_words.data[lod_entry + MODEL_LOD_DATA_OFFSET] = descriptors;
        meshlet_words.data[lod_entry + MODEL_LOD_ELEMENT_COUNT_OFFSET] = (U32)lod_meshlets[lod].size;
        MemoryCopy(meshlet_words.data + lod_entry + MODEL_LOD_ERROR_OFFSET, &lod_errors[lod], sizeof(F32));
        offset += (U32)lod_meshlets[lod].size * MODEL_MESHLET_DESCRIPTOR_WORD_COUNT;
        for (U64 i = 0; i < lod_meshlets[lod].size; ++i)
        {
            U32 descriptor = descriptors + (U32)i * MODEL_MESHLET_DESCRIPTOR_WORD_COUNT;
            meshopt_Meshlet& meshlet = lod_meshlets[lod].data[i];
            U32* vertex_refs = lod_vertex_refs[lod].data + meshlet.vertex_offset;
            U8* triangles = lod_triangles[lod].data + meshlet.triangle_offset;
            meshopt_optimizeMeshlet(vertex_refs, triangles, meshlet.triangle_count, meshlet.vertex_count);
            meshlet_words.data[descriptor + MODEL_MESHLET_VERTEX_OFFSET] = offset;
            meshlet_words.data[descriptor + MODEL_MESHLET_TRIANGLE_OFFSET] = offset + meshlet.vertex_count;
            meshlet_words.data[descriptor + MODEL_MESHLET_VERTEX_COUNT_OFFSET] = meshlet.vertex_count;
            meshlet_words.data[descriptor + MODEL_MESHLET_TRIANGLE_COUNT_OFFSET] = meshlet.triangle_count;
            for (U32 v = 0; v < meshlet.vertex_count; ++v)
            {
                meshlet_words.data[offset++] = vertex_refs[v];
            }
            for (U32 t = 0; t < meshlet.triangle_count; ++t)
            {
                U8* triangle = triangles + t * 3;
                meshlet_words.data[offset++] = (U32(triangle[0]) << MODEL_TRIANGLE_INDEX_0_SHIFT) |
                                               (U32(triangle[1]) << MODEL_TRIANGLE_INDEX_1_SHIFT) |
                                               (U32(triangle[2]) << MODEL_TRIANGLE_INDEX_2_SHIFT);
            }
        }
    }
    Assert(offset == word_count);
    BufferInfo vertex_info = BufferInfo(vertices, BufferType_StorageBuffer);
    BufferInfo index_info = BufferInfo(meshlet_words,
        mesh_shading ? BufferType_StorageBuffer : BufferType_StorageBuffer | BufferType_Index);
    ThreadWorkerCmdCtx* thread_ctx = thread_ctx_create();
    thread_cmd_buffer_record(thread_ctx);
    defer(thread_cmd_buffer_end(thread_ctx));
    Handle vertex_handle = buffer_load_sync(thread_ctx, &vertex_info, S("Model LOD Vertices"));
    Handle index_handle = buffer_load_sync(thread_ctx, &index_info, S("Model LOD Geometry"));
    ModelLodGeometry result = {vertex_handle, index_handle, lod_count, max_meshlet_count, 1.0f};
    return result;
}

void
render_model_lod_destroy(ModelLodGeometry mesh)
{
    if (mesh.lod_count > 0)
    {
        handle_destroy_deferred(mesh.vertex_buffer_handle);
        handle_destroy_deferred(mesh.lod_buffer_handle);
    }
}

} // namespace render
