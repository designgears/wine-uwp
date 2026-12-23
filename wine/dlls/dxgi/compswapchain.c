/*
 * Composition swap chains (IDXGIFactory2::CreateSwapChainForComposition)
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

/* A composition swap chain has no window: the application renders into its buffers and
 * Present hands the result to the compositor, which samples it as a visual's content.
 * Here the buffers are ordinary D3D11 render-target textures and Present only bumps the
 * present count; the compositor (dcomp) reads buffer 0 through a staging copy when the
 * count changes.
 *
 * A D3D12 application creates one with its command queue. The buffers are then committed
 * resources, the back buffer index moves on with every Present as in any flip-model swap
 * chain, and Present records a copy of the buffer into a ring of readback buffers on that
 * queue. dcomp takes the finished frame from mapped memory (IID_wine_composition_frames). Only
 * the public D3D12 interfaces are used, so it does not matter whose d3d12.dll made the queue. */

#include "dxgi_private.h"
#include "d3d11.h"

WINE_DEFAULT_DEBUG_CHANNEL(dxgi);
WINE_DECLARE_DEBUG_CHANNEL(d3dperf);

/* Undocumented; XAML's SwapChainPanel::SetSwapChain queries it to tell a composition swap chain
 * from a window one (failure is its 0x88001b00 error) and only releases the result. */
/* Wine-private: an IUnknown whose fourth method is called after every Present (see comp_swapchain_present). */
static const GUID IID_wine_composition_present_notify = {0x3f6a1b2e, 0x7d44, 0x4c8a, {0x9b, 0x1e, 0x52, 0x0d, 0x6e, 0x33, 0x81, 0xa7}};
static const GUID IID_IDXGISwapChainComposition = {0xb02d7a1a, 0x05e0, 0x4a71, {0x8e, 0xf4, 0x5c, 0x5b, 0xbf, 0x47, 0x50, 0x86}};

/* Wine-private, D3D12 swap chains only: slot 3 locks the newest presented frame for reading, waiting for the GPU to
 * finish it, slot 4 gives it back. The same declaration is in dcomp/composition.c. */
static const GUID IID_wine_composition_frames = {0x7c1f0a55, 0x2b9e, 0x4d0b, {0xa6, 0x53, 0x8e, 0x14, 0xd7, 0x90, 0x3c, 0x62}};
struct wine_composition_frame
{
    const void *bits;
    UINT pitch, width, height;
    DXGI_FORMAT format;
    UINT count;     /* the present count it belongs to */
    UINT slot;
};
struct wine_composition_frames_vtbl
{
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *iface, REFIID riid, void **object);
    ULONG (STDMETHODCALLTYPE *AddRef)(void *iface);
    ULONG (STDMETHODCALLTYPE *Release)(void *iface);
    HRESULT (STDMETHODCALLTYPE *LockFrame)(void *iface, struct wine_composition_frame *frame);
    void (STDMETHODCALLTYPE *UnlockFrame)(void *iface, UINT slot);
};

/* One presented D3D12 frame: the commands that copy it and the memory it lands in. One slot holds the newest frame,
 * one may be with the reader, one is being filled; the fourth is for a second reader. */
#define COMP_FRAME_SLOTS 4
struct comp_frame_slot
{
    ID3D12CommandAllocator *allocator;
    ID3D12GraphicsCommandList *list;
    ID3D12Resource *readback;
    void *bits;
    UINT64 fence_value;
    UINT count;
    unsigned int readers;
};

struct comp_swapchain
{
    IDXGISwapChain4 IDXGISwapChain4_iface;
    LONG refcount;
    struct wined3d_private_store private_store;
    IUnknown *device;
    ID3D11Device *d3d_device;   /* NULL for a D3D12 swap chain */
    IWineDXGIFactory *factory;

    /* D3D12: device is the ID3D12Device, and the frames are guarded by presented_lock */
    const struct wine_composition_frames_vtbl *frames_vtbl;
    ID3D12Device *d3d12_device;
    ID3D12CommandQueue *queue;
    ID3D12Resource *d3d12_buffers[DXGI_MAX_SWAP_CHAIN_BUFFERS];
    UINT back_buffer;
    struct comp_frame_slot slots[COMP_FRAME_SLOTS];
    int newest_slot;            /* -1 before the first Present */
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
    ID3D12Fence *fence;
    UINT64 fence_value;
    CONDITION_VARIABLE readers_done;

    DXGI_SWAP_CHAIN_DESC1 desc;
    ID3D11Texture2D *buffers[DXGI_MAX_SWAP_CHAIN_BUFFERS];
    /* What the compositor reads: Present copies buffer 0 into presented[count & 1], so a frame is
     * complete and stays intact while the app draws the next one into buffer 0. */
    ID3D11Texture2D *presented[2];
    SRWLOCK presented_lock;     /* dcomp's readback worker takes presented[] while the app may resize */
    LONG present_count;
    LONGLONG vblank_slot;       /* the refresh (see dxgi_vblank_period) of the last synced present */
    DXGI_MATRIX_3X2_F transform;
    DXGI_RGBA background;
    DXGI_MODE_ROTATION rotation;
    UINT source_width, source_height;
    UINT max_latency;
    HANDLE latency_event;
    DXGI_COLOR_SPACE_TYPE color_space;
};

static inline struct comp_swapchain *impl_from_IDXGISwapChain4(IDXGISwapChain4 *iface)
{
    return CONTAINING_RECORD(iface, struct comp_swapchain, IDXGISwapChain4_iface);
}

