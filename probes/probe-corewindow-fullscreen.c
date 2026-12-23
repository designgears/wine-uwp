/* Full screen and resizing of a CoreWindow's DXVK swap chain from a render thread (wineuwp/dxgi.c).
 *
 * The main thread owns a CoreWindow-class window, as an app's view thread does; a second thread owns the swap chain.
 * Build: probes/build-corewindow-fullscreen.sh
 * Run:   DXVK's x64 dxgi.dll and d3d11.dll beside the exe, WINE_UWP_DXVK_COREWINDOW=1, WINEDLLOVERRIDES="dxgi,d3d11=n",
 *        wine probe-corewindow-fullscreen.exe CASE      (a separate prefix and display; one line PASS or FAIL)
 *
 *   resize       ResizeTarget while the view thread waits for the render thread: must return, and apply afterwards
 *   enter        SetFullscreenState(TRUE) while the view thread waits: must return, refused, still windowed
 *   covered      ResizeTarget while the view is in full screen: must return and leave the window covering its monitor
 *   leave        entered on the view thread, left from the render thread: must be windowed again
 *   queued       ResizeTarget queued, then the view enters full screen: the window must still cover its monitor. The
 *                probe does here what wineuwp's set_full_screen does, so it checks that sequence, not that function.
 */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <string.h>

static const GUID core_iid = {0x45d64a29,0xa63e,0x4cb6,{0xb4,0x98,0x57,0x81,0xd2,0x98,0xcb,0x4f}};

struct core { const void *const *vtbl; HWND hwnd; };

static HRESULT WINAPI core_qi( struct core *core, REFIID iid, void **out )
{
    *out = IsEqualGUID( iid, &core_iid ) || IsEqualGUID( iid, &IID_IUnknown ) ? core : NULL;
    return *out ? S_OK : E_NOINTERFACE;
}
static ULONG WINAPI core_ref( struct core *core ) { return 2; }
static HRESULT WINAPI core_get_hwnd( struct core *core, HWND *out ) { *out = core->hwnd; return S_OK; }

static const void *const core_vtbl[] = { core_qi, core_ref, core_ref, core_get_hwnd };
static struct core core = { core_vtbl };
static IDXGISwapChain1 *swapchain;
static HANDLE ready, go, done;
static const char *test;
static HRESULT result;

static void finish( BOOL pass, const char *why )
{
    RECT rect, client;
    BOOL fullscreen = FALSE;

    GetWindowRect( core.hwnd, &rect );
    GetClientRect( core.hwnd, &client );
    if (swapchain && strcmp( why, "deadlock" )) IDXGISwapChain1_GetFullscreenState( swapchain, &fullscreen, NULL );
    printf( "%s %s: %s; hr %08lx, window (%ld,%ld) %ldx%ld, client %ldx%ld, swap chain full screen %d\n",
            pass ? "PASS" : "FAIL", test, why, result, rect.left, rect.top, rect.right - rect.left,
            rect.bottom - rect.top, client.right, client.bottom, fullscreen );
    fflush( stdout );
    TerminateProcess( GetCurrentProcess(), !pass );
}

static void pump( DWORD ms )
{
    DWORD end = GetTickCount() + ms;
    MSG msg;

    while ((LONG)(end - GetTickCount()) > 0)
    {
        while (PeekMessageW( &msg, NULL, 0, 0, PM_REMOVE )) DispatchMessageW( &msg );
        MsgWaitForMultipleObjects( 0, NULL, FALSE, 20, QS_ALLINPUT );
    }
}

static BOOL covers_monitor(void)
{
    MONITORINFO info = {.cbSize = sizeof(info)};
    RECT rect;

    GetMonitorInfoW( MonitorFromWindow( core.hwnd, MONITOR_DEFAULTTONEAREST ), &info );
    GetWindowRect( core.hwnd, &rect );
    return EqualRect( &rect, &info.rcMonitor );
}

/* as set_full_screen in wineuwp/clientadapter.c */
static void view_enter_full_screen(void)
{
    MONITORINFO info = {.cbSize = sizeof(info)};
    MSG msg;

    PeekMessageW( &msg, NULL, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE );
    GetMonitorInfoW( MonitorFromWindow( core.hwnd, MONITOR_DEFAULTTONEAREST ), &info );
    SetWindowLongW( core.hwnd, GWL_STYLE, GetWindowLongW( core.hwnd, GWL_STYLE ) & ~(WS_CAPTION | WS_THICKFRAME) );
    SetWindowPos( core.hwnd, HWND_TOP, info.rcMonitor.left, info.rcMonitor.top, info.rcMonitor.right - info.rcMonitor.left,
                  info.rcMonitor.bottom - info.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW );
}

