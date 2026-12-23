/*
 * D3D11 on D3D12 (ID3D11On12Device)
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

/* On Windows this device translates D3D11 calls to the application's D3D12 device and queue. Here it is an ordinary
 * wined3d device on the same adapter, and a wrapped resource is a D3D11 texture or buffer of its own beside the D3D12 one:
 * AcquireWrappedResources brings the D3D12 contents over, ReleaseWrappedResources takes the D3D11 contents back,
 * on the application's queue and with the state transitions it asked for. Applications use it to let Direct2D draw
 * into D3D12 textures. Only the public D3D12 interfaces are used, so any d3d12.dll will do. */

#include "d3d11_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(d3d11);
WINE_DECLARE_DEBUG_CHANNEL(d3dperf);

struct d3d11on12
{
    ID3D12Device *device;
    ID3D12CommandQueue *queue;
    ID3D12Fence *fence;
    UINT64 fence_value;
    CRITICAL_SECTION cs;
};

/* Private data of the D3D11 side: the D3D12 resource it stands for and what a copy needs. */
static const GUID IID_on12_resource = {0x52f1c0be, 0x90c7, 0x4c57, {0x9d, 0x5b, 0x0f, 0x66, 0x1a, 0xe2, 0x47, 0xb8}};

struct on12_resource
{
    IUnknown IUnknown_iface;
    LONG refcount;

    ID3D12Resource *resource;
    D3D12_RESOURCE_STATES input_state, output_state;
    ID3D11Resource *staging;

    BOOL buffer;    /* one row of row_sizes[0] bytes, no footprint */
    unsigned int subresource_count;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT *footprints;
    UINT *row_counts;
    UINT64 *row_sizes;

    ID3D12Resource *upload, *readback;
    BYTE *upload_bits, *readback_bits;
    ID3D12CommandAllocator *allocator;
    ID3D12GraphicsCommandList *list;
    ID3D12Fence *fence;
    UINT64 fence_value;
};

static BOOL on12_wait(ID3D12Fence *fence, UINT64 value)
{
    HANDLE event;
    BOOL done;

    if (ID3D12Fence_GetCompletedValue(fence) >= value) return TRUE;
    if (!(event = CreateEventW(NULL, FALSE, FALSE, NULL))) return FALSE;
    done = SUCCEEDED(ID3D12Fence_SetEventOnCompletion(fence, value, event))
            && WaitForSingleObject(event, 5000) == WAIT_OBJECT_0;
    if (!done) ERR("The D3D12 queue did not get to %s.\n", wine_dbgstr_longlong(value));
    CloseHandle(event);
    return done;
}

static struct on12_resource *on12_resource_from_IUnknown(IUnknown *iface)
{
    return CONTAINING_RECORD(iface, struct on12_resource, IUnknown_iface);
}

static HRESULT STDMETHODCALLTYPE on12_resource_QueryInterface(IUnknown *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown))
    {
        IUnknown_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE on12_resource_AddRef(IUnknown *iface)
{
    return InterlockedIncrement(&on12_resource_from_IUnknown(iface)->refcount);
}

static ULONG STDMETHODCALLTYPE on12_resource_Release(IUnknown *iface)
{
    struct on12_resource *object = on12_resource_from_IUnknown(iface);
    ULONG refcount = InterlockedDecrement(&object->refcount);

    if (!refcount)
    {
        /* the last copy may still be on the queue */
        if (!object->fence_value || on12_wait(object->fence, object->fence_value))
        {
            if (object->list) ID3D12GraphicsCommandList_Release(object->list);
            if (object->allocator) ID3D12CommandAllocator_Release(object->allocator);
            if (object->upload) ID3D12Resource_Release(object->upload);
            if (object->readback) ID3D12Resource_Release(object->readback);
            ID3D12Resource_Release(object->resource);
        }
        if (object->staging) ID3D11Resource_Release(object->staging);
        ID3D12Fence_Release(object->fence);
        free(object->footprints);
        free(object->row_counts);
        free(object->row_sizes);
        free(object);
    }
    return refcount;
}

static const IUnknownVtbl on12_resource_vtbl =
{
    on12_resource_QueryInterface,
    on12_resource_AddRef,
    on12_resource_Release,
};

static struct on12_resource *on12_resource_from_d3d11(ID3D11Resource *resource)
{
    IUnknown *object = NULL;
    UINT size = sizeof(object);

    if (!resource || FAILED(ID3D11Resource_GetPrivateData(resource, &IID_on12_resource, &size, &object)) || !object)
        return NULL;
    return on12_resource_from_IUnknown(object);
}

static HRESULT on12_create_buffer(ID3D12Device *device, D3D12_HEAP_TYPE type, UINT64 size,
        ID3D12Resource **buffer, BYTE **bits)
{
    D3D12_HEAP_PROPERTIES heap = {0};
    D3D12_RESOURCE_DESC desc = {0};
    HRESULT hr;

    heap.Type = type;
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(hr = ID3D12Device_CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
            type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST,
            NULL, &IID_ID3D12Resource, (void **)buffer)))
        return hr;
    return ID3D12Resource_Map(*buffer, 0, NULL, (void **)bits);
}

