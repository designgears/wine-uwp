/* D3D12 under a XAML app: a composition swap chain on a command queue (dxgi's compswapchain.c) and Direct2D
 * drawing into D3D12 textures through D3D11On12 (d3d11's on12.c). Prints the pixels; every check says ok or FAIL.
 *
 *   probe-d3d12-composition.exe [WIDTH HEIGHT FRAMES]
 *
 * The last part puts each swap chain in a visual of our dcomp.dll and reads the window's pixels, with a D3D11 swap
 * chain as the control: that is the way from a SwapChainPanel to the screen.
 *
 * Build: probes/build-d3d12-composition.sh */
#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include <stdio.h>
#include <stdlib.h>
#include <initguid.h>
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <d3d11on12.h>
#include <dxgi1_6.h>
#include <d2d1.h>
#include <roapi.h>
#include <winstring.h>

int _fltused = 0;

DEFINE_GUID(IID_wine_composition_frames, 0x7c1f0a55, 0x2b9e, 0x4d0b, 0xa6, 0x53, 0x8e, 0x14, 0xd7, 0x90, 0x3c, 0x62);

static ID3D12Device *device;
static ID3D12CommandQueue *queue;
static ID3D12CommandAllocator *allocator;
static ID3D12GraphicsCommandList *list;
static ID3D12Fence *fence;
static ID3D12DescriptorHeap *rtvs;
static UINT64 fence_value;
static int failures;

static void check( const char *what, UINT32 got, UINT32 expect )
{
    BOOL ok = got == expect;
    if (!ok) failures++;
    printf( "%s  %s: %08x, expected %08x\n", ok ? "ok  " : "FAIL", what, got, expect );
}

static BOOL hr_ok( const char *what, HRESULT hr )
{
    if (FAILED(hr)) { failures++; printf( "FAIL  %s: hr %#lx\n", what, hr ); }
    return SUCCEEDED(hr);
}

static void submit(void)
{
    ID3D12CommandList *lists = (ID3D12CommandList *)list;
    HANDLE event = CreateEventW( NULL, FALSE, FALSE, NULL );
    hr_ok( "Close", ID3D12GraphicsCommandList_Close( list ) );
    ID3D12CommandQueue_ExecuteCommandLists( queue, 1, &lists );
    ID3D12CommandQueue_Signal( queue, fence, ++fence_value );
    ID3D12Fence_SetEventOnCompletion( fence, fence_value, event );
    if (WaitForSingleObject( event, 5000 )) { failures++; printf( "FAIL  the queue hangs\n" ); }
    CloseHandle( event );
    ID3D12CommandAllocator_Reset( allocator );
    ID3D12GraphicsCommandList_Reset( list, allocator, NULL );
}

static void barrier( ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after )
{
    D3D12_RESOURCE_BARRIER b = {0};
    if (before == after) return;
    b.Transition.pResource = resource;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    ID3D12GraphicsCommandList_ResourceBarrier( list, 1, &b );
}

static void clear( ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after, const float *color )
{
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart( rtvs );
    ID3D12Device_CreateRenderTargetView( device, resource, NULL, rtv );
    barrier( resource, before, D3D12_RESOURCE_STATE_RENDER_TARGET );
    ID3D12GraphicsCommandList_ClearRenderTargetView( list, rtv, color, 0, NULL );
    barrier( resource, D3D12_RESOURCE_STATE_RENDER_TARGET, after );
}

static UINT32 read_pixel( ID3D12Resource *resource, D3D12_RESOURCE_STATES state, UINT x, UINT y )
{
    D3D12_RESOURCE_DESC desc = ID3D12Resource_GetDesc( resource ), buffer = {0};
    D3D12_TEXTURE_COPY_LOCATION src = {0}, dst = {0};
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_READBACK };
    ID3D12Resource *readback;
    UINT64 size;
    UINT32 pixel;
    BYTE *bits;

    ID3D12Device_GetCopyableFootprints( device, &desc, 0, 1, 0, &dst.PlacedFootprint, NULL, NULL, &size );
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; buffer.Width = size; buffer.Height = 1;
    buffer.DepthOrArraySize = buffer.MipLevels = 1; buffer.SampleDesc.Count = 1; buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (!hr_ok( "readback buffer", ID3D12Device_CreateCommittedResource( device, &heap, 0, &buffer,
            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&readback ))) return 0;
    barrier( resource, state, D3D12_RESOURCE_STATE_COPY_SOURCE );
    src.pResource = resource;
    dst.pResource = readback; dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    ID3D12GraphicsCommandList_CopyTextureRegion( list, &dst, 0, 0, 0, &src, NULL );
    barrier( resource, D3D12_RESOURCE_STATE_COPY_SOURCE, state );
    submit();
    ID3D12Resource_Map( readback, 0, NULL, (void **)&bits );
    pixel = *(UINT32 *)(bits + y * dst.PlacedFootprint.Footprint.RowPitch + x * 4);
    ID3D12Resource_Release( readback );
    return pixel;
}

static UINT32 read_pixel11( ID3D11Device *device11, ID3D11DeviceContext *context, ID3D11Texture2D *texture, UINT x, UINT y )
{
    D3D11_MAPPED_SUBRESOURCE map;
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D *staging;
    UINT32 pixel;

    ID3D11Texture2D_GetDesc( texture, &desc );
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!hr_ok( "staging", ID3D11Device_CreateTexture2D( device11, &desc, NULL, &staging ))) return 0;
    ID3D11DeviceContext_CopyResource( context, (ID3D11Resource *)staging, (ID3D11Resource *)texture );
    if (!hr_ok( "Map", ID3D11DeviceContext_Map( context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map ))) return 0;
    pixel = *(UINT32 *)((BYTE *)map.pData + y * map.RowPitch + x * 4);
    ID3D11DeviceContext_Unmap( context, (ID3D11Resource *)staging, 0 );
    ID3D11Texture2D_Release( staging );
    return pixel;
}

static const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1}, blue[4] = {0, 0, 1, 1};