/* TRUE once the GPU has passed the value. */
static BOOL comp_swapchain_wait_fence(struct comp_swapchain *swapchain, UINT64 value)
{
    HANDLE event;
    BOOL done;

    if (ID3D12Fence_GetCompletedValue(swapchain->fence) >= value) return TRUE;
    if (!(event = CreateEventW(NULL, FALSE, FALSE, NULL))) return FALSE;
    done = SUCCEEDED(ID3D12Fence_SetEventOnCompletion(swapchain->fence, value, event))
            && WaitForSingleObject(event, 5000) == WAIT_OBJECT_0;
    if (!done) ERR("Frame %s did not finish.\n", wine_dbgstr_longlong(value));
    CloseHandle(event);
    return done;
}

static void comp_swapchain_release_d3d12_buffers(struct comp_swapchain *swapchain)
{
    unsigned int i;
    BOOL idle = TRUE;

    /* a D3D12 resource must outlive the commands that use it, and the copies are ours, not the application's */
    if (swapchain->fence_value) idle = comp_swapchain_wait_fence(swapchain, swapchain->fence_value);

    AcquireSRWLockExclusive(&swapchain->presented_lock);
    swapchain->newest_slot = -1;
    for (i = 0; i < COMP_FRAME_SLOTS; i++)
    {
        struct comp_frame_slot *slot = &swapchain->slots[i];

        while (slot->readers) SleepConditionVariableSRW(&swapchain->readers_done, &swapchain->presented_lock, INFINITE, 0);
        if (idle)
        {
            if (slot->list) ID3D12GraphicsCommandList_Release(slot->list);
            if (slot->allocator) ID3D12CommandAllocator_Release(slot->allocator);
            if (slot->readback) ID3D12Resource_Release(slot->readback);
        }
        memset(slot, 0, sizeof(*slot));
    }
    ReleaseSRWLockExclusive(&swapchain->presented_lock);

    for (i = 0; i < ARRAY_SIZE(swapchain->d3d12_buffers); i++)
    {
        if (swapchain->d3d12_buffers[i] && idle) ID3D12Resource_Release(swapchain->d3d12_buffers[i]);
        swapchain->d3d12_buffers[i] = NULL;
    }
    swapchain->back_buffer = 0;
}

static HRESULT comp_swapchain_create_d3d12_buffers(struct comp_swapchain *swapchain)
{
    ID3D12Device *device = swapchain->d3d12_device;
    D3D12_HEAP_PROPERTIES heap = {0};
    D3D12_RESOURCE_DESC desc = {0};
    UINT64 size;
    unsigned int i;
    HRESULT hr;

    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = swapchain->desc.Width;
    desc.Height = swapchain->desc.Height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = swapchain->desc.Format;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (swapchain->desc.BufferUsage & DXGI_USAGE_UNORDERED_ACCESS) desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    for (i = 0; i < swapchain->desc.BufferCount; i++)
    {
        if (FAILED(hr = ID3D12Device_CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_PRESENT, NULL, &IID_ID3D12Resource, (void **)&swapchain->d3d12_buffers[i])))
        {
            WARN("Failed to create buffer %u, hr %#lx.\n", i, hr);
            goto fail;
        }
    }

    ID3D12Device_GetCopyableFootprints(device, &desc, 0, 1, 0, &swapchain->footprint, NULL, NULL, &size);
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    for (i = 0; i < COMP_FRAME_SLOTS; i++)
    {
        struct comp_frame_slot *slot = &swapchain->slots[i];

        if (FAILED(hr = ID3D12Device_CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
                        D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&slot->readback))
                || FAILED(hr = ID3D12Resource_Map(slot->readback, 0, NULL, &slot->bits))
                || FAILED(hr = ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                        &IID_ID3D12CommandAllocator, (void **)&slot->allocator))
                || FAILED(hr = ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot->allocator,
                        NULL, &IID_ID3D12GraphicsCommandList, (void **)&slot->list)))
        {
            WARN("Failed to create frame slot %u, hr %#lx.\n", i, hr);
            goto fail;
        }
        ID3D12GraphicsCommandList_Close(slot->list);
    }
    return S_OK;

fail:
    comp_swapchain_release_d3d12_buffers(swapchain);
    return hr;
}

static void comp_swapchain_barrier(ID3D12GraphicsCommandList *list, ID3D12Resource *resource,
        D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier = {0};

    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
}