static HRESULT on12_begin(struct on12_resource *object)
{
    HRESULT hr;

    if (object->fence_value && !on12_wait(object->fence, object->fence_value)) return DXGI_ERROR_DEVICE_HUNG;
    if (FAILED(hr = ID3D12CommandAllocator_Reset(object->allocator))) return hr;
    return ID3D12GraphicsCommandList_Reset(object->list, object->allocator, NULL);
}

static HRESULT on12_submit(struct d3d11on12 *on12, struct on12_resource *object)
{
    ID3D12CommandList *list = (ID3D12CommandList *)object->list;
    HRESULT hr;

    if (FAILED(hr = ID3D12GraphicsCommandList_Close(object->list))) return hr;
    ID3D12CommandQueue_ExecuteCommandLists(on12->queue, 1, &list);
    if (SUCCEEDED(hr = ID3D12CommandQueue_Signal(on12->queue, on12->fence, on12->fence_value + 1)))
        object->fence_value = ++on12->fence_value;
    return hr;
}

static void on12_barrier(struct on12_resource *object, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier = {0};

    if (before == after) return;
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = object->resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    ID3D12GraphicsCommandList_ResourceBarrier(object->list, 1, &barrier);
}

/* Between the D3D12 resource and one of the buffers the CPU sees. */
static void on12_copy(struct on12_resource *object, ID3D12Resource *buffer, BOOL to_resource)
{
    D3D12_TEXTURE_COPY_LOCATION texture = {0}, placed = {0};
    unsigned int i;

    if (object->buffer)
    {
        ID3D12GraphicsCommandList_CopyBufferRegion(object->list, to_resource ? object->resource : buffer, 0,
                to_resource ? buffer : object->resource, 0, object->row_sizes[0]);
        return;
    }
    texture.pResource = object->resource;
    texture.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    placed.pResource = buffer;
    placed.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    for (i = 0; i < object->subresource_count; ++i)
    {
        texture.SubresourceIndex = i;
        placed.PlacedFootprint = object->footprints[i];
        ID3D12GraphicsCommandList_CopyTextureRegion(object->list, to_resource ? &texture : &placed, 0, 0, 0,
                to_resource ? &placed : &texture, NULL);
    }
}

static void on12_copy_rows(BYTE *dst, UINT dst_pitch, const BYTE *src, UINT src_pitch, UINT64 size, UINT rows)
{
    while (rows--)
    {
        memcpy(dst, src, size);
        dst += dst_pitch;
        src += src_pitch;
    }
}

/* D3D12 -> D3D11 */
static HRESULT on12_acquire(struct d3d11on12 *on12, ID3D11DeviceContext *context, ID3D11Resource *resource,
        struct on12_resource *object)
{
    unsigned int i;
    HRESULT hr;

    if (FAILED(hr = on12_begin(object))) return hr;
    on12_barrier(object, object->input_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    on12_copy(object, object->readback, FALSE);
    on12_barrier(object, D3D12_RESOURCE_STATE_COPY_SOURCE, object->input_state);
    if (FAILED(hr = on12_submit(on12, object))) return hr;
    if (!on12_wait(object->fence, object->fence_value)) return DXGI_ERROR_DEVICE_HUNG;

    for (i = 0; i < object->subresource_count; ++i)
        ID3D11DeviceContext_UpdateSubresource(context, resource, i, NULL,
                object->readback_bits + object->footprints[i].Offset, object->footprints[i].Footprint.RowPitch, 0);
    return S_OK;
}

/* D3D11 -> D3D12 */
static HRESULT on12_release(struct d3d11on12 *on12, ID3D11DeviceContext *context, ID3D11Resource *resource,
        struct on12_resource *object)
{
    D3D11_MAPPED_SUBRESOURCE map;
    unsigned int i;
    HRESULT hr;