static ID3D12Resource *create_buffer( D3D12_HEAP_TYPE type, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state, UINT size )
{
    D3D12_HEAP_PROPERTIES heap = { type };
    D3D12_RESOURCE_DESC desc = {0};
    ID3D12Resource *buffer = NULL;

    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; desc.Width = size; desc.Height = 1; desc.Flags = flags;
    desc.DepthOrArraySize = desc.MipLevels = 1; desc.SampleDesc.Count = 1; desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    hr_ok( "buffer", ID3D12Device_CreateCommittedResource( device, &heap, 0, &desc, state, NULL, &IID_ID3D12Resource, (void **)&buffer ) );
    return buffer;
}

/* a wrapped buffer: Shapr3D's Visualize gives up on the whole device when it cannot have one */
static void test_on12_buffer( const char *name, UINT bind, UINT misc, UINT stride )
{
    enum { SIZE = 4096, WORDS = SIZE / 4 };
    D3D11_RESOURCE_FLAGS flags = { bind, misc, 0, stride };
    ID3D12Resource *buffer, *upload, *readback;
    ID3D11Buffer *wrapped, *staging;
    ID3D11DeviceContext *context;
    D3D11_MAPPED_SUBRESOURCE map;
    D3D11_BUFFER_DESC desc;
    ID3D11On12Device *on12;
    ID3D11Device *device11;
    UINT32 data[WORDS], *bits;
    int i;

    printf( "-- D3D11On12 buffer, %s\n", name );
    if (!hr_ok( "D3D11On12CreateDevice", D3D11On12CreateDevice( (IUnknown *)device, 0, NULL, 0, (IUnknown **)&queue, 1, 0,
            &device11, &context, NULL ))) return;
    ID3D11Device_QueryInterface( device11, &IID_ID3D11On12Device, (void **)&on12 );
    buffer = create_buffer( D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, SIZE );
    upload = create_buffer( D3D12_HEAP_TYPE_UPLOAD, 0, D3D12_RESOURCE_STATE_GENERIC_READ, SIZE );
    readback = create_buffer( D3D12_HEAP_TYPE_READBACK, 0, D3D12_RESOURCE_STATE_COPY_DEST, SIZE );
    if (!buffer || !upload || !readback) return;
    ID3D12Resource_Map( upload, 0, NULL, (void **)&bits );
    for (i = 0; i < WORDS; i++) bits[i] = 0x12000000 + i;
    ID3D12Resource_Unmap( upload, 0, NULL );
    barrier( buffer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST );
    ID3D12GraphicsCommandList_CopyBufferRegion( list, buffer, 0, upload, 0, SIZE );
    barrier( buffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS );
    submit();
    if (!hr_ok( "CreateWrappedResource", ID3D11On12Device_CreateWrappedResource( on12, (IUnknown *)buffer, &flags,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE, &IID_ID3D11Buffer, (void **)&wrapped ))) return;
    ID3D11Buffer_GetDesc( wrapped, &desc );
    check( "size", desc.ByteWidth, SIZE );
    ID3D11On12Device_AcquireWrappedResources( on12, (ID3D11Resource **)&wrapped, 1 );
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!hr_ok( "staging", ID3D11Device_CreateBuffer( device11, &desc, NULL, &staging ))) return;
    ID3D11DeviceContext_CopyResource( context, (ID3D11Resource *)staging, (ID3D11Resource *)wrapped );
    if (!hr_ok( "Map", ID3D11DeviceContext_Map( context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map ))) return;
    check( "D3D11 sees the first word", ((UINT32 *)map.pData)[0], 0x12000000 );
    check( "D3D11 sees the last word", ((UINT32 *)map.pData)[WORDS - 1], 0x12000000 + WORDS - 1 );
    ID3D11DeviceContext_Unmap( context, (ID3D11Resource *)staging, 0 );

    for (i = 0; i < WORDS; i++) data[i] = 0x34000000 + i;
    ID3D11DeviceContext_UpdateSubresource( context, (ID3D11Resource *)wrapped, 0, NULL, data, 0, 0 );
    ID3D11On12Device_ReleaseWrappedResources( on12, (ID3D11Resource **)&wrapped, 1 );
    ID3D11DeviceContext_Flush( context );
    ID3D12GraphicsCommandList_CopyBufferRegion( list, readback, 0, buffer, 0, SIZE );
    submit();
    ID3D12Resource_Map( readback, 0, NULL, (void **)&bits );
    check( "D3D12 sees the first word", bits[0], 0x34000000 );
    check( "D3D12 sees the last word", bits[WORDS - 1], 0x34000000 + WORDS - 1 );
    ID3D12Resource_Unmap( readback, 0, NULL );

    ID3D11Buffer_Release( staging ); ID3D11Buffer_Release( wrapped );
    ID3D12Resource_Release( buffer ); ID3D12Resource_Release( upload ); ID3D12Resource_Release( readback );
    ID3D11On12Device_Release( on12 ); ID3D11DeviceContext_Release( context );
    check( "device references left", ID3D11Device_Release( device11 ), 0 );
}

