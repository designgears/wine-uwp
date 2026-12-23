/*
 * Memory and fences shared with another Vulkan device
 *
 * Copyright 2026 Wine project
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

/* A D3D12 heap and a D3D12 fence opened from their shared handles, for D3D11On12. The heap is seen as one buffer, which
 * resources are copied to and from on the GPU. The fence is a timeline semaphore: the context's next submission waits
 * for it, or the current one signals it.
 *
 * The heap must be D3D12_HEAP_TYPE_DEFAULT and made of the first device-local memory type, as vkd3d does; importing
 * needs the exporter's memory type, and there is no way to ask for it.
 *
 * Strictly, exclusive buffers need a queue family ownership transfer to and from VK_QUEUE_FAMILY_EXTERNAL for their
 * contents to be defined. D3D12 has no way to express that, and drivers don't need it for buffers. */

#include "wined3d_private.h"
#include "wined3d_vk.h"

WINE_DEFAULT_DEBUG_CHANNEL(d3d);

struct wined3d_shared_buffer
{
    struct wined3d_device *device;
    struct wined3d_bo_vk bo;
};

struct wined3d_shared_fence
{
    struct wined3d_device *device;
    VkSemaphore vk_semaphore;
};

static bool wined3d_shared_buffer_init(struct wined3d_shared_buffer *buffer, HANDLE handle, VkDeviceSize size)
{
    const struct wined3d_adapter_vk *adapter_vk = wined3d_adapter_vk(buffer->device->adapter);
    struct wined3d_device_vk *device_vk = wined3d_device_vk(buffer->device);
    const struct wined3d_vk_info *vk_info = &device_vk->vk_info;
    VkImportMemoryWin32HandleInfoKHR import_info = {0};
    VkExternalMemoryBufferCreateInfo external_info = {0};
    VkBufferCreateInfo create_info = {0};
    VkMemoryAllocateInfo allocate_info = {0};
    struct wined3d_bo_vk *bo = &buffer->bo;
    VkMemoryRequirements requirements;
    unsigned int memory_type_idx;
    VkResult vr;

    external_info.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    external_info.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT;

    create_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    create_info.pNext = &external_info;
    create_info.size = size;
    create_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    create_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if ((vr = VK_CALL(vkCreateBuffer(device_vk->vk_device, &create_info, NULL, &bo->vk_buffer))) < 0)
    {
        WARN("Failed to create Vulkan buffer, vr %s.\n", wined3d_debug_vkresult(vr));
        return false;
    }

    VK_CALL(vkGetBufferMemoryRequirements(device_vk->vk_device, bo->vk_buffer, &requirements));
    memory_type_idx = wined3d_adapter_vk_get_memory_type_index(adapter_vk, ~0u, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memory_type_idx == ~0u || !(requirements.memoryTypeBits & (1u << memory_type_idx)) || requirements.size > size)
    {
        WARN("The heap cannot hold the buffer (memory type %u of %#x, size %s of %s).\n", memory_type_idx,
                requirements.memoryTypeBits, wine_dbgstr_longlong(requirements.size), wine_dbgstr_longlong(size));
        goto fail;
    }

    import_info.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
    import_info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT;
    import_info.handle = handle;

    allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate_info.pNext = &import_info;
    allocate_info.allocationSize = size;
    allocate_info.memoryTypeIndex = memory_type_idx;
    if ((vr = VK_CALL(vkAllocateMemory(device_vk->vk_device, &allocate_info, NULL, &bo->vk_memory))) < 0)
    {
        WARN("Failed to import memory, vr %s.\n", wined3d_debug_vkresult(vr));
        goto fail;
    }

    if ((vr = VK_CALL(vkBindBufferMemory(device_vk->vk_device, bo->vk_buffer, bo->vk_memory, 0))) < 0)
    {
        WARN("Failed to bind buffer memory, vr %s.\n", wined3d_debug_vkresult(vr));
        VK_CALL(vkFreeMemory(device_vk->vk_device, bo->vk_memory, NULL));
        goto fail;
    }

    bo->b.refcount = 1;
    list_init(&bo->b.users);
    bo->size = size;
    bo->usage = create_info.usage;
    bo->memory_type = adapter_vk->memory_properties.memoryTypes[memory_type_idx].propertyFlags;
    return true;

fail:
    VK_CALL(vkDestroyBuffer(device_vk->vk_device, bo->vk_buffer, NULL));
    return false;
}