/* Queue the copy of the back buffer behind the application's own commands, and move on to the next buffer. */
static HRESULT comp_swapchain_snapshot_d3d12(struct comp_swapchain *swapchain)
{
    ID3D12Resource *buffer = swapchain->d3d12_buffers[swapchain->back_buffer];
    D3D12_TEXTURE_COPY_LOCATION src = {0}, dst = {0};
    struct comp_frame_slot *slot = NULL;
    ID3D12CommandList *list;
    unsigned int i;
    HRESULT hr;

    if (!buffer) return DXGI_ERROR_INVALID_CALL;

    /* only Present fills slots, so one found free here stays free: readers take the newest one only */
    AcquireSRWLockShared(&swapchain->presented_lock);
    for (i = 0; i < COMP_FRAME_SLOTS; i++)
    {
        if ((int)i == swapchain->newest_slot || swapchain->slots[i].readers) continue;
        if (!slot || swapchain->slots[i].fence_value < slot->fence_value) slot = &swapchain->slots[i];
    }
    ReleaseSRWLockShared(&swapchain->presented_lock);

    if (slot && comp_swapchain_wait_fence(swapchain, slot->fence_value))
    {
        if (FAILED(hr = ID3D12CommandAllocator_Reset(slot->allocator))
                || FAILED(hr = ID3D12GraphicsCommandList_Reset(slot->list, slot->allocator, NULL)))
        {
            WARN("Failed to reset the copy commands, hr %#lx.\n", hr);
            return hr;
        }
        src.pResource = buffer;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.pResource = slot->readback;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = swapchain->footprint;
        comp_swapchain_barrier(slot->list, buffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        ID3D12GraphicsCommandList_CopyTextureRegion(slot->list, &dst, 0, 0, 0, &src, NULL);
        comp_swapchain_barrier(slot->list, buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        if (FAILED(hr = ID3D12GraphicsCommandList_Close(slot->list)))
        {
            WARN("Failed to record the copy, hr %#lx.\n", hr);
            return hr;
        }
        list = (ID3D12CommandList *)slot->list;
        ID3D12CommandQueue_ExecuteCommandLists(swapchain->queue, 1, &list);
        if (FAILED(hr = ID3D12CommandQueue_Signal(swapchain->queue, swapchain->fence, swapchain->fence_value + 1)))
        {
            WARN("Failed to signal the frame, hr %#lx.\n", hr);
            return hr;
        }
        AcquireSRWLockExclusive(&swapchain->presented_lock);
        slot->fence_value = ++swapchain->fence_value;
        slot->count = swapchain->present_count + 1;
        swapchain->newest_slot = slot - swapchain->slots;
        ReleaseSRWLockExclusive(&swapchain->presented_lock);
    }
    swapchain->back_buffer = (swapchain->back_buffer + 1) % swapchain->desc.BufferCount;
    return S_OK;
}

static void comp_swapchain_release_buffers(struct comp_swapchain *swapchain)
{
    unsigned int i;

    if (swapchain->d3d12_device)
    {
        comp_swapchain_release_d3d12_buffers(swapchain);
        return;
    }

    for (i = 0; i < ARRAY_SIZE(swapchain->buffers); i++)
    {
        if (swapchain->buffers[i]) ID3D11Texture2D_Release(swapchain->buffers[i]);
        swapchain->buffers[i] = NULL;
    }
    AcquireSRWLockExclusive(&swapchain->presented_lock);
    for (i = 0; i < ARRAY_SIZE(swapchain->presented); i++)
    {
        if (swapchain->presented[i]) ID3D11Texture2D_Release(swapchain->presented[i]);
        swapchain->presented[i] = NULL;
    }
    ReleaseSRWLockExclusive(&swapchain->presented_lock);
}

static HRESULT comp_swapchain_create_buffers(struct comp_swapchain *swapchain)
{
    D3D11_TEXTURE2D_DESC desc = {0};
    unsigned int i;
    HRESULT hr;

    if (swapchain->d3d12_device) return comp_swapchain_create_d3d12_buffers(swapchain);

    desc.Width = swapchain->desc.Width;
    desc.Height = swapchain->desc.Height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = swapchain->desc.Format;
    desc.SampleDesc = swapchain->desc.SampleDesc;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (swapchain->desc.BufferUsage & DXGI_USAGE_SHADER_INPUT) desc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    if (swapchain->desc.BufferUsage & DXGI_USAGE_UNORDERED_ACCESS) desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;

    for (i = 0; i < swapchain->desc.BufferCount; i++)
    {
        if (FAILED(hr = ID3D11Device_CreateTexture2D(swapchain->d3d_device, &desc, NULL, &swapchain->buffers[i])))
        {
            WARN("Failed to create buffer %u, hr %#lx.\n", i, hr);
            comp_swapchain_release_buffers(swapchain);
            return hr;
        }
    }
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    for (i = 0; i < ARRAY_SIZE(swapchain->presented); i++)
    {
        ID3D11Texture2D *texture;

        hr = ID3D11Device_CreateTexture2D(swapchain->d3d_device, &desc, NULL, &texture);
        AcquireSRWLockExclusive(&swapchain->presented_lock);
        swapchain->presented[i] = SUCCEEDED(hr) ? texture : NULL;
        ReleaseSRWLockExclusive(&swapchain->presented_lock);
        if (FAILED(hr))
        {
            WARN("Failed to create presented copy %u, hr %#lx.\n", i, hr);
            comp_swapchain_release_buffers(swapchain);
            return hr;
        }
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_QueryInterface(IDXGISwapChain4 *iface, REFIID riid, void **object)
{
    TRACE("iface %p, riid %s, object %p.\n", iface, debugstr_guid(riid), object);

    if (IsEqualGUID(riid, &IID_IUnknown)
            || IsEqualGUID(riid, &IID_IDXGIObject)
            || IsEqualGUID(riid, &IID_IDXGIDeviceSubObject)
            || IsEqualGUID(riid, &IID_IDXGISwapChain)
            || IsEqualGUID(riid, &IID_IDXGISwapChain1)
            || IsEqualGUID(riid, &IID_IDXGISwapChain2)
            || IsEqualGUID(riid, &IID_IDXGISwapChain3)
            || IsEqualGUID(riid, &IID_IDXGISwapChain4)
            || IsEqualGUID(riid, &IID_IDXGISwapChainComposition))
    {
        IUnknown_AddRef(iface);
        *object = iface;
        return S_OK;
    }
    if (IsEqualGUID(riid, &IID_wine_composition_frames) && impl_from_IDXGISwapChain4(iface)->d3d12_device)
    {
        IUnknown_AddRef(iface);
        *object = &impl_from_IDXGISwapChain4(iface)->frames_vtbl;
        return S_OK;
    }

    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(riid));
    *object = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE comp_swapchain_AddRef(IDXGISwapChain4 *iface)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);
    ULONG refcount = InterlockedIncrement(&swapchain->refcount);

    TRACE("%p increasing refcount to %lu.\n", swapchain, refcount);
    return refcount;
}

static ULONG STDMETHODCALLTYPE comp_swapchain_Release(IDXGISwapChain4 *iface)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);
    ULONG refcount = InterlockedDecrement(&swapchain->refcount);

    TRACE("%p decreasing refcount to %lu.\n", swapchain, refcount);

    if (!refcount)
    {
        comp_swapchain_release_buffers(swapchain);
        if (swapchain->latency_event) CloseHandle(swapchain->latency_event);
        wined3d_private_store_cleanup(&swapchain->private_store);
        if (swapchain->d3d_device) ID3D11Device_Release(swapchain->d3d_device);
        if (swapchain->fence) ID3D12Fence_Release(swapchain->fence);
        if (swapchain->queue) ID3D12CommandQueue_Release(swapchain->queue);
        if (swapchain->d3d12_device) ID3D12Device_Release(swapchain->d3d12_device);
        IUnknown_Release(swapchain->device);
        IWineDXGIFactory_Release(swapchain->factory);
        free(swapchain);
    }
    return refcount;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_SetPrivateData(IDXGISwapChain4 *iface,
        REFGUID guid, UINT data_size, const void *data)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, guid %s, data_size %u, data %p.\n", iface, debugstr_guid(guid), data_size, data);
    return dxgi_set_private_data(&swapchain->private_store, guid, data_size, data);
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_SetPrivateDataInterface(IDXGISwapChain4 *iface,
        REFGUID guid, const IUnknown *object)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, guid %s, object %p.\n", iface, debugstr_guid(guid), object);
    return dxgi_set_private_data_interface(&swapchain->private_store, guid, object);
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetPrivateData(IDXGISwapChain4 *iface,
        REFGUID guid, UINT *data_size, void *data)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, guid %s, data_size %p, data %p.\n", iface, debugstr_guid(guid), data_size, data);
    return dxgi_get_private_data(&swapchain->private_store, guid, data_size, data);
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetParent(IDXGISwapChain4 *iface, REFIID riid, void **parent)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, riid %s, parent %p.\n", iface, debugstr_guid(riid), parent);
    return IWineDXGIFactory_QueryInterface(swapchain->factory, riid, parent);
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetDevice(IDXGISwapChain4 *iface, REFIID riid, void **device)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, riid %s, device %p.\n", iface, debugstr_guid(riid), device);
    return IUnknown_QueryInterface(swapchain->device, riid, device);
}