static void test_on12( UINT width, UINT height )
{
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_DEFAULT };
    D3D11_RESOURCE_FLAGS flags = { D3D11_BIND_RENDER_TARGET };
    D3D12_RESOURCE_DESC desc = {0};
    D3D12_CLEAR_VALUE value = { DXGI_FORMAT_B8G8R8A8_UNORM };
    D2D1_RENDER_TARGET_PROPERTIES props = { D2D1_RENDER_TARGET_TYPE_DEFAULT,
            { DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED }, 96, 96 };
    D2D1_COLOR_F color = { 0, 0, 1, 1 };
    D2D1_RECT_F rect = { 0, 0, width / 2, height };
    LARGE_INTEGER start, end, freq;
    ID3D11DeviceContext *context;
    ID3D11Texture2D *wrapped;
    ID3D11Device *device11;
    ID3D11On12Device *on12;
    ID3D12Resource *texture;
    ID2D1Factory *factory;
    ID2D1RenderTarget *target;
    ID2D1SolidColorBrush *brush;
    IDXGISurface *surface;
    ULONG refs;
    int i;

    printf( "-- D3D11On12, %u x %u\n", width, height );
    if (!hr_ok( "D3D11On12CreateDevice", D3D11On12CreateDevice( (IUnknown *)device, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
            (IUnknown **)&queue, 1, 0, &device11, &context, NULL ))) return;
    if (!hr_ok( "ID3D11On12Device", ID3D11Device_QueryInterface( device11, &IID_ID3D11On12Device, (void **)&on12 ))) return;

    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; desc.Width = width; desc.Height = height;
    desc.DepthOrArraySize = desc.MipLevels = 1; desc.SampleDesc.Count = 1; desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    memcpy( value.Color, red, sizeof(red) );
    if (!hr_ok( "texture", ID3D12Device_CreateCommittedResource( device, &heap, 0, &desc, D3D12_RESOURCE_STATE_RENDER_TARGET,
            &value, &IID_ID3D12Resource, (void **)&texture ))) return;
    clear( texture, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, red );
    submit();
    if (!hr_ok( "CreateWrappedResource", ID3D11On12Device_CreateWrappedResource( on12, (IUnknown *)texture, &flags,
            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            &IID_ID3D11Texture2D, (void **)&wrapped ))) return;
    ID3D11On12Device_AcquireWrappedResources( on12, (ID3D11Resource **)&wrapped, 1 );
    check( "D3D11 sees what D3D12 drew", read_pixel11( device11, context, wrapped, width - 1, height - 1 ), 0xffff0000 );

    D2D1CreateFactory( D2D1_FACTORY_TYPE_SINGLE_THREADED, &IID_ID2D1Factory, NULL, (void **)&factory );
    ID3D11Texture2D_QueryInterface( wrapped, &IID_IDXGISurface, (void **)&surface );
    if (!hr_ok( "D2D target", ID2D1Factory_CreateDxgiSurfaceRenderTarget( factory, surface, &props, &target ))) return;
    ID2D1RenderTarget_CreateSolidColorBrush( target, &color, NULL, &brush );
    ID2D1RenderTarget_BeginDraw( target );
    ID2D1RenderTarget_FillRectangle( target, &rect, (ID2D1Brush *)brush );
    hr_ok( "EndDraw", ID2D1RenderTarget_EndDraw( target, NULL, NULL ) );
    check( "control: D3D12 unchanged before the release", read_pixel( texture, D3D12_RESOURCE_STATE_RENDER_TARGET, 0, 0 ), 0xffff0000 );
    ID3D11On12Device_ReleaseWrappedResources( on12, (ID3D11Resource **)&wrapped, 1 );
    ID3D11DeviceContext_Flush( context );
    check( "D3D12 sees what Direct2D drew", read_pixel( texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, 0, height - 1 ), 0xff0000ff );
    check( "D3D12 keeps the rest", read_pixel( texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, width - 1, 0 ), 0xffff0000 );

    barrier( texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET );
    submit();
    QueryPerformanceFrequency( &freq );
    QueryPerformanceCounter( &start );
    for (i = 0; i < 20; i++)
    {
        ID3D11On12Device_AcquireWrappedResources( on12, (ID3D11Resource **)&wrapped, 1 );
        ID3D11On12Device_ReleaseWrappedResources( on12, (ID3D11Resource **)&wrapped, 1 );
        ID3D11DeviceContext_Flush( context );
        barrier( texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET );
        submit();
    }
    QueryPerformanceCounter( &end );
    printf( "      %.2f ms per acquire and release\n", (end.QuadPart - start.QuadPart) * 1000.0 / freq.QuadPart / 20 );

    ID2D1SolidColorBrush_Release( brush ); ID2D1RenderTarget_Release( target ); ID2D1Factory_Release( factory );
    IDXGISurface_Release( surface ); ID3D11Texture2D_Release( wrapped ); ID3D12Resource_Release( texture );
    ID3D11On12Device_Release( on12 ); ID3D11DeviceContext_Release( context );
    refs = ID3D11Device_Release( device11 );
    check( "D3D11 device references left", refs, 0 );
}

/* Both devices go on without waiting for anything: every round must still see the other side's last word. The queue is
 * kept busy, so that a missing wait shows, and some resources are acquired or released twice. */
