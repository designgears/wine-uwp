/*
 * CoreWindow presentation through an unmodified native DXGI implementation.
 *
 * Copyright 2026 wine-uwp contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#define COBJMACROS
#include "windows.h"
#include "dxgi1_2.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(wineuwp);

static const GUID core_window_interop_iid =
    {0x45d64a29, 0xa63e, 0x4cb6, {0xb4, 0x98, 0x57, 0x81, 0xd2, 0x98, 0xcb, 0x4f}};

/* Replace one entry of a COM vtable that lives in module's image; on failure the table is as it was. */
static HRESULT redirect_slot( HMODULE module, void **slot, void *func, void **original )
{
    HMODULE owner;
    DWORD protect, unused;
    HRESULT hr;
    void *prev;

    if (!GetModuleHandleExW( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (const WCHAR *)slot, &owner ) || owner != module)
        return E_NOTIMPL;
    if (!VirtualProtect( slot, sizeof(*slot), PAGE_READWRITE, &protect )) return HRESULT_FROM_WIN32( GetLastError() );
    /* the replacement can run as soon as it is in the table, and needs the original */
    if (original) *original = *slot;
    prev = InterlockedExchangePointer( slot, func );
    if (VirtualProtect( slot, sizeof(*slot), protect, &unused )) return S_OK;
    hr = HRESULT_FROM_WIN32( GetLastError() );
    InterlockedExchangePointer( slot, prev );
    if (!VirtualProtect( slot, sizeof(*slot), protect, &unused ))
        ERR( "could not restore DXGI table protection, error %lu\n", GetLastError() );
    return hr;
}

/* A CoreWindow belongs to the app's view thread, while games present, and answer a size change, from a render
 * thread that the view thread is often waiting for. DXVK's ResizeTarget and SetFullscreenState move the window
 * with calls that wait for the window's thread, so from the render thread both threads wait for each other
 * forever (Gears of War 4, on every full screen or resolution change). */
static HRESULT (WINAPI *swapchain_set_fullscreen_state)( IDXGISwapChain1 *, BOOL, IDXGIOutput * );
static HRESULT (WINAPI *swapchain_resize_target)( IDXGISwapChain1 *, const DXGI_MODE_DESC * );

/* The swap chain's window if it is a CoreWindow of another thread. */
static HWND foreign_core_window( IDXGISwapChain1 *swapchain )
{
    WCHAR name[32];
    HWND hwnd;

    if (FAILED(IDXGISwapChain1_GetHwnd( swapchain, &hwnd ))) return NULL;
    if (GetWindowThreadProcessId( hwnd, NULL ) == GetCurrentThreadId()) return NULL;
    if (!GetClassNameW( hwnd, name, ARRAY_SIZE(name) ) || wcscmp( name, L"Windows.UI.Core.CoreWindow" )) return NULL;
    return hwnd;
}

/* Full screen is the view's to change (TryEnterFullScreenMode, see set_full_screen), so entering it from another thread
 * is refused with an answer DXGI documents. Leaving is DXVK's to do when the swap chain is in full screen: the
 * window's own thread can have entered it. */
static HRESULT WINAPI core_window_set_fullscreen_state( IDXGISwapChain1 *swapchain, BOOL fullscreen, IDXGIOutput *target )
{
    HWND hwnd = foreign_core_window( swapchain );

    if (!hwnd) return swapchain_set_fullscreen_state( swapchain, fullscreen, target );
    if (!fullscreen)
    {
        BOOL current = FALSE;

        if (FAILED(IDXGISwapChain1_GetFullscreenState( swapchain, &current, NULL )) || !current) return S_OK;
        return swapchain_set_fullscreen_state( swapchain, FALSE, target );
    }
    TRACE( "window %p: full screen left to the view\n", hwnd );
    return DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
}

static HRESULT WINAPI core_window_resize_target( IDXGISwapChain1 *swapchain, const DXGI_MODE_DESC *mode )
{
    HWND hwnd = foreign_core_window( swapchain );
    LONG style;
    RECT rect;

    if (!hwnd || !mode) return swapchain_resize_target( swapchain, mode );
    style = GetWindowLongW( hwnd, GWL_STYLE );
    TRACE( "window %p, style %#lx, %ux%u\n", hwnd, style, mode->Width, mode->Height );
    if (!(style & WS_CAPTION)) return S_OK;   /* full screen: the window keeps covering its monitor */
    SetRect( &rect, 0, 0, mode->Width, mode->Height );
    AdjustWindowRectEx( &rect, style, FALSE, GetWindowLongW( hwnd, GWL_EXSTYLE ) );
    if (!SetWindowPos( hwnd, NULL, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                       SWP_ASYNCWINDOWPOS | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE ))
        return HRESULT_FROM_WIN32( GetLastError() );
    return S_OK;
}