/* The caller keeps the handle. */
HRESULT CDECL wined3d_shared_buffer_open(struct wined3d_device *device, HANDLE handle, UINT64 size,
        struct wined3d_shared_buffer **buffer)
{
    struct wined3d_shared_buffer *object;

    TRACE("device %p, handle %p, size %s, buffer %p.\n", device, handle, wine_dbgstr_longlong(size), buffer);

    if (!wined3d_adapter_is_vk(device->adapter)
            || !wined3d_adapter_vk(device->adapter)->vk_info.supported[WINED3D_VK_KHR_EXTERNAL_MEMORY_WIN32])
        return WINED3DERR_NOTAVAILABLE;

    if (!(object = calloc(1, sizeof(*object))))
        return E_OUTOFMEMORY;
    object->device = device;
    if (!wined3d_shared_buffer_init(object, handle, size))
    {
        free(object);
        return WINED3DERR_NOTAVAILABLE;
    }

    TRACE("Created shared buffer %p.\n", object);
    *buffer = object;
    return WINED3D_OK;
}

static void wined3d_shared_buffer_destroy_object(void *object)
{
    struct wined3d_shared_buffer *buffer = object;
    struct wined3d_context *context;

    context = context_acquire(buffer->device, NULL, 0);
    wined3d_context_vk_destroy_bo(wined3d_context_vk(context), &buffer->bo);
    context_release(context);
    free(buffer);
}

/* Copies that were already asked for are still made. */
void CDECL wined3d_shared_buffer_destroy(struct wined3d_shared_buffer *buffer)
{
    TRACE("buffer %p.\n", buffer);

    wined3d_mutex_lock();
    wined3d_cs_destroy_object(buffer->device->cs, wined3d_shared_buffer_destroy_object, buffer);
    wined3d_mutex_unlock();
}

void wined3d_shared_buffer_vk_copy(struct wined3d_shared_buffer *buffer, struct wined3d_context *context,
        struct wined3d_resource *resource, unsigned int sub_resource_idx,
        const struct wined3d_shared_buffer_layout *layout, bool to_shared)
{
    struct wined3d_bo_address shared = {&buffer->bo.b, (uint8_t *)(uintptr_t)layout->offset};
    struct wined3d_texture *texture;
    struct wined3d_box box;

    if (resource->type == WINED3D_RTYPE_BUFFER)
    {
        struct wined3d_buffer *d3d_buffer = buffer_from_resource(resource);
        struct wined3d_range range = {.size = resource->size};
        struct wined3d_bo_address address;

        if (!wined3d_buffer_load_location(d3d_buffer, context, WINED3D_LOCATION_BUFFER))
        {
            ERR("Failed to load buffer %p.\n", d3d_buffer);
            return;
        }
        if (!to_shared)
        {
            wined3d_buffer_copy_bo_address(d3d_buffer, context, 0,
                    wined3d_const_bo_address(&shared), resource->size);
            return;
        }
        address.buffer_object = d3d_buffer->buffer_object;
        address.addr = NULL;
        wined3d_context_copy_bo_address(context, &shared, &address, 1, &range, WINED3D_MAP_WRITE);
        return;
    }

    texture = texture_from_resource(resource);
    wined3d_texture_get_level_box(texture, sub_resource_idx % texture->level_count, &box);
    if (to_shared)
    {
        if (!wined3d_texture_load_location(texture, sub_resource_idx, context, WINED3D_LOCATION_TEXTURE_RGB))
        {
            ERR("Failed to load texture %p, %u.\n", texture, sub_resource_idx);
            return;
        }
        texture->texture_ops->texture_download_data(context, texture, sub_resource_idx, WINED3D_LOCATION_TEXTURE_RGB,
                &box, &shared, resource->format, 0, 0, 0, layout->row_pitch, layout->slice_pitch);
        return;
    }
    if (!wined3d_texture_prepare_location(texture, sub_resource_idx, context, WINED3D_LOCATION_TEXTURE_RGB))
    {
        ERR("Failed to prepare texture %p, %u.\n", texture, sub_resource_idx);
        return;
    }
    texture->texture_ops->texture_upload_data(context, wined3d_const_bo_address(&shared), resource->format, &box,
            layout->row_pitch, layout->slice_pitch, texture, sub_resource_idx, WINED3D_LOCATION_TEXTURE_RGB, 0, 0, 0);
    wined3d_texture_validate_location(texture, sub_resource_idx, WINED3D_LOCATION_TEXTURE_RGB);
    wined3d_texture_invalidate_location(texture, sub_resource_idx, ~WINED3D_LOCATION_TEXTURE_RGB);
}