    /* the upload buffer may still be read by the previous copy */
    if (FAILED(hr = on12_begin(object))) return hr;
    ID3D11DeviceContext_CopyResource(context, object->staging, resource);
    for (i = 0; i < object->subresource_count; ++i)
    {
        if (FAILED(hr = ID3D11DeviceContext_Map(context, object->staging, i, D3D11_MAP_READ, 0, &map)))
        {
            ID3D12GraphicsCommandList_Close(object->list);
            return hr;
        }
        on12_copy_rows(object->upload_bits + object->footprints[i].Offset, object->footprints[i].Footprint.RowPitch,
                map.pData, map.RowPitch, object->row_sizes[i], object->row_counts[i]);
        ID3D11DeviceContext_Unmap(context, object->staging, i);
    }

    on12_barrier(object, object->input_state, D3D12_RESOURCE_STATE_COPY_DEST);
    on12_copy(object, object->upload, TRUE);
    on12_barrier(object, D3D12_RESOURCE_STATE_COPY_DEST, object->output_state);
    return on12_submit(on12, object);
}

static HRESULT on12_create_d3d11_buffer(ID3D11Device *device, const D3D12_RESOURCE_DESC *desc,
        const D3D11_RESOURCE_FLAGS *flags, ID3D11Resource **resource, ID3D11Resource **staging)
{
    D3D11_BUFFER_DESC buffer_desc = {0};
    HRESULT hr;

    buffer_desc.ByteWidth = desc->Width;
    buffer_desc.Usage = D3D11_USAGE_DEFAULT;
    if (flags)
    {
        buffer_desc.BindFlags = flags->BindFlags;
        buffer_desc.MiscFlags = flags->MiscFlags & (D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS
                | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | D3D11_RESOURCE_MISC_BUFFER_STRUCTURED);
        buffer_desc.StructureByteStride = flags->StructureByteStride;
    }
    if (!buffer_desc.BindFlags)
    {
        buffer_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (!(buffer_desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED))
            buffer_desc.BindFlags |= D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER;
        if (desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) buffer_desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
    }
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, NULL, (ID3D11Buffer **)resource))) return hr;
    buffer_desc.Usage = D3D11_USAGE_STAGING;
    buffer_desc.BindFlags = 0;
    buffer_desc.MiscFlags = 0;
    buffer_desc.StructureByteStride = 0;
    buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return ID3D11Device_CreateBuffer(device, &buffer_desc, NULL, (ID3D11Buffer **)staging);
}

static HRESULT on12_create_d3d11_texture(ID3D11Device *device, const D3D12_RESOURCE_DESC *desc,
        const D3D11_RESOURCE_FLAGS *flags, ID3D11Resource **resource, ID3D11Resource **staging)
{
    D3D11_TEXTURE2D_DESC texture_desc = {0};
    HRESULT hr;

    texture_desc.Width = desc->Width;
    texture_desc.Height = desc->Height;
    texture_desc.MipLevels = desc->MipLevels;
    texture_desc.ArraySize = desc->DepthOrArraySize;
    texture_desc.Format = desc->Format;
    texture_desc.SampleDesc.Count = 1;
    texture_desc.Usage = D3D11_USAGE_DEFAULT;
    if (flags && flags->BindFlags) texture_desc.BindFlags = flags->BindFlags;
    else
    {
        if (!(desc->Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) texture_desc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
        if (desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) texture_desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
        if (desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) texture_desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
    }
    if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &texture_desc, NULL, (ID3D11Texture2D **)resource))) return hr;
    texture_desc.Usage = D3D11_USAGE_STAGING;
    texture_desc.BindFlags = 0;
    texture_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return ID3D11Device_CreateTexture2D(device, &texture_desc, NULL, (ID3D11Texture2D **)staging);
}