static struct comp_swapchain *impl_from_frames(void *iface)
{
    return CONTAINING_RECORD(iface, struct comp_swapchain, frames_vtbl);
}

static HRESULT STDMETHODCALLTYPE comp_frames_QueryInterface(void *iface, REFIID riid, void **object)
{
    return comp_swapchain_QueryInterface(&impl_from_frames(iface)->IDXGISwapChain4_iface, riid, object);
}

static ULONG STDMETHODCALLTYPE comp_frames_AddRef(void *iface)
{
    return comp_swapchain_AddRef(&impl_from_frames(iface)->IDXGISwapChain4_iface);
}

static ULONG STDMETHODCALLTYPE comp_frames_Release(void *iface)
{
    return comp_swapchain_Release(&impl_from_frames(iface)->IDXGISwapChain4_iface);
}

static void STDMETHODCALLTYPE comp_frames_UnlockFrame(void *iface, UINT slot)
{
    struct comp_swapchain *swapchain = impl_from_frames(iface);

    AcquireSRWLockExclusive(&swapchain->presented_lock);
    swapchain->slots[slot].readers--;
    ReleaseSRWLockExclusive(&swapchain->presented_lock);
    WakeAllConditionVariable(&swapchain->readers_done);
}

static HRESULT STDMETHODCALLTYPE comp_frames_LockFrame(void *iface, struct wine_composition_frame *frame)
{
    struct comp_swapchain *swapchain = impl_from_frames(iface);
    struct comp_frame_slot *slot;
    UINT64 fence_value;

    AcquireSRWLockExclusive(&swapchain->presented_lock);
    if (swapchain->newest_slot < 0)
    {
        ReleaseSRWLockExclusive(&swapchain->presented_lock);
        return DXGI_ERROR_NOT_FOUND;
    }
    slot = &swapchain->slots[swapchain->newest_slot];
    slot->readers++;
    fence_value = slot->fence_value;
    frame->bits = slot->bits;
    frame->pitch = swapchain->footprint.Footprint.RowPitch;
    frame->width = swapchain->footprint.Footprint.Width;
    frame->height = swapchain->footprint.Footprint.Height;
    frame->format = swapchain->desc.Format;
    frame->count = slot->count;
    frame->slot = swapchain->newest_slot;
    ReleaseSRWLockExclusive(&swapchain->presented_lock);

    if (!comp_swapchain_wait_fence(swapchain, fence_value))
    {
        comp_frames_UnlockFrame(iface, frame->slot);
        return DXGI_ERROR_WAS_STILL_DRAWING;
    }
    return S_OK;
}

static const struct wine_composition_frames_vtbl comp_frames_vtbl =
{
    comp_frames_QueryInterface,
    comp_frames_AddRef,
    comp_frames_Release,
    comp_frames_LockFrame,
    comp_frames_UnlockFrame,
};

/* One vblank grid for the process: refresh k happens at QPC time k * period. IDXGIOutput::WaitForVBlank and
 * synced presents both keep to it; they used to keep separate clocks (a plain 16 ms sleep, and a schedule
 * started at the first present), and Shapr3D's render loop, which waits for the vblank and then presents
 * with sync interval 1, paid for two refreshes a frame. */
LONGLONG dxgi_vblank_period(void)
{
    static LONGLONG period_ticks;
    LARGE_INTEGER freq;

    if (!period_ticks)
    {
        DEVMODEW mode = { .dmSize = sizeof(mode) };
        DWORD hz = 60;
        if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1
                && mode.dmDisplayFrequency < 1000)
            hz = mode.dmDisplayFrequency;
        /* WINE_UWP_TEST_HZ: pace as a display of that rate would (Xvfb reports 60; the user's runs at 175) */
        if (getenv("WINE_UWP_TEST_HZ") && atoi(getenv("WINE_UWP_TEST_HZ")) > 1)
            hz = atoi(getenv("WINE_UWP_TEST_HZ"));
        QueryPerformanceFrequency(&freq);
        period_ticks = freq.QuadPart / hz;
        TRACE("vblank grid at %lu Hz.\n", hz);
    }
    return period_ticks;
}