static void test_on12_order( UINT width, UINT height )
{
    enum { ROUNDS = 100, SIZE = 1 << 20 };
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 2 };
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_DEFAULT };
    D3D11_RESOURCE_FLAGS flags = { D3D11_BIND_RENDER_TARGET }, buffer_flags = { D3D11_BIND_VERTEX_BUFFER };
    static ID3D12GraphicsCommandList *before[ROUNDS], *after[ROUNDS];
    ID3D12Resource *texture, *scratch, *buffer, *upload, *readback;
    int i, j, bad[4] = {0}, first[4] = {-1, -1, -1, -1};
    ID3D12GraphicsCommandList *saved_list = list;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv, scratch_rtv;
    D3D12_TEXTURE_COPY_LOCATION src = {0}, dst = {0};
    D3D11_TEXTURE2D_DESC staging_desc = {0};
    D3D11_BUFFER_DESC staging_buffer_desc = {0};
    ID3D11Texture2D *staging;
    ID3D11Buffer *staging_buffer;
    ID3D12CommandAllocator *allocators;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D12DescriptorHeap *descriptors;
    LARGE_INTEGER start, middle, end, freq;
    ID3D11RenderTargetView *view;
    ID3D11DeviceContext *context;
    D3D12_RESOURCE_DESC desc = {0};
    ID3D11Resource *wrapped[2];
    ID3D11On12Device *on12;
    ID3D11Device *device11;
    UINT32 *bits, data[4];
    BYTE *bytes;
    UINT size;

    printf( "-- D3D11On12, %u rounds without waiting\n", ROUNDS );
    if (!hr_ok( "D3D11On12CreateDevice", D3D11On12CreateDevice( (IUnknown *)device, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
            (IUnknown **)&queue, 1, 0, &device11, &context, NULL ))) return;
    ID3D11Device_QueryInterface( device11, &IID_ID3D11On12Device, (void **)&on12 );
    ID3D12Device_CreateDescriptorHeap( device, &heap_desc, &IID_ID3D12DescriptorHeap, (void **)&descriptors );
    rtv = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart( descriptors );
    scratch_rtv.ptr = rtv.ptr + ID3D12Device_GetDescriptorHandleIncrementSize( device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV );
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; desc.Width = width; desc.Height = height;
    desc.DepthOrArraySize = desc.MipLevels = 1; desc.SampleDesc.Count = 1; desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (!hr_ok( "texture", ID3D12Device_CreateCommittedResource( device, &heap, 0, &desc, D3D12_RESOURCE_STATE_RENDER_TARGET,
            NULL, &IID_ID3D12Resource, (void **)&texture ))) return;
    desc.Width = desc.Height = 4096; desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    if (!hr_ok( "scratch", ID3D12Device_CreateCommittedResource( device, &heap, 0, &desc, D3D12_RESOURCE_STATE_RENDER_TARGET,
            NULL, &IID_ID3D12Resource, (void **)&scratch ))) return;
    ID3D12Device_CreateRenderTargetView( device, texture, NULL, rtv );
    ID3D12Device_CreateRenderTargetView( device, scratch, NULL, scratch_rtv );
    buffer = create_buffer( D3D12_HEAP_TYPE_DEFAULT, 0, D3D12_RESOURCE_STATE_COMMON, SIZE );
    upload = create_buffer( D3D12_HEAP_TYPE_UPLOAD, 0, D3D12_RESOURCE_STATE_GENERIC_READ, ROUNDS * 16 );
    readback = create_buffer( D3D12_HEAP_TYPE_READBACK, 0, D3D12_RESOURCE_STATE_COPY_DEST, ROUNDS * 1024 );
    ID3D12Resource_Map( upload, 0, NULL, (void **)&bits );
    for (i = 0; i < ROUNDS; i++) bits[i * 4 + 3] = 0x12000000 + i;
    ID3D12Resource_Unmap( upload, 0, NULL );

    ID3D12Device_CreateCommandAllocator( device, 0, &IID_ID3D12CommandAllocator, (void **)&allocators );
    for (i = 0; i < ROUNDS; i++)
    {
        float color[4] = { i / 255.0f, 0, 1, 1 };
        D3D12_BOX box = { width - 1, height - 1, 0, width, height, 1 };

        ID3D12Device_CreateCommandList( device, 0, 0, allocators, NULL, &IID_ID3D12GraphicsCommandList, (void **)&before[i] );
        list = before[i];
        for (j = 0; j < 8; j++)
        {
            /* not two clears in a row, which a driver could drop */
            ID3D12GraphicsCommandList_ClearRenderTargetView( list, scratch_rtv, j & 1 ? red : color, 0, NULL );
            barrier( scratch, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE );
            barrier( scratch, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET );
        }
        ID3D12GraphicsCommandList_ClearRenderTargetView( list, rtv, color, 0, NULL );
        ID3D12GraphicsCommandList_CopyBufferRegion( list, buffer, SIZE - 16, upload, i * 16, 16 );
        ID3D12GraphicsCommandList_Close( list );

        ID3D12Device_CreateCommandList( device, 0, 0, allocators, NULL, &IID_ID3D12GraphicsCommandList, (void **)&after[i] );
        list = after[i];
        barrier( texture, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE );
        src.pResource = texture;
        dst.pResource = readback; dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Offset = i * 1024;
        dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        dst.PlacedFootprint.Footprint.Width = dst.PlacedFootprint.Footprint.Height = dst.PlacedFootprint.Footprint.Depth = 1;
        dst.PlacedFootprint.Footprint.RowPitch = 256;
        ID3D12GraphicsCommandList_CopyTextureRegion( list, &dst, 0, 0, 0, &src, &box );
        barrier( texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET );
        ID3D12GraphicsCommandList_CopyBufferRegion( list, readback, i * 1024 + 512, buffer, SIZE - 16, 16 );
        ID3D12GraphicsCommandList_Close( list );
    }
    list = saved_list;

    if (!hr_ok( "wrapped texture", ID3D11On12Device_CreateWrappedResource( on12, (IUnknown *)texture, &flags,
            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, &IID_ID3D11Resource, (void **)&wrapped[0] ))) return;
    if (!hr_ok( "wrapped buffer", ID3D11On12Device_CreateWrappedResource( on12, (IUnknown *)buffer, &buffer_flags,
            D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON, &IID_ID3D11Resource, (void **)&wrapped[1] ))) return;
    if (!hr_ok( "view", ID3D11Device_CreateRenderTargetView( device11, wrapped[0], NULL, &view ))) return;
    staging_desc.Width = ROUNDS; staging_desc.Height = staging_desc.MipLevels = staging_desc.ArraySize = staging_desc.SampleDesc.Count = 1;
    staging_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; staging_desc.Usage = D3D11_USAGE_STAGING; staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!hr_ok( "staging", ID3D11Device_CreateTexture2D( device11, &staging_desc, NULL, &staging ))) return;
    staging_buffer_desc.ByteWidth = ROUNDS * 16; staging_buffer_desc.Usage = D3D11_USAGE_STAGING;
    staging_buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!hr_ok( "staging buffer", ID3D11Device_CreateBuffer( device11, &staging_buffer_desc, NULL, &staging_buffer ))) return;

    QueryPerformanceFrequency( &freq );
    QueryPerformanceCounter( &start );
    for (i = 0; i < ROUNDS; i++)
    {
        D3D11_BOX box = { width - 1, height - 1, 0, width, height, 1 }, buffer_box = { SIZE - 16, 0, 0, SIZE, 1, 1 };
        float color[4] = { 0, i / 255.0f, 1, 1 };

        ID3D12CommandQueue_ExecuteCommandLists( queue, 1, (ID3D12CommandList **)&before[i] );
        for (j = 0; j < (i % 3 ? 1 : 2); j++) ID3D11On12Device_AcquireWrappedResources( on12, wrapped, 2 );
        ID3D11DeviceContext_CopySubresourceRegion( context, (ID3D11Resource *)staging, 0, i, 0, 0, wrapped[0], 0, &box );
        ID3D11DeviceContext_CopySubresourceRegion( context, (ID3D11Resource *)staging_buffer, 0, i * 16, 0, 0, wrapped[1], 0, &buffer_box );
        ID3D11DeviceContext_ClearRenderTargetView( context, view, color );
        for (j = 0; j < 4; j++) data[j] = 0x34000000 + i;
        ID3D11DeviceContext_UpdateSubresource( context, wrapped[1], 0, &buffer_box, data, 0, 0 );
        for (j = 0; j < (i % 4 ? 1 : 2); j++) ID3D11On12Device_ReleaseWrappedResources( on12, wrapped, 2 );
        ID3D11DeviceContext_Flush( context );
        ID3D12CommandQueue_ExecuteCommandLists( queue, 1, (ID3D12CommandList **)&after[i] );
    }
    QueryPerformanceCounter( &middle );
    submit();
    QueryPerformanceCounter( &end );
    printf( "      %.2f ms per round, then %.1f ms for the queue\n", (middle.QuadPart - start.QuadPart) * 1000.0 / freq.QuadPart / ROUNDS,
            (end.QuadPart - middle.QuadPart) * 1000.0 / freq.QuadPart );

    ID3D12Resource_Map( readback, 0, NULL, (void **)&bytes );