static struct d3d_device *impl_from_ID3D11On12Device2(ID3D11On12Device2 *iface)
{
    return CONTAINING_RECORD(iface, struct d3d_device, ID3D11On12Device2_iface);
}

static HRESULT STDMETHODCALLTYPE on12_device_QueryInterface(ID3D11On12Device2 *iface, REFIID iid, void **out)
{
    return IUnknown_QueryInterface(impl_from_ID3D11On12Device2(iface)->outer_unk, iid, out);
}

static ULONG STDMETHODCALLTYPE on12_device_AddRef(ID3D11On12Device2 *iface)
{
    return IUnknown_AddRef(impl_from_ID3D11On12Device2(iface)->outer_unk);
}

static ULONG STDMETHODCALLTYPE on12_device_Release(ID3D11On12Device2 *iface)
{
    return IUnknown_Release(impl_from_ID3D11On12Device2(iface)->outer_unk);
}

static HRESULT STDMETHODCALLTYPE on12_device_CreateWrappedResource(ID3D11On12Device2 *iface, IUnknown *d3d12_resource,
        const D3D11_RESOURCE_FLAGS *flags, D3D12_RESOURCE_STATES input_state, D3D12_RESOURCE_STATES output_state,
        REFIID iid, void **d3d11_resource)
{
    struct d3d_device *device = impl_from_ID3D11On12Device2(iface);
    ID3D11Device *d3d11_device = (ID3D11Device *)&device->ID3D11Device5_iface;
    struct d3d11on12 *on12 = device->on12;
    ID3D11Resource *wrapped = NULL;
    D3D12_HEAP_PROPERTIES heap;
    struct on12_resource *object;
    ID3D12Resource *resource;
    D3D12_RESOURCE_DESC desc;
    UINT64 size;
    HRESULT hr;

    TRACE("iface %p, d3d12_resource %p, flags %p, input_state %#x, output_state %#x, iid %s, d3d11_resource %p.\n",
            iface, d3d12_resource, flags, input_state, output_state, debugstr_guid(iid), d3d11_resource);

    if (d3d11_resource) *d3d11_resource = NULL;
    if (!d3d12_resource || !d3d11_resource) return E_INVALIDARG;
    if (FAILED(hr = IUnknown_QueryInterface(d3d12_resource, &IID_ID3D12Resource, (void **)&resource))) return hr;

    desc = ID3D12Resource_GetDesc(resource);
    TRACE("dimension %#x, %sx%u, %u layers, %u levels, format %s, %u samples, flags %#x; bind flags %#x, misc %#x.\n",
            desc.Dimension, wine_dbgstr_longlong(desc.Width), desc.Height, desc.DepthOrArraySize, desc.MipLevels,
            debug_dxgi_format(desc.Format), desc.SampleDesc.Count, desc.Flags, flags ? flags->BindFlags : 0,
            flags ? flags->MiscFlags : 0);
    if (FAILED(ID3D12Resource_GetHeapProperties(resource, &heap, NULL))) heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    if ((desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER)
            || desc.SampleDesc.Count > 1 || heap.Type == D3D12_HEAP_TYPE_UPLOAD || heap.Type == D3D12_HEAP_TYPE_READBACK
            || (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && desc.Width > UINT_MAX))
    {
        FIXME("Only buffers and single-sampled 2D textures of the GPU can be wrapped (dimension %#x, %u samples, heap %#x).\n",
                desc.Dimension, desc.SampleDesc.Count, heap.Type);
        ID3D12Resource_Release(resource);
        return E_NOTIMPL;
    }

    if (!(object = calloc(1, sizeof(*object))))
    {
        ID3D12Resource_Release(resource);
        return E_OUTOFMEMORY;
    }
    object->IUnknown_iface.lpVtbl = &on12_resource_vtbl;
    object->refcount = 1;
    object->resource = resource;
    object->input_state = input_state;
    object->output_state = output_state;
    ID3D12Fence_AddRef(object->fence = on12->fence);
    object->buffer = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
    object->subresource_count = object->buffer ? 1 : desc.MipLevels * desc.DepthOrArraySize;
    object->footprints = calloc(object->subresource_count, sizeof(*object->footprints));
    object->row_counts = calloc(object->subresource_count, sizeof(*object->row_counts));
    object->row_sizes = calloc(object->subresource_count, sizeof(*object->row_sizes));
    if (!object->footprints || !object->row_counts || !object->row_sizes)
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    if (object->buffer)
    {
        size = object->row_sizes[0] = desc.Width;
        object->row_counts[0] = 1;
        object->footprints[0].Footprint.Width = desc.Width;
        object->footprints[0].Footprint.Height = 1;
    }
    else ID3D12Device_GetCopyableFootprints(on12->device, &desc, 0, object->subresource_count, 0, object->footprints,
            object->row_counts, object->row_sizes, &size);

    if (FAILED(hr = object->buffer ? on12_create_d3d11_buffer(d3d11_device, &desc, flags, &wrapped, &object->staging)
            : on12_create_d3d11_texture(d3d11_device, &desc, flags, &wrapped, &object->staging))
            || FAILED(hr = on12_create_buffer(on12->device, D3D12_HEAP_TYPE_UPLOAD, size, &object->upload, &object->upload_bits))
            || FAILED(hr = on12_create_buffer(on12->device, D3D12_HEAP_TYPE_READBACK, size, &object->readback,
                    &object->readback_bits))
            || FAILED(hr = ID3D12Device_CreateCommandAllocator(on12->device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                    &IID_ID3D12CommandAllocator, (void **)&object->allocator))
            || FAILED(hr = ID3D12Device_CreateCommandList(on12->device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                    object->allocator, NULL, &IID_ID3D12GraphicsCommandList, (void **)&object->list)))
        goto done;
    ID3D12GraphicsCommandList_Close(object->list);

    if (SUCCEEDED(hr = ID3D11Resource_SetPrivateDataInterface(wrapped, &IID_on12_resource, &object->IUnknown_iface)))
        hr = ID3D11Resource_QueryInterface(wrapped, iid, d3d11_resource);

done:
    if (FAILED(hr)) WARN("Failed to wrap %p, hr %#lx.\n", d3d12_resource, hr);
    else TRACE("Wrapped %p as %p.\n", d3d12_resource, *d3d11_resource);
    if (wrapped) ID3D11Resource_Release(wrapped);
    IUnknown_Release(&object->IUnknown_iface);
    return hr;
}