static DWORD WINAPI render_thread( void *arg )
{
    DXGI_SWAP_CHAIN_DESC1 desc = {640, 400, DXGI_FORMAT_R8G8B8A8_UNORM};
    DXGI_MODE_DESC mode = {1024, 600, {0}, DXGI_FORMAT_R8G8B8A8_UNORM};
    IDXGIFactory2 *factory;
    ID3D11Device *device;

    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (FAILED(result = CreateDXGIFactory1( &IID_IDXGIFactory2, (void **)&factory ))) finish( FALSE, "no factory" );
    if (FAILED(result = D3D11CreateDevice( NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                                           &device, NULL, NULL ))) finish( FALSE, "no device" );
    if (FAILED(result = IDXGIFactory2_CreateSwapChainForCoreWindow( factory, (IUnknown *)device, (IUnknown *)&core, &desc,
                                                                    NULL, &swapchain ))) finish( FALSE, "no swap chain" );
    IDXGISwapChain1_Present( swapchain, 0, 0 );
    SetEvent( ready );
    WaitForSingleObject( go, INFINITE );
    if (!strcmp( test, "enter" )) result = IDXGISwapChain1_SetFullscreenState( swapchain, TRUE, NULL );
    else if (!strcmp( test, "leave" )) result = IDXGISwapChain1_SetFullscreenState( swapchain, FALSE, NULL );
    else result = IDXGISwapChain1_ResizeTarget( swapchain, &mode );
    SetEvent( done );
    Sleep( INFINITE );
    return 0;
}

int main( int argc, char **argv )
{
    WNDCLASSW class = {.lpfnWndProc = DefWindowProcW, .lpszClassName = L"Windows.UI.Core.CoreWindow"};
    HRESULT (WINAPI *prepare)(void);
    BOOL fullscreen = FALSE;
    RECT client;
    int i;

    test = argc > 1 ? argv[1] : "resize";
    prepare = (void *)GetProcAddress( LoadLibraryW( L"wineuwp.dll" ), "__wine_uwp_prepare_dxgi" );
    if (!prepare || FAILED(result = prepare())) finish( FALSE, "adapter not installed" );
    RegisterClassW( &class );
    core.hwnd = CreateWindowExW( 0, class.lpszClassName, L"probe", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 80, 660, 440,
                                 NULL, NULL, NULL, NULL );
    ready = CreateEventW( NULL, FALSE, FALSE, NULL );
    go = CreateEventW( NULL, FALSE, FALSE, NULL );
    done = CreateEventW( NULL, FALSE, FALSE, NULL );
    CreateThread( NULL, 0, render_thread, NULL, 0, NULL );
    for (i = 0; WaitForSingleObject( ready, 0 ); i++) { if (i == 200) finish( FALSE, "swap chain took 10 s" ); pump( 50 ); }
    pump( 300 );

    if (!strcmp( test, "covered" )) { view_enter_full_screen(); pump( 300 ); }
    if (!strcmp( test, "leave" ))
    {
        if (FAILED(result = IDXGISwapChain1_SetFullscreenState( swapchain, TRUE, NULL ))) finish( FALSE, "could not enter" );
        pump( 300 );
        SetEvent( go );
        for (i = 0; WaitForSingleObject( done, 0 ); i++) { if (i == 100) finish( FALSE, "deadlock" ); pump( 50 ); }
    }
    else
    {
        SetEvent( go );
        if (WaitForSingleObject( done, 5000 )) finish( FALSE, "deadlock" );   /* the view thread handles no messages */
    }
    if (!strcmp( test, "queued" )) view_enter_full_screen();
    pump( 500 );

    if (!strcmp( test, "covered" ) || !strcmp( test, "queued" )) finish( covers_monitor(), "window covers its monitor" );
    IDXGISwapChain1_GetFullscreenState( swapchain, &fullscreen, NULL );
    if (!strcmp( test, "enter" )) finish( result == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE && !fullscreen, "refused, windowed" );
    if (!strcmp( test, "leave" )) finish( result == S_OK && !fullscreen && !covers_monitor(), "windowed again" );
    GetClientRect( core.hwnd, &client );
    finish( result == S_OK && client.right == 1024 && client.bottom == 600, "client area 1024x600" );
    return 0;
}