#define EXPECT( n, got, expect ) do { UINT32 g = got; if (g != (expect)) { if (!bad[n]++) { first[n] = i; data[n] = g; } } } while (0)
    for (i = 0; i < ROUNDS; i++)
    {
        EXPECT( 0, *(UINT32 *)(bytes + i * 1024), 0xff0000ff | i << 8 );
        EXPECT( 1, *(UINT32 *)(bytes + i * 1024 + 512 + 12), 0x34000000 + i );
    }
    ID3D12Resource_Unmap( readback, 0, NULL );
    if (hr_ok( "Map", ID3D11DeviceContext_Map( context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map )))
    {
        for (i = 0; i < ROUNDS; i++) EXPECT( 2, ((UINT32 *)map.pData)[i], 0xff0000ff | i << 16 );
        ID3D11DeviceContext_Unmap( context, (ID3D11Resource *)staging, 0 );
    }
    if (hr_ok( "Map", ID3D11DeviceContext_Map( context, (ID3D11Resource *)staging_buffer, 0, D3D11_MAP_READ, 0, &map )))
    {
        for (i = 0; i < ROUNDS; i++) EXPECT( 3, ((UINT32 *)map.pData)[i * 4 + 3], 0x12000000 + i );
        ID3D11DeviceContext_Unmap( context, (ID3D11Resource *)staging_buffer, 0 );
    }
    for (i = 0; i < 4; i++)
    {
        static const char *names[] = { "D3D12 sees D3D11's texture", "D3D12 sees D3D11's buffer", "D3D11 sees D3D12's texture", "D3D11 sees D3D12's buffer" };
        if (bad[i]) printf( "      first wrong round %d: %08x\n", first[i], data[i] );
        check( names[i], bad[i], 0 );
    }

    for (i = 0; i < ROUNDS; i++) { ID3D12GraphicsCommandList_Release( before[i] ); ID3D12GraphicsCommandList_Release( after[i] ); }
    ID3D12CommandAllocator_Release( allocators ); ID3D12DescriptorHeap_Release( descriptors );
    /* released right after use: nothing may be freed under the GPU */
    ID3D11On12Device_AcquireWrappedResources( on12, wrapped, 2 );
    ID3D11On12Device_ReleaseWrappedResources( on12, wrapped, 2 );
    ID3D11RenderTargetView_Release( view ); ID3D11Resource_Release( wrapped[0] ); ID3D11Resource_Release( wrapped[1] );
    ID3D11Texture2D_Release( staging ); ID3D11Buffer_Release( staging_buffer );
    ID3D12Resource_Release( texture ); ID3D12Resource_Release( scratch ); ID3D12Resource_Release( buffer );
    ID3D12Resource_Release( upload ); ID3D12Resource_Release( readback );
    ID3D11On12Device_Release( on12 ); ID3D11DeviceContext_Release( context );
    size = ID3D11Device_Release( device11 );
    check( "D3D11 device references left", size, 0 );
}