static void on12_transfer(struct d3d_device *device, ID3D11Resource * const *resources, UINT count, BOOL acquire)
{
    ID3D11Device *d3d11_device = (ID3D11Device *)&device->ID3D11Device5_iface;
    struct d3d11on12 *on12 = device->on12;
    struct on12_resource *object;
    ID3D11DeviceContext *context;
    LARGE_INTEGER start, end, freq;
    unsigned int i;
    HRESULT hr;

    ID3D11Device_GetImmediateContext(d3d11_device, &context);
    EnterCriticalSection(&on12->cs);
    for (i = 0; i < count; ++i)
    {
        if (!(object = on12_resource_from_d3d11(resources[i])))
        {
            WARN("%p is not a wrapped resource.\n", resources[i]);
            continue;
        }
        QueryPerformanceCounter(&start);
        hr = acquire ? on12_acquire(on12, context, resources[i], object) : on12_release(on12, context, resources[i], object);
        if (FAILED(hr)) ERR("Failed to %s %p, hr %#lx.\n", acquire ? "acquire" : "release", resources[i], hr);
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&freq);
        TRACE_(d3dperf)("%s %p, %u x %u, in %.2f ms.\n", acquire ? "acquired" : "released", resources[i],
                object->footprints[0].Footprint.Width, object->footprints[0].Footprint.Height,
                (end.QuadPart - start.QuadPart) * 1000.0 / freq.QuadPart);
        IUnknown_Release(&object->IUnknown_iface);
    }
    LeaveCriticalSection(&on12->cs);
    ID3D11DeviceContext_Release(context);
}

static void STDMETHODCALLTYPE on12_device_ReleaseWrappedResources(ID3D11On12Device2 *iface,
        ID3D11Resource * const *resources, UINT count)
{
    TRACE("iface %p, resources %p, count %u.\n", iface, resources, count);
    on12_transfer(impl_from_ID3D11On12Device2(iface), resources, count, FALSE);
}