void dxgi_wait_until(LONGLONG target)
{
    LARGE_INTEGER now, freq;

    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    if (target <= now.QuadPart) return;
    if ((target - now.QuadPart) * 1000 / freq.QuadPart > 1)
        Sleep((target - now.QuadPart) * 1000 / freq.QuadPart - 1);
    while (QueryPerformanceCounter(&now), now.QuadPart < target) Sleep(0);
}

/* A synced present shows at most one frame per refresh, as the compositor's does on Windows: with no wait
 * the Shapr3D engine presented 3,700 frames a second with sync interval 1, all of them wasted work, and the
 * compositor read back and painted 560 of them. It blocks only when this refresh already has a frame (a
 * flip-model present blocks only on a full queue), so a loop that waited for the vblank itself runs at the
 * refresh rate. */
static void comp_swapchain_wait_vblank(struct comp_swapchain *swapchain, UINT sync_interval)
{
    LONGLONG period = dxgi_vblank_period();
    LARGE_INTEGER now;
    LONGLONG slot;

    QueryPerformanceCounter(&now);
    slot = now.QuadPart / period;
    if (swapchain->vblank_slot && slot < swapchain->vblank_slot + sync_interval)
    {
        slot = swapchain->vblank_slot + sync_interval;
        dxgi_wait_until(slot * period);
    }
    swapchain->vblank_slot = slot;
}