/* Every byte of every subresource, both ways. */
static void test_on12_format( const char *name, DXGI_FORMAT format, UINT width, UINT height, UINT levels, UINT layers )
{
    enum { MAX = 32 };
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT prints[MAX];
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_DEFAULT };
    D3D12_TEXTURE_COPY_LOCATION image = {0}, placed = {0};
    ID3D12Resource *texture, *upload, *readback;
    D3D11_RESOURCE_FLAGS flags = { D3D11_BIND_SHADER_RESOURCE };
    UINT i, y, count = levels * layers, rows[MAX], bad = 0, bad11 = 0;
    ID3D11Texture2D *wrapped, *staging, *copy;
    D3D11_MAPPED_SUBRESOURCE map;
    D3D12_RESOURCE_DESC desc = {0};
    ID3D11DeviceContext *context;
    D3D11_TEXTURE2D_DESC desc11;
    ID3D11On12Device *on12;
    ID3D11Device *device11;
    UINT64 sizes[MAX], total;
    BYTE *in, *out, *zero;

    printf( "-- D3D11On12, %s, %u x %u, %u levels, %u layers\n", name, width, height, levels, layers );
    if (!hr_ok( "D3D11On12CreateDevice", D3D11On12CreateDevice( (IUnknown *)device, 0, NULL, 0, (IUnknown **)&queue, 1, 0,
            &device11, &context, NULL ))) return;
    ID3D11Device_QueryInterface( device11, &IID_ID3D11On12Device, (void **)&on12 );
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; desc.Width = width; desc.Height = height;
    desc.DepthOrArraySize = layers; desc.MipLevels = levels; desc.SampleDesc.Count = 1; desc.Format = format;
    if (FAILED(ID3D12Device_CreateCommittedResource( device, &heap, 0, &desc, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
            &IID_ID3D12Resource, (void **)&texture )))
    {
        printf( "skip  no such D3D12 texture\n" );
        return;
    }
    ID3D12Device_GetCopyableFootprints( device, &desc, 0, count, 0, prints, rows, sizes, &total );
    upload = create_buffer( D3D12_HEAP_TYPE_UPLOAD, 0, D3D12_RESOURCE_STATE_GENERIC_READ, total );
    readback = create_buffer( D3D12_HEAP_TYPE_READBACK, 0, D3D12_RESOURCE_STATE_COPY_DEST, total );
    ID3D12Resource_Map( upload, 0, NULL, (void **)&in );
    srand( width * 31 + format );
    for (i = 0; i < total; i++) in[i] = format == DXGI_FORMAT_R32G32B32_FLOAT ? "\0\0\0\x3f"[i & 3] + (i & 3 ? 0 : rand() & 0x7f) : rand();
    image.pResource = texture; placed.pResource = upload; placed.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    for (i = 0; i < count; i++)
    {
        image.SubresourceIndex = i; placed.PlacedFootprint = prints[i];
        ID3D12GraphicsCommandList_CopyTextureRegion( list, &image, 0, 0, 0, &placed, NULL );
    }
    submit();
    if (!hr_ok( "CreateWrappedResource", ID3D11On12Device_CreateWrappedResource( on12, (IUnknown *)texture, &flags,
            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE, &IID_ID3D11Texture2D, (void **)&wrapped ))) return;
    ID3D11On12Device_AcquireWrappedResources( on12, (ID3D11Resource **)&wrapped, 1 );

    ID3D11Texture2D_GetDesc( wrapped, &desc11 );
    desc11.MiscFlags = 0;
    hr_ok( "copy", ID3D11Device_CreateTexture2D( device11, &desc11, NULL, &copy ) );
    desc11.Usage = D3D11_USAGE_STAGING; desc11.BindFlags = 0; desc11.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr_ok( "staging", ID3D11Device_CreateTexture2D( device11, &desc11, NULL, &staging ) );
    ID3D11DeviceContext_CopyResource( context, (ID3D11Resource *)staging, (ID3D11Resource *)wrapped );
    ID3D11DeviceContext_CopyResource( context, (ID3D11Resource *)copy, (ID3D11Resource *)wrapped );
    zero = calloc( 1, total );
    for (i = 0; i < count; i++)
    {
        if (!hr_ok( "Map", ID3D11DeviceContext_Map( context, (ID3D11Resource *)staging, i, D3D11_MAP_READ, 0, &map ))) return;
        for (y = 0; y < rows[i]; y++)
            if (memcmp( (BYTE *)map.pData + y * map.RowPitch, in + prints[i].Offset + y * prints[i].Footprint.RowPitch, sizes[i] )) bad11++;
        ID3D11DeviceContext_Unmap( context, (ID3D11Resource *)staging, i );
        ID3D11DeviceContext_UpdateSubresource( context, (ID3D11Resource *)wrapped, i, NULL, zero, prints[i].Footprint.RowPitch, 0 );
    }
    /* the D3D12 side is cleared this way too, or an acquire and release that do nothing would pass */
    ID3D11On12Device_ReleaseWrappedResources( on12, (ID3D11Resource **)&wrapped, 1 );
    ID3D11DeviceContext_Flush( context );
    placed.pResource = readback;
    for (i = 0; i < count; i++)
    {
        image.SubresourceIndex = i; placed.PlacedFootprint = prints[i];
        ID3D12GraphicsCommandList_CopyTextureRegion( list, &placed, 0, 0, 0, &image, NULL );
    }
    barrier( texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST );
    submit();
    ID3D12Resource_Map( readback, 0, NULL, (void **)&out );
    for (i = 0; i < count; i++)
        for (y = 0; y < rows[i]; y++)
            if (memcmp( out + prints[i].Offset + y * prints[i].Footprint.RowPitch, zero, sizes[i] )) bad++;
    check( "rows D3D11 sees wrong", bad11, 0 );
    check( "rows D3D11 did not clear", bad, 0 );

    ID3D11On12Device_AcquireWrappedResources( on12, (ID3D11Resource **)&wrapped, 1 );
    ID3D11DeviceContext_CopyResource( context, (ID3D11Resource *)wrapped, (ID3D11Resource *)copy );
    ID3D11On12Device_ReleaseWrappedResources( on12, (ID3D11Resource **)&wrapped, 1 );
    ID3D11DeviceContext_Flush( context );
    for (i = 0; i < count; i++)
    {
        image.SubresourceIndex = i; placed.PlacedFootprint = prints[i];
        ID3D12GraphicsCommandList_CopyTextureRegion( list, &placed, 0, 0, 0, &image, NULL );
    }
    submit();
    for (i = bad = 0; i < count; i++)
        for (y = 0; y < rows[i]; y++)
            if (memcmp( out + prints[i].Offset + y * prints[i].Footprint.RowPitch, in + prints[i].Offset + y * prints[i].Footprint.RowPitch, sizes[i] )) bad++;
    check( "rows D3D12 gets back wrong", bad, 0 );
    free( zero );
    ID3D11Texture2D_Release( staging ); ID3D11Texture2D_Release( copy ); ID3D11Texture2D_Release( wrapped );
    ID3D12Resource_Release( texture ); ID3D12Resource_Release( upload ); ID3D12Resource_Release( readback );
    ID3D11On12Device_Release( on12 ); ID3D11DeviceContext_Release( context );
    check( "D3D11 device references left", ID3D11Device_Release( device11 ), 0 );
}

/* struct wine_composition_frame in dlls/dxgi/compswapchain.c */
struct frame
{
    const void *bits;
    UINT pitch, width, height;
    DXGI_FORMAT format;
    UINT count, slot;
};
struct frames;
struct frames_vtbl
{
    HRESULT (WINAPI *QueryInterface)( struct frames *, REFIID, void ** );
    ULONG (WINAPI *AddRef)( struct frames * );
    ULONG (WINAPI *Release)( struct frames * );
    HRESULT (WINAPI *LockFrame)( struct frames *, struct frame * );
    void (WINAPI *UnlockFrame)( struct frames *, UINT );
};
struct frames { const struct frames_vtbl *vtbl; };