static void STDMETHODCALLTYPE on12_device_AcquireWrappedResources(ID3D11On12Device2 *iface,
        ID3D11Resource * const *resources, UINT count)
{
    TRACE("iface %p, resources %p, count %u.\n", iface, resources, count);
    on12_transfer(impl_from_ID3D11On12Device2(iface), resources, count, TRUE);
}

static HRESULT STDMETHODCALLTYPE on12_device_GetD3D12Device(ID3D11On12Device2 *iface, REFIID iid, ID3D12Device **d3d12_device)
{
    TRACE("iface %p, iid %s, d3d12_device %p.\n", iface, debugstr_guid(iid), d3d12_device);
    return ID3D12Device_QueryInterface(impl_from_ID3D11On12Device2(iface)->on12->device, iid, (void **)d3d12_device);
}

static HRESULT STDMETHODCALLTYPE on12_device_UnwrapUnderlyingResource(ID3D11On12Device2 *iface, ID3D11Resource *resource,
        ID3D12CommandQueue *queue, REFIID iid, void **d3d12_resource)
{
    FIXME("iface %p, resource %p, queue %p, iid %s, d3d12_resource %p stub!\n",
            iface, resource, queue, debugstr_guid(iid), d3d12_resource);
    if (d3d12_resource) *d3d12_resource = NULL;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE on12_device_ReturnUnderlyingResource(ID3D11On12Device2 *iface, ID3D11Resource *resource,
        UINT num_sync, UINT64 *signal_values, ID3D12Fence **fences)
{
    FIXME("iface %p, resource %p, num_sync %u, signal_values %p, fences %p stub!\n",
            iface, resource, num_sync, signal_values, fences);
    return E_NOTIMPL;
}

static const struct ID3D11On12Device2Vtbl on12_device_vtbl =
{
    on12_device_QueryInterface,
    on12_device_AddRef,
    on12_device_Release,
    on12_device_CreateWrappedResource,
    on12_device_ReleaseWrappedResources,
    on12_device_AcquireWrappedResources,
    on12_device_GetD3D12Device,
    on12_device_UnwrapUnderlyingResource,
    on12_device_ReturnUnderlyingResource,
};

void d3d11on12_destroy(struct d3d11on12 *on12)
{
    if (!on12) return;
    if (on12->fence) ID3D12Fence_Release(on12->fence);
    if (on12->queue) ID3D12CommandQueue_Release(on12->queue);
    if (on12->device) ID3D12Device_Release(on12->device);
    DeleteCriticalSection(&on12->cs);
    free(on12);
}

HRESULT d3d11on12_create(IUnknown *device, IUnknown *queue, struct d3d11on12 **out)
{
    struct d3d11on12 *on12;
    HRESULT hr;

    if (!(on12 = calloc(1, sizeof(*on12)))) return E_OUTOFMEMORY;
    InitializeCriticalSection(&on12->cs);
    if (FAILED(hr = IUnknown_QueryInterface(device, &IID_ID3D12Device, (void **)&on12->device))
            || FAILED(hr = IUnknown_QueryInterface(queue, &IID_ID3D12CommandQueue, (void **)&on12->queue))
            || FAILED(hr = ID3D12Device_CreateFence(on12->device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
                    (void **)&on12->fence)))
    {
        d3d11on12_destroy(on12);
        return hr;
    }
    *out = on12;
    return S_OK;
}

/* The adapter the D3D12 device runs on: the D3D11 one has to be there too. */
IDXGIAdapter *d3d11on12_get_adapter(struct d3d11on12 *on12)
{
    LUID luid = ID3D12Device_GetAdapterLuid(on12->device);
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory4 *factory;

    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory4, (void **)&factory))) return NULL;
    if (FAILED(IDXGIFactory4_EnumAdapterByLuid(factory, luid, &IID_IDXGIAdapter, (void **)&adapter)))
    {
        WARN("No adapter with LUID %08lx:%08lx.\n", luid.HighPart, luid.LowPart);
        adapter = NULL;
    }
    IDXGIFactory4_Release(factory);
    return adapter;
}

void d3d11on12_attach(struct d3d_device *device, struct d3d11on12 *on12)
{
    device->ID3D11On12Device2_iface.lpVtbl = &on12_device_vtbl;
    device->on12 = on12;
}