static HRESULT comp_swapchain_present(struct comp_swapchain *swapchain, UINT sync_interval, UINT flags)
{
    if (sync_interval > 4)
    {
        WARN("Invalid sync interval %u.\n", sync_interval);
        return DXGI_ERROR_INVALID_CALL;
    }
    LARGE_INTEGER t0, t1, t2, t3;
    static LARGE_INTEGER last_present;

    if (flags & DXGI_PRESENT_TEST) return S_OK;
    QueryPerformanceCounter(&t0);
    if (sync_interval) comp_swapchain_wait_vblank(swapchain, sync_interval);
    QueryPerformanceCounter(&t1);

    /* Snapshot the frame for the compositor, in order on the app's own context, and make sure
     * it is finished before the compositor copies it. The compositor reads buffer 0 on its own
     * thread some time later; reading it directly showed frames the app was halfway through
     * drawing (Solitaire's backdrop without its cards). */
    if (swapchain->d3d12_device)
    {
        HRESULT hr = comp_swapchain_snapshot_d3d12(swapchain);
        if (FAILED(hr)) return hr;
    }
    else
    {
        ID3D11DeviceContext *context;
        ID3D11Texture2D *dst = swapchain->presented[(swapchain->present_count + 1) & 1];
        ID3D11Device_GetImmediateContext(swapchain->d3d_device, &context);
        if (dst && swapchain->buffers[0])
        {
            if (swapchain->desc.SampleDesc.Count > 1)
                ID3D11DeviceContext_ResolveSubresource(context, (ID3D11Resource *)dst, 0,
                        (ID3D11Resource *)swapchain->buffers[0], 0, swapchain->desc.Format);
            else
                ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)dst, (ID3D11Resource *)swapchain->buffers[0]);
        }
        ID3D11DeviceContext_Flush(context);
        ID3D11DeviceContext_Release(context);
    }
    QueryPerformanceCounter(&t2);
    InterlockedIncrement(&swapchain->present_count);
    if (swapchain->latency_event) SetEvent(swapchain->latency_event);
    /* The compositor registers a notifier as private data so it can pick the frame up right away instead
     * of polling the present count (dcomp polled at 33 ms and showed half the frames of a graph drag). */
    {
        IUnknown *notify = NULL;
        UINT size = sizeof(notify);
        if (SUCCEEDED(dxgi_get_private_data(&swapchain->private_store, &IID_wine_composition_present_notify, &size, &notify))
                && size == sizeof(notify) && notify)
        {
            void (STDMETHODCALLTYPE *presented)(IUnknown *) = ((void (STDMETHODCALLTYPE **)(IUnknown *))notify->lpVtbl)[3];
            presented(notify);
            IUnknown_Release(notify);
        }
    }
    QueryPerformanceCounter(&t3);
    if (TRACE_ON(d3dperf))
    {
        LARGE_INTEGER freq;
        double gap, total;
        QueryPerformanceFrequency(&freq);
        gap = last_present.QuadPart ? (t0.QuadPart - last_present.QuadPart) * 1000.0 / freq.QuadPart : 0.0;
        total = (t3.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart;
        /* every present: the time outside is the app's, the time inside ours */
        TRACE_(d3dperf)("present after %.1f ms outside; inside %.1f ms (vblank %.1f, copy %.1f, notify %.1f).\n",
                gap, total, (t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart,
                (t2.QuadPart - t1.QuadPart) * 1000.0 / freq.QuadPart, (t3.QuadPart - t2.QuadPart) * 1000.0 / freq.QuadPart);
    }
    last_present = t3;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_Present(IDXGISwapChain4 *iface, UINT sync_interval, UINT flags)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, sync_interval %u, flags %#x.\n", iface, sync_interval, flags);
    return comp_swapchain_present(swapchain, sync_interval, flags);
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetBuffer(IDXGISwapChain4 *iface,
        UINT buffer_idx, REFIID riid, void **surface)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, buffer_idx %u, riid %s, surface %p.\n", iface, buffer_idx, debugstr_guid(riid), surface);

    if (swapchain->d3d12_device)
    {
        if (buffer_idx >= swapchain->desc.BufferCount || !swapchain->d3d12_buffers[buffer_idx])
        {
            WARN("Invalid buffer index %u.\n", buffer_idx);
            return DXGI_ERROR_INVALID_CALL;
        }
        return ID3D12Resource_QueryInterface(swapchain->d3d12_buffers[buffer_idx], riid, surface);
    }

    /* Wine-private, for dcomp: 0x80000000 | present count asks for the snapshot of that frame. */
    if (buffer_idx & 0x80000000)
    {
        ID3D11Texture2D *texture;
        HRESULT hr;

        AcquireSRWLockShared(&swapchain->presented_lock);
        if ((texture = swapchain->presented[buffer_idx & 1]))
            hr = ID3D11Texture2D_QueryInterface(texture, riid, surface);
        else
            hr = DXGI_ERROR_INVALID_CALL;
        ReleaseSRWLockShared(&swapchain->presented_lock);
        return hr;
    }
    if (buffer_idx >= swapchain->desc.BufferCount || !swapchain->buffers[buffer_idx])
    {
        WARN("Invalid buffer index %u.\n", buffer_idx);
        return DXGI_ERROR_INVALID_CALL;
    }
    return ID3D11Texture2D_QueryInterface(swapchain->buffers[buffer_idx], riid, surface);
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_SetFullscreenState(IDXGISwapChain4 *iface,
        BOOL fullscreen, IDXGIOutput *target)
{
    TRACE("iface %p, fullscreen %#x, target %p.\n", iface, fullscreen, target);
    return fullscreen ? DXGI_ERROR_INVALID_CALL : S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetFullscreenState(IDXGISwapChain4 *iface,
        BOOL *fullscreen, IDXGIOutput **target)
{
    TRACE("iface %p, fullscreen %p, target %p.\n", iface, fullscreen, target);
    if (fullscreen) *fullscreen = FALSE;
    if (target) *target = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetDesc(IDXGISwapChain4 *iface, DXGI_SWAP_CHAIN_DESC *desc)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, desc %p.\n", iface, desc);
    if (!desc) return E_INVALIDARG;

    memset(desc, 0, sizeof(*desc));
    desc->BufferDesc.Width = swapchain->desc.Width;
    desc->BufferDesc.Height = swapchain->desc.Height;
    desc->BufferDesc.Format = swapchain->desc.Format;
    desc->SampleDesc = swapchain->desc.SampleDesc;
    desc->BufferUsage = swapchain->desc.BufferUsage;
    desc->BufferCount = swapchain->desc.BufferCount;
    desc->OutputWindow = NULL;
    desc->Windowed = TRUE;
    desc->SwapEffect = swapchain->desc.SwapEffect;
    desc->Flags = swapchain->desc.Flags;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_ResizeBuffers(IDXGISwapChain4 *iface,
        UINT buffer_count, UINT width, UINT height, DXGI_FORMAT format, UINT flags)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);
    DXGI_SWAP_CHAIN_DESC1 old = swapchain->desc;
    HRESULT hr;

    TRACE("iface %p, buffer_count %u, width %u, height %u, format %s, flags %#x.\n",
            iface, buffer_count, width, height, debug_dxgi_format(format), flags);

    if (buffer_count) swapchain->desc.BufferCount = buffer_count;
    if (width) swapchain->desc.Width = width;
    if (height) swapchain->desc.Height = height;
    if (format != DXGI_FORMAT_UNKNOWN) swapchain->desc.Format = format;
    swapchain->desc.Flags = flags;
    if (!dxgi_validate_swapchain_desc(&swapchain->desc))
    {
        swapchain->desc = old;
        return DXGI_ERROR_INVALID_CALL;
    }

    comp_swapchain_release_buffers(swapchain);
    if (FAILED(hr = comp_swapchain_create_buffers(swapchain)))
    {
        swapchain->desc = old;
        comp_swapchain_create_buffers(swapchain);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_ResizeTarget(IDXGISwapChain4 *iface,
        const DXGI_MODE_DESC *target_mode_desc)
{
    TRACE("iface %p, target_mode_desc %p.\n", iface, target_mode_desc);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetContainingOutput(IDXGISwapChain4 *iface, IDXGIOutput **output)
{
    TRACE("iface %p, output %p.\n", iface, output);
    *output = NULL;
    return DXGI_ERROR_UNSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetFrameStatistics(IDXGISwapChain4 *iface, DXGI_FRAME_STATISTICS *stats)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, stats %p.\n", iface, stats);
    memset(stats, 0, sizeof(*stats));
    stats->PresentCount = swapchain->present_count;
    stats->PresentRefreshCount = swapchain->present_count;
    stats->SyncRefreshCount = swapchain->present_count;
    QueryPerformanceCounter(&stats->SyncQPCTime);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetLastPresentCount(IDXGISwapChain4 *iface, UINT *last_present_count)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, last_present_count %p.\n", iface, last_present_count);
    *last_present_count = swapchain->present_count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetDesc1(IDXGISwapChain4 *iface, DXGI_SWAP_CHAIN_DESC1 *desc)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, desc %p.\n", iface, desc);
    if (!desc) return E_INVALIDARG;
    *desc = swapchain->desc;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetFullscreenDesc(IDXGISwapChain4 *iface,
        DXGI_SWAP_CHAIN_FULLSCREEN_DESC *desc)
{
    TRACE("iface %p, desc %p.\n", iface, desc);
    if (!desc) return E_INVALIDARG;
    memset(desc, 0, sizeof(*desc));
    desc->Windowed = TRUE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetHwnd(IDXGISwapChain4 *iface, HWND *hwnd)
{
    TRACE("iface %p, hwnd %p.\n", iface, hwnd);
    *hwnd = NULL;
    return DXGI_ERROR_INVALID_CALL;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetCoreWindow(IDXGISwapChain4 *iface, REFIID iid, void **core_window)
{
    TRACE("iface %p, iid %s, core_window %p.\n", iface, debugstr_guid(iid), core_window);
    if (core_window) *core_window = NULL;
    return DXGI_ERROR_INVALID_CALL;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_Present1(IDXGISwapChain4 *iface,
        UINT sync_interval, UINT flags, const DXGI_PRESENT_PARAMETERS *present_parameters)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, sync_interval %u, flags %#x, present_parameters %p.\n",
            iface, sync_interval, flags, present_parameters);
    return comp_swapchain_present(swapchain, sync_interval, flags);
}

static BOOL STDMETHODCALLTYPE comp_swapchain_IsTemporaryMonoSupported(IDXGISwapChain4 *iface)
{
    TRACE("iface %p.\n", iface);
    return FALSE;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetRestrictToOutput(IDXGISwapChain4 *iface, IDXGIOutput **output)
{
    TRACE("iface %p, output %p.\n", iface, output);
    *output = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_SetBackgroundColor(IDXGISwapChain4 *iface, const DXGI_RGBA *color)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, color %p.\n", iface, color);
    if (!color) return E_INVALIDARG;
    swapchain->background = *color;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetBackgroundColor(IDXGISwapChain4 *iface, DXGI_RGBA *color)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, color %p.\n", iface, color);
    if (!color) return E_INVALIDARG;
    *color = swapchain->background;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_SetRotation(IDXGISwapChain4 *iface, DXGI_MODE_ROTATION rotation)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, rotation %#x.\n", iface, rotation);
    swapchain->rotation = rotation;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetRotation(IDXGISwapChain4 *iface, DXGI_MODE_ROTATION *rotation)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, rotation %p.\n", iface, rotation);
    *rotation = swapchain->rotation;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_SetSourceSize(IDXGISwapChain4 *iface, UINT width, UINT height)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, width %u, height %u.\n", iface, width, height);
    if (!width || !height || width > swapchain->desc.Width || height > swapchain->desc.Height)
        return DXGI_ERROR_INVALID_CALL;
    swapchain->source_width = width;
    swapchain->source_height = height;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetSourceSize(IDXGISwapChain4 *iface, UINT *width, UINT *height)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, width %p, height %p.\n", iface, width, height);
    *width = swapchain->source_width ? swapchain->source_width : swapchain->desc.Width;
    *height = swapchain->source_height ? swapchain->source_height : swapchain->desc.Height;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_SetMaximumFrameLatency(IDXGISwapChain4 *iface, UINT max_latency)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, max_latency %u.\n", iface, max_latency);
    if (!(swapchain->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT))
        return DXGI_ERROR_INVALID_CALL;
    swapchain->max_latency = max_latency;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetMaximumFrameLatency(IDXGISwapChain4 *iface, UINT *max_latency)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, max_latency %p.\n", iface, max_latency);
    if (!(swapchain->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT))
        return DXGI_ERROR_INVALID_CALL;
    *max_latency = swapchain->max_latency;
    return S_OK;
}

static HANDLE STDMETHODCALLTYPE comp_swapchain_GetFrameLatencyWaitableObject(IDXGISwapChain4 *iface)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);
    HANDLE handle;

    TRACE("iface %p.\n", iface);
    if (!swapchain->latency_event) return NULL;
    if (!DuplicateHandle(GetCurrentProcess(), swapchain->latency_event, GetCurrentProcess(), &handle,
            0, FALSE, DUPLICATE_SAME_ACCESS))
        return NULL;
    return handle;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_SetMatrixTransform(IDXGISwapChain4 *iface,
        const DXGI_MATRIX_3X2_F *matrix)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, matrix %p.\n", iface, matrix);
    if (!matrix) return E_INVALIDARG;
    swapchain->transform = *matrix;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_GetMatrixTransform(IDXGISwapChain4 *iface,
        DXGI_MATRIX_3X2_F *matrix)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, matrix %p.\n", iface, matrix);
    if (!matrix) return E_INVALIDARG;
    *matrix = swapchain->transform;
    return S_OK;
}

static UINT STDMETHODCALLTYPE comp_swapchain_GetCurrentBackBufferIndex(IDXGISwapChain4 *iface)
{
    TRACE("iface %p.\n", iface);
    return impl_from_IDXGISwapChain4(iface)->back_buffer;   /* always 0 for D3D11 */
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_CheckColorSpaceSupport(IDXGISwapChain4 *iface,
        DXGI_COLOR_SPACE_TYPE colour_space, UINT *colour_space_support)
{
    TRACE("iface %p, colour_space %#x, colour_space_support %p.\n", iface, colour_space, colour_space_support);
    if (!colour_space_support) return E_INVALIDARG;
    *colour_space_support = colour_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
            ? DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT : 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_SetColorSpace1(IDXGISwapChain4 *iface, DXGI_COLOR_SPACE_TYPE colour_space)
{
    struct comp_swapchain *swapchain = impl_from_IDXGISwapChain4(iface);

    TRACE("iface %p, colour_space %#x.\n", iface, colour_space);
    if (colour_space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) return E_INVALIDARG;
    swapchain->color_space = colour_space;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_ResizeBuffers1(IDXGISwapChain4 *iface,
        UINT buffer_count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
        const UINT *node_mask, IUnknown * const *present_queue)
{
    TRACE("iface %p, buffer_count %u, width %u, height %u, format %s, flags %#x, node_mask %p, present_queue %p.\n",
            iface, buffer_count, width, height, debug_dxgi_format(format), flags, node_mask, present_queue);
    return comp_swapchain_ResizeBuffers(iface, buffer_count, width, height, format, flags);
}

static HRESULT STDMETHODCALLTYPE comp_swapchain_SetHDRMetaData(IDXGISwapChain4 *iface,
        DXGI_HDR_METADATA_TYPE type, UINT size, void *metadata)
{
    TRACE("iface %p, type %#x, size %u, metadata %p.\n", iface, type, size, metadata);
    return type == DXGI_HDR_METADATA_TYPE_NONE ? S_OK : E_NOTIMPL;
}

static const struct IDXGISwapChain4Vtbl comp_swapchain_vtbl =
{
    comp_swapchain_QueryInterface,
    comp_swapchain_AddRef,
    comp_swapchain_Release,
    comp_swapchain_SetPrivateData,
    comp_swapchain_SetPrivateDataInterface,
    comp_swapchain_GetPrivateData,
    comp_swapchain_GetParent,
    comp_swapchain_GetDevice,
    comp_swapchain_Present,
    comp_swapchain_GetBuffer,
    comp_swapchain_SetFullscreenState,
    comp_swapchain_GetFullscreenState,
    comp_swapchain_GetDesc,
    comp_swapchain_ResizeBuffers,
    comp_swapchain_ResizeTarget,
    comp_swapchain_GetContainingOutput,
    comp_swapchain_GetFrameStatistics,
    comp_swapchain_GetLastPresentCount,
    comp_swapchain_GetDesc1,
    comp_swapchain_GetFullscreenDesc,
    comp_swapchain_GetHwnd,
    comp_swapchain_GetCoreWindow,
    comp_swapchain_Present1,
    comp_swapchain_IsTemporaryMonoSupported,
    comp_swapchain_GetRestrictToOutput,
    comp_swapchain_SetBackgroundColor,
    comp_swapchain_GetBackgroundColor,
    comp_swapchain_SetRotation,
    comp_swapchain_GetRotation,
    comp_swapchain_SetSourceSize,
    comp_swapchain_GetSourceSize,
    comp_swapchain_SetMaximumFrameLatency,
    comp_swapchain_GetMaximumFrameLatency,
    comp_swapchain_GetFrameLatencyWaitableObject,
    comp_swapchain_SetMatrixTransform,
    comp_swapchain_GetMatrixTransform,
    comp_swapchain_GetCurrentBackBufferIndex,
    comp_swapchain_CheckColorSpaceSupport,
    comp_swapchain_SetColorSpace1,
    comp_swapchain_ResizeBuffers1,
    comp_swapchain_SetHDRMetaData,
};

HRESULT comp_swapchain_create(IWineDXGIFactory *factory, IUnknown *device,
        const DXGI_SWAP_CHAIN_DESC1 *desc, IDXGISwapChain1 **swapchain)
{
    struct comp_swapchain *object;
    HRESULT hr;

    if (!device || !desc || !swapchain) return DXGI_ERROR_INVALID_CALL;
    if (desc->Stereo)
    {
        FIXME("Stereo swapchains are not supported.\n");
        return DXGI_ERROR_UNSUPPORTED;
    }
    if (!dxgi_validate_swapchain_desc(desc)) return DXGI_ERROR_INVALID_CALL;
    if (!desc->Width || !desc->Height)
    {
        WARN("Composition swap chains need an explicit size.\n");
        return DXGI_ERROR_INVALID_CALL;
    }

    if (!(object = calloc(1, sizeof(*object)))) return E_OUTOFMEMORY;
    object->IDXGISwapChain4_iface.lpVtbl = &comp_swapchain_vtbl;
    object->refcount = 1;
    object->desc = *desc;
    object->transform._11 = object->transform._22 = 1.0f;
    object->max_latency = 1;
    object->color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    wined3d_private_store_init(&object->private_store);

    object->newest_slot = -1;
    if (SUCCEEDED(IUnknown_QueryInterface(device, &IID_ID3D12CommandQueue, (void **)&object->queue)))
    {
        D3D12_COMMAND_QUEUE_DESC queue_desc = ID3D12CommandQueue_GetDesc(object->queue);

        if (queue_desc.Type != D3D12_COMMAND_LIST_TYPE_DIRECT || desc->SampleDesc.Count > 1) hr = DXGI_ERROR_INVALID_CALL;
        else if (SUCCEEDED(hr = ID3D12CommandQueue_GetDevice(object->queue, &IID_ID3D12Device, (void **)&object->d3d12_device))
                && FAILED(hr = ID3D12Device_CreateFence(object->d3d12_device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
                        (void **)&object->fence)))
            ID3D12Device_Release(object->d3d12_device);
        if (FAILED(hr))
        {
            WARN("Unusable command queue %p, hr %#lx.\n", device, hr);
            ID3D12CommandQueue_Release(object->queue);
            wined3d_private_store_cleanup(&object->private_store);
            free(object);
            return hr;
        }
        object->frames_vtbl = &comp_frames_vtbl;
        /* GetDevice answers with the device, not the queue the swap chain was created with */
        device = (IUnknown *)object->d3d12_device;
    }
    else if (FAILED(hr = IUnknown_QueryInterface(device, &IID_ID3D11Device, (void **)&object->d3d_device)))
    {
        FIXME("Neither a D3D11 device nor a D3D12 command queue, hr %#lx.\n", hr);
        wined3d_private_store_cleanup(&object->private_store);
        free(object);
        return hr;
    }
    object->device = device;
    IUnknown_AddRef(device);
    object->factory = factory;
    IWineDXGIFactory_AddRef(factory);
    if (desc->Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
        object->latency_event = CreateEventW(NULL, FALSE, TRUE, NULL);

    if (FAILED(hr = comp_swapchain_create_buffers(object)))
    {
        IDXGISwapChain4_Release(&object->IDXGISwapChain4_iface);
        return hr;
    }

    TRACE("Created composition swap chain %p, %s, %ux%u %s, %u buffers, usage %#x, alpha mode %#x, flags %#x.\n", object,
            object->d3d12_device ? "D3D12" : "D3D11", desc->Width, desc->Height, debug_dxgi_format(desc->Format),
            desc->BufferCount, desc->BufferUsage, desc->AlphaMode, desc->Flags);
    *swapchain = (IDXGISwapChain1 *)&object->IDXGISwapChain4_iface;
    return S_OK;
}