static void test_swapchain( IDXGIFactory4 *factory, UINT width, UINT height, UINT count, DXGI_FORMAT format )
{
    const float *colors[3] = { red, green, blue };
    UINT32 bgra[3] = { 0xffff0000, 0xff00ff00, 0xff0000ff }, rgba[3] = { 0xff0000ff, 0xff00ff00, 0xffff0000 };
    DXGI_SWAP_CHAIN_DESC1 desc = {0};
    struct frames *frames;
    IDXGISwapChain1 *swapchain1;
    IDXGISwapChain3 *swapchain;
    LARGE_INTEGER start, end, freq;
    struct frame frame;
    ID3D12Resource *buffer;
    UINT i, index;

    printf( "-- composition swap chain, %u x %u, format %u\n", width, height, format );
    desc.Width = width; desc.Height = height; desc.Format = format; desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.BufferCount = 3;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    if (!hr_ok( "CreateSwapChainForComposition", IDXGIFactory4_CreateSwapChainForComposition( factory, (IUnknown *)queue,
            &desc, NULL, &swapchain1 ))) return;
    if (!hr_ok( "IDXGISwapChain3", IDXGISwapChain1_QueryInterface( swapchain1, &IID_IDXGISwapChain3, (void **)&swapchain ))) return;
    if (!hr_ok( "frames", IDXGISwapChain1_QueryInterface( swapchain1, &IID_wine_composition_frames, (void **)&frames ))) return;
    QueryPerformanceFrequency( &freq );
    QueryPerformanceCounter( &start );
    for (i = 0; i < count; i++)
    {
        index = IDXGISwapChain3_GetCurrentBackBufferIndex( swapchain );
        if (i < 4) check( "back buffer index", index, i % 3 );
        if (!hr_ok( "GetBuffer", IDXGISwapChain3_GetBuffer( swapchain, index, &IID_ID3D12Resource, (void **)&buffer ))) return;
        clear( buffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_PRESENT, colors[i % 3] );
        submit();
        ID3D12Resource_Release( buffer );
        if (!hr_ok( "Present", IDXGISwapChain3_Present( swapchain, 0, 0 ) )) return;
        if (i >= 4) continue;
        memset( &frame, 0, sizeof(frame) );
        if (!hr_ok( "LockFrame", frames->vtbl->LockFrame( frames, &frame ) )) return;
        check( "last pixel of the frame", *(UINT32 *)((BYTE *)frame.bits + (height - 1) * frame.pitch + (width - 1) * 4),
               format == DXGI_FORMAT_B8G8R8A8_UNORM ? bgra[i % 3] : rgba[i % 3] );
        frames->vtbl->UnlockFrame( frames, frame.slot );
    }
    QueryPerformanceCounter( &end );
    printf( "      %.2f ms per frame with no reader after the fourth\n", (end.QuadPart - start.QuadPart) * 1000.0 / freq.QuadPart / count );
    hr_ok( "ResizeBuffers", IDXGISwapChain3_ResizeBuffers( swapchain, 0, width / 2, height / 2, DXGI_FORMAT_UNKNOWN, 0 ) );
    check( "index after the resize", IDXGISwapChain3_GetCurrentBackBufferIndex( swapchain ), 0 );
    frames->vtbl->Release( frames );
    IDXGISwapChain3_Release( swapchain );
    check( "swap chain references left", IDXGISwapChain1_Release( swapchain1 ), 0 );
}

/* The interop compositor XAML asks for, and the slots used here (see probe-surface.cpp). */
DEFINE_GUID(IID_compositor_factory_interop, 0x22118adf, 0x23f1, 0x4801, 0xbc, 0xfa, 0x66, 0xcb, 0xf4, 0x8c, 0xc5, 0x1b);
DEFINE_GUID(IID_interop_device, 0xd14b6158, 0xc3fa, 0x4bce, 0x9c, 0x1f, 0xb6, 0x1d, 0x86, 0x65, 0xea, 0xb0);
#define SLOT(object, index, ...) ((HRESULT (WINAPI *)(__VA_ARGS__))(*(void ***)(object))[index])

static COLORREF wait_pixel( HWND hwnd, int x, int y, COLORREF expect )
{
    COLORREF pixel = CLR_INVALID;
    HDC dc = GetDC( hwnd );
    DWORD start = GetTickCount();
    MSG msg;

    while (GetTickCount() - start < 1000 && (pixel = GetPixel( dc, x, y )) != expect)
    {
        while (PeekMessageW( &msg, NULL, 0, 0, PM_REMOVE )) DispatchMessageW( &msg );
        Sleep( 5 );
    }
    ReleaseDC( hwnd, dc );
    return pixel;
}