/* The caller keeps the handle. */
HRESULT CDECL wined3d_shared_fence_open(struct wined3d_device *device, HANDLE handle, struct wined3d_shared_fence **fence)
{
    struct wined3d_device_vk *device_vk = wined3d_device_vk(device);
    const struct wined3d_vk_info *vk_info = &device_vk->vk_info;
    VkImportSemaphoreWin32HandleInfoKHR import_info = {0};
    VkSemaphoreTypeCreateInfo type_info = {0};
    VkSemaphoreCreateInfo create_info = {0};
    struct wined3d_shared_fence *object;
    VkResult vr;

    TRACE("device %p, handle %p, fence %p.\n", device, handle, fence);

    if (!wined3d_adapter_is_vk(device->adapter) || !vk_info->supported[WINED3D_VK_KHR_EXTERNAL_SEMAPHORE_WIN32]
            || !vk_info->supported[WINED3D_VK_KHR_TIMELINE_SEMAPHORE])
        return WINED3DERR_NOTAVAILABLE;

    if (!(object = calloc(1, sizeof(*object))))
        return E_OUTOFMEMORY;
    object->device = device;

    type_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    type_info.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    create_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    create_info.pNext = &type_info;
    if ((vr = VK_CALL(vkCreateSemaphore(device_vk->vk_device, &create_info, NULL, &object->vk_semaphore))) < 0)
    {
        WARN("Failed to create semaphore, vr %s.\n", wined3d_debug_vkresult(vr));
        free(object);
        return WINED3DERR_NOTAVAILABLE;
    }

    import_info.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR;
    import_info.semaphore = object->vk_semaphore;
    import_info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
    import_info.handle = handle;
    if ((vr = VK_CALL(vkImportSemaphoreWin32HandleKHR(device_vk->vk_device, &import_info))) < 0)
    {
        WARN("Failed to import semaphore, vr %s.\n", wined3d_debug_vkresult(vr));
        VK_CALL(vkDestroySemaphore(device_vk->vk_device, object->vk_semaphore, NULL));
        free(object);
        return WINED3DERR_NOTAVAILABLE;
    }

    TRACE("Created shared fence %p.\n", object);
    *fence = object;
    return WINED3D_OK;
}

static void wined3d_shared_fence_destroy_object(void *object)
{
    struct wined3d_shared_fence *fence = object;
    struct wined3d_device_vk *device_vk = wined3d_device_vk(fence->device);
    const struct wined3d_vk_info *vk_info = &device_vk->vk_info;
    struct wined3d_context *context;

    /* A submission without a command buffer has no fence of its own to wait for, so wait for all of them. */
    context = context_acquire(fence->device, NULL, 0);
    wined3d_context_vk_submit_command_buffer(wined3d_context_vk(context), 0, NULL, NULL, 0, NULL);
    VK_CALL(vkQueueWaitIdle(device_vk->graphics_queue.vk_queue));
    VK_CALL(vkDestroySemaphore(device_vk->vk_device, fence->vk_semaphore, NULL));
    context_release(context);
    free(fence);
}

/* Waits for the GPU, so every value waited for must have been signalled, or be about to. */
void CDECL wined3d_shared_fence_destroy(struct wined3d_shared_fence *fence)
{
    TRACE("fence %p.\n", fence);

    wined3d_mutex_lock();
    wined3d_cs_destroy_object(fence->device->cs, wined3d_shared_fence_destroy_object, fence);
    wined3d_mutex_unlock();
}

void wined3d_shared_fence_vk_wait(struct wined3d_shared_fence *fence, struct wined3d_context *context, uint64_t value)
{
    wined3d_context_vk_add_wait_semaphore(wined3d_context_vk(context),
            fence->vk_semaphore, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, value);
}

void wined3d_shared_fence_vk_signal(struct wined3d_shared_fence *fence, struct wined3d_context *context, uint64_t value)
{
    wined3d_context_vk_submit_timeline(wined3d_context_vk(context), fence->vk_semaphore, value);
}