static BOOL CALLBACK hook_swapchain_once( INIT_ONCE *once, void *param, void **context )
{
    IDXGISwapChain1 *swapchain = param;
    HMODULE module = GetModuleHandleW( L"dxgi.dll" );
    HRESULT hr;

    /* DXVK's swap chains share one vtable, as its factories do */
    if (FAILED(hr = redirect_slot( module, (void **)&swapchain->lpVtbl->SetFullscreenState,
                                   core_window_set_fullscreen_state, (void **)&swapchain_set_fullscreen_state )) ||
        FAILED(hr = redirect_slot( module, (void **)&swapchain->lpVtbl->ResizeTarget,
                                   core_window_resize_target, (void **)&swapchain_resize_target )))
        ERR( "swap chain not hooked, hr %#lx; a full screen or resolution change can hang\n", hr );
    return TRUE;
}

static void hook_swapchain( IDXGISwapChain1 *swapchain )
{
    static INIT_ONCE hook_once = INIT_ONCE_STATIC_INIT;

    InitOnceExecuteOnce( &hook_once, hook_swapchain_once, swapchain, NULL );
}

static HRESULT WINAPI create_for_core_window( IDXGIFactory2 *factory, IUnknown *device,
        IUnknown *window, const DXGI_SWAP_CHAIN_DESC1 *desc, IDXGIOutput *output,
        IDXGISwapChain1 **swapchain )
{
    HRESULT (WINAPI *get_window_handle)( IUnknown *, HWND * );
    IUnknown *interop;
    HWND hwnd = NULL;
    HRESULT hr;

    if (swapchain) *swapchain = NULL;
    if (!device || !window || !desc || !swapchain) return DXGI_ERROR_INVALID_CALL;
    if (FAILED(IUnknown_QueryInterface( window, &core_window_interop_iid, (void **)&interop )))
        return DXGI_ERROR_INVALID_CALL;

    get_window_handle = (*(void ***)interop)[3];
    hr = get_window_handle( interop, &hwnd );
    IUnknown_Release( interop );
    if (FAILED(hr)) return hr;
    if (!hwnd) return DXGI_ERROR_INVALID_CALL;

    TRACE( "CoreWindow %p uses window %p through native DXGI\n", window, hwnd );
    if (FAILED(hr = IDXGIFactory2_CreateSwapChainForHwnd( factory, device, hwnd, desc, NULL, output, swapchain )))
        return hr;
    hook_swapchain( *swapchain );
    return S_OK;
}

static INIT_ONCE prepare_once = INIT_ONCE_STATIC_INIT;
static HRESULT prepare_result;

static BOOL CALLBACK prepare_dxgi( INIT_ONCE *once, void *param, void **context )
{
    HRESULT (WINAPI *create_factory)( REFIID, void ** );
    HMODULE module, owner;
    IDXGIFactory2 *factory;

    if (!(module = LoadLibraryW( L"dxgi.dll" )))
    {
        prepare_result = HRESULT_FROM_WIN32( GetLastError() );
        return TRUE;
    }
    if (!(create_factory = (void *)GetProcAddress( module, "CreateDXGIFactory1" )))
        prepare_result = E_NOTIMPL;
    else
        prepare_result = create_factory( &IID_IDXGIFactory2, (void **)&factory );
    if (FAILED(prepare_result)) goto release_module;

    /* DXVK's factory interfaces use one shared vtable. Redirect just the public
     * CoreWindow entry, preserving the native objects, identity and all other
     * methods, including factories returned by an adapter's GetParent. No code
     * bytes or DLL files are changed. Install before the app receives its view. */
    /* The factory table must never outlive our callback. Pin only this small
     * broker; retain the LoadLibrary reference to DXGI after installation. */
    if (!GetModuleHandleExW( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            (const WCHAR *)create_for_core_window, &owner ))
    {
        prepare_result = HRESULT_FROM_WIN32( GetLastError() );
        goto release_factory;
    }
    if (FAILED(prepare_result = redirect_slot( module, (void **)&factory->lpVtbl->CreateSwapChainForCoreWindow,
                                               create_for_core_window, NULL )))
        goto release_factory;
    IDXGIFactory2_Release( factory );
    TRACE( "CoreWindow adapter installed for native DXGI\n" );
    return TRUE;

release_factory:
    IDXGIFactory2_Release( factory );
release_module:
    FreeLibrary( module );
    return TRUE;
}

HRESULT WINAPI __wine_uwp_prepare_dxgi( void )
{
    WCHAR enabled[2];

    if (GetEnvironmentVariableW( L"WINE_UWP_DXVK_COREWINDOW", enabled, ARRAY_SIZE(enabled) ) != 1 ||
        enabled[0] != '1') return S_OK;
    InitOnceExecuteOnce( &prepare_once, prepare_dxgi, NULL, NULL );
    return prepare_result;
}