static void test_window( IDXGIFactory4 *factory, BOOL d3d12, DXGI_FORMAT format )
{
    static const WCHAR class_name[] = L"Windows.UI.Composition.Compositor";
    const float *colors[3] = { red, green, blue };
    COLORREF expect[3] = { RGB(255, 0, 0), RGB(0, 255, 0), RGB(0, 0, 255) };
    static void *interop_device;
    static HWND hwnd;
    void (WINAPI *set_target)( HWND );
    DXGI_SWAP_CHAIN_DESC1 desc = {0};
    ID3D11DeviceContext *context = NULL;
    ID3D11RenderTargetView *view;
    ID3D11Device *device11 = NULL;
    IDXGISwapChain1 *swapchain1;
    IDXGISwapChain3 *swapchain;
    ID3D11Texture2D *texture;
    ID3D12Resource *buffer;
    void *visual;
    UINT i;

    printf( "-- in a window: %s swap chain, format %u\n", d3d12 ? "D3D12" : "D3D11", format );
    if (!hr_ok( "D3D11CreateDevice", D3D11CreateDevice( NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            NULL, 0, D3D11_SDK_VERSION, &device11, NULL, &context ))) return;
    if (!interop_device)
    {
        IActivationFactory *activation;
        void *interop;
        HSTRING name;

        WindowsCreateString( class_name, ARRAYSIZE(class_name) - 1, &name );
        if (!hr_ok( "compositor factory", RoGetActivationFactory( name, &IID_IActivationFactory, (void **)&activation ))) return;
        if (!hr_ok( "interop factory", IActivationFactory_QueryInterface( activation, &IID_compositor_factory_interop, &interop ))) return;
        if (!hr_ok( "CreateInteropDevice", SLOT( interop, 6, void *, DWORD, void *, REFIID, void ** )
                ( interop, 0, device11, &IID_interop_device, &interop_device ))) return;
    }
    desc.Width = 200; desc.Height = 100; desc.Format = format; desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.BufferCount = 3;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL; desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    if (!hr_ok( "CreateSwapChainForComposition", IDXGIFactory4_CreateSwapChainForComposition( factory,
            d3d12 ? (IUnknown *)queue : (IUnknown *)device11, &desc, NULL, &swapchain1 ))) return;
    IDXGISwapChain1_QueryInterface( swapchain1, &IID_IDXGISwapChain3, (void **)&swapchain );
    if (!hr_ok( "CreateVisual", SLOT( interop_device, 6, void *, void ** )( interop_device, &visual ))) return;
    if (!hr_ok( "SetContent", SLOT( visual, 15, void *, void * )( visual, swapchain1 ))) return;
    if (!hwnd)
    {
        DWORD start = GetTickCount();
        MSG msg;

        hwnd = CreateWindowExW( 0, L"STATIC", L"probe-d3d12-composition", WS_POPUP | WS_VISIBLE, 0, 0, 200, 100, NULL, NULL, NULL, NULL );
        /* the window paints its own background once, which must not land on top of the first frame */
        while (GetTickCount() - start < 200)
        {
            while (PeekMessageW( &msg, NULL, 0, 0, PM_REMOVE )) DispatchMessageW( &msg );
            Sleep( 5 );
        }
    }
    set_target = (void *)GetProcAddress( GetModuleHandleW( L"dcomp.dll" ), "__wine_dcomp_set_target_window" );
    if (!set_target) { failures++; printf( "FAIL  no __wine_dcomp_set_target_window\n" ); return; }
    set_target( hwnd );
    for (i = 0; i < 6; i++)
    {
        if (d3d12)
        {
            IDXGISwapChain3_GetBuffer( swapchain, IDXGISwapChain3_GetCurrentBackBufferIndex( swapchain ), &IID_ID3D12Resource, (void **)&buffer );
            clear( buffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_PRESENT, colors[i % 3] );
            submit();
            ID3D12Resource_Release( buffer );
        }
        else
        {
            IDXGISwapChain3_GetBuffer( swapchain, 0, &IID_ID3D11Texture2D, (void **)&texture );
            ID3D11Device_CreateRenderTargetView( device11, (ID3D11Resource *)texture, NULL, &view );
            ID3D11DeviceContext_ClearRenderTargetView( context, view, colors[i % 3] );
            ID3D11RenderTargetView_Release( view );
            ID3D11Texture2D_Release( texture );
        }
        hr_ok( "Present", IDXGISwapChain3_Present( swapchain, 1, 0 ) );
        check( "the window shows the frame", wait_pixel( hwnd, 100, 50, expect[i % 3] ), expect[i % 3] );
    }
}

int main( int argc, char **argv )
{
    UINT width = argc > 2 ? atoi( argv[1] ) : 1280, height = argc > 2 ? atoi( argv[2] ) : 800, count = argc > 3 ? atoi( argv[3] ) : 60;
    D3D12_DESCRIPTOR_HEAP_DESC heap = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1 };
    D3D12_COMMAND_QUEUE_DESC queue_desc = {0};
    IDXGIFactory4 *factory;

    if (!hr_ok( "CreateDXGIFactory2", CreateDXGIFactory2( 0, &IID_IDXGIFactory4, (void **)&factory ))) return 1;
    if (!hr_ok( "D3D12CreateDevice", D3D12CreateDevice( NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device ))) return 1;
    ID3D12Device_CreateCommandQueue( device, &queue_desc, &IID_ID3D12CommandQueue, (void **)&queue );
    ID3D12Device_CreateCommandAllocator( device, 0, &IID_ID3D12CommandAllocator, (void **)&allocator );
    ID3D12Device_CreateCommandList( device, 0, 0, allocator, NULL, &IID_ID3D12GraphicsCommandList, (void **)&list );
    ID3D12Device_CreateFence( device, 0, 0, &IID_ID3D12Fence, (void **)&fence );
    ID3D12Device_CreateDescriptorHeap( device, &heap, &IID_ID3D12DescriptorHeap, (void **)&rtvs );

    test_on12( 64, 32 );
    test_on12( width, height );
    test_on12_buffer( "vertex and index", D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER, 0, 0 );
    test_on12_buffer( "structured, unordered access", D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
            D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16 );
    test_on12_buffer( "no flags", 0, 0, 0 );
    test_on12_order( width, height );
    test_on12_format( "BGRA8", DXGI_FORMAT_B8G8R8A8_UNORM, 61, 37, 1, 1 );
    test_on12_format( "R8", DXGI_FORMAT_R8_UNORM, 13, 7, 3, 2 );
    test_on12_format( "RGBA16F", DXGI_FORMAT_R16G16B16A16_FLOAT, 67, 33, 7, 1 );
    test_on12_format( "BC1", DXGI_FORMAT_BC1_UNORM, 60, 36, 6, 3 );
    test_on12_format( "BC7", DXGI_FORMAT_BC7_UNORM, 64, 64, 3, 1 );
    /* one row: vkd3d itself cannot copy more of a 12 byte format, whose rows are not a whole number of pixels apart */
    test_on12_format( "RGB32F, through the CPU", DXGI_FORMAT_R32G32B32_FLOAT, 21, 1, 1, 1 );
    test_swapchain( factory, width, height, count, DXGI_FORMAT_B8G8R8A8_UNORM );
    test_swapchain( factory, width, height, count, DXGI_FORMAT_R8G8B8A8_UNORM );
    RoInitialize( RO_INIT_SINGLETHREADED );
    test_window( factory, FALSE, DXGI_FORMAT_B8G8R8A8_UNORM );
    test_window( factory, TRUE, DXGI_FORMAT_B8G8R8A8_UNORM );
    test_window( factory, TRUE, DXGI_FORMAT_R8G8B8A8_UNORM );
    printf( "%d failures\n", failures );
    fflush( stdout );
    return failures != 0;
}
