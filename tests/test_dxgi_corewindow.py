#!/usr/bin/env python3
"""Exercise the production CoreWindow adapter with mock COM/Win32 calls.

Checks routing, reference balance, failed installation, the swap chain's full screen and
resize methods, composition swap chains and the tiled resources cap under ASan/UBSan.
The Windows probe covers the real DXVK vtable and D3D12 presentation separately.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'wine/dlls/wineuwp/dxgi.c').read_text()
source = source[source.index('static const GUID core_window_interop_iid'):]
prefix = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#define WINAPI
#define CALLBACK
#define TRUE 1
#define FALSE 0
#define SUCCEEDED(hr) ((hr)>=0)
#define DXGI_ERROR_NOT_CURRENTLY_AVAILABLE ((int32_t)0x887a0022)
#define GWL_STYLE (-16)
#define GWL_EXSTYLE (-20)
#define WS_CAPTION 0xc00000
#define SWP_NOMOVE 2
#define SWP_NOZORDER 4
#define SWP_NOACTIVATE 0x10
#define SWP_ASYNCWINDOWPOS 0x4000
#define S_OK 0
#define E_NOTIMPL ((int32_t)0x80004001)
#define E_FAIL ((int32_t)0x80004005)
#define DXGI_ERROR_INVALID_CALL ((int32_t)0x887a0001)
#define FAILED(hr) ((hr)<0)
#define HRESULT_FROM_WIN32(e) ((int32_t)(0x80070000u|(e)))
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define INIT_ONCE_STATIC_INIT 0
#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 1
#define GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT 2
#define GET_MODULE_HANDLE_EX_FLAG_PIN 4
#define PAGE_READWRITE 4
#define E_NOINTERFACE ((int32_t)0x80004002)
#define E_OUTOFMEMORY ((int32_t)0x8007000e)
#define WS_POPUP 0x80000000u
#define WS_EX_TOOLWINDOW 0x80
#define WS_EX_NOACTIVATE 0x8000000
#define WM_CLOSE 0x10
#define DXGI_ALPHA_MODE_UNSPECIFIED 0
#define DXGI_ALPHA_MODE_PREMULTIPLIED 1
#define CONTAINING_RECORD(p,type,field) ((type *)((char *)(p)-offsetof(type,field)))
#define IsEqualGUID(a,b) (!memcmp(a,b,sizeof(GUID)))
#define InterlockedIncrement(p) (++*(p))
#define InterlockedDecrement(p) (--*(p))
#define TRACE(...) ((void)0)
#define FIXME(...) ((void)0)
#define ERR(...) ((void)0)
typedef uint32_t DWORD, UINT, ULONG;
typedef int32_t LONG;
typedef struct {LONG left,top,right,bottom;} RECT;
typedef int32_t HRESULT;
typedef int BOOL, INIT_ONCE;
typedef wchar_t WCHAR;
typedef void *HMODULE, *HWND;
typedef struct {uint32_t a; uint16_t b,c; uint8_t d[8];} GUID;
typedef const GUID *REFIID;
typedef struct IUnknown IUnknown;
typedef struct {
    HRESULT (*query)(IUnknown *,REFIID,void **);
    unsigned (*addref)(IUnknown *);
    unsigned (*release)(IUnknown *);
    HRESULT (*get_hwnd)(IUnknown *, HWND *);
} IUnknownVtbl;
struct IUnknown {const IUnknownVtbl *lpVtbl;};
typedef struct {UINT Width,Height,Format,AlphaMode;} DXGI_SWAP_CHAIN_DESC1;
typedef struct {int unused;} IDXGIOutput;
typedef struct {UINT Width,Height;} DXGI_MODE_DESC;
typedef struct IDXGISwapChain1 IDXGISwapChain1;
typedef struct {
    HRESULT (*GetHwnd)(IDXGISwapChain1 *,HWND *);
    HRESULT (*SetFullscreenState)(IDXGISwapChain1 *,BOOL,IDXGIOutput *);
    HRESULT (*GetFullscreenState)(IDXGISwapChain1 *,BOOL *,IDXGIOutput **);
    HRESULT (*ResizeTarget)(IDXGISwapChain1 *,const DXGI_MODE_DESC *);
    HRESULT (*SetPrivateDataInterface)(IDXGISwapChain1 *,const GUID *,const IUnknown *);
    unsigned (*Release)(IDXGISwapChain1 *);
} swapchain_vtbl;
struct IDXGISwapChain1 {const swapchain_vtbl *lpVtbl;};
#define IDXGISwapChain1_GetHwnd(o,h) ((o)->lpVtbl->GetHwnd(o,h))
#define IDXGISwapChain1_GetFullscreenState(o,s,t) ((o)->lpVtbl->GetFullscreenState(o,s,t))
#define IDXGISwapChain1_SetPrivateDataInterface(o,g,i) ((o)->lpVtbl->SetPrivateDataInterface(o,g,i))
#define IDXGISwapChain1_Release(o) ((o)->lpVtbl->Release(o))
typedef struct IDXGIFactory2 IDXGIFactory2;
typedef struct {
    HRESULT (*CreateSwapChainForCoreWindow)(IDXGIFactory2 *,IUnknown *,IUnknown *,const DXGI_SWAP_CHAIN_DESC1 *,IDXGIOutput *,IDXGISwapChain1 **);
    HRESULT (*CreateSwapChainForHwnd)(IDXGIFactory2 *,IUnknown *,HWND,const DXGI_SWAP_CHAIN_DESC1 *,const void *,IDXGIOutput *,IDXGISwapChain1 **);
    unsigned (*Release)(IDXGIFactory2 *);
    HRESULT (*CreateSwapChainForComposition)(IDXGIFactory2 *,IUnknown *,const DXGI_SWAP_CHAIN_DESC1 *,IDXGIOutput *,IDXGISwapChain1 **);
} factory_vtbl;
struct IDXGIFactory2 {const factory_vtbl *lpVtbl;};
#define IUnknown_QueryInterface(o,i,p) ((o)->lpVtbl->query(o,i,p))
#define IUnknown_AddRef(o) ((o)->lpVtbl->addref(o))
#define IUnknown_Release(o) ((o)->lpVtbl->release(o))
#define IDXGIFactory2_Release(o) ((o)->lpVtbl->Release(o))
#define IDXGIFactory2_CreateSwapChainForHwnd(o,...) ((o)->lpVtbl->CreateSwapChainForHwnd(o,__VA_ARGS__))
typedef enum {D3D12_FEATURE_D3D12_OPTIONS,D3D12_FEATURE_ARCHITECTURE} D3D12_FEATURE;
typedef enum {D3D_FEATURE_LEVEL_11_0=0xb000} D3D_FEATURE_LEVEL;
typedef UINT D3D12_TILED_RESOURCES_TIER;
typedef struct {UINT other; D3D12_TILED_RESOURCES_TIER TiledResourcesTier;} D3D12_FEATURE_DATA_D3D12_OPTIONS;
typedef struct ID3D12Device ID3D12Device;
typedef struct {
    HRESULT (*CheckFeatureSupport)(ID3D12Device *,D3D12_FEATURE,void *,UINT);
    unsigned (*Release)(ID3D12Device *);
} device_vtbl;
struct ID3D12Device {const device_vtbl *lpVtbl;};
#define ID3D12Device_Release(o) ((o)->lpVtbl->Release(o))
static const GUID IID_IDXGIFactory2={1}, IID_IUnknown={2}, IID_ID3D12Device={3};
static HRESULT stub_core(IDXGIFactory2 *f,IUnknown *d,IUnknown *w,const DXGI_SWAP_CHAIN_DESC1 *s,IDXGIOutput *o,IDXGISwapChain1 **r) {return E_NOTIMPL;}
static HRESULT route_hwnd(IDXGIFactory2 *,IUnknown *,HWND,const DXGI_SWAP_CHAIN_DESC1 *,const void *,IDXGIOutput *,IDXGISwapChain1 **);
static unsigned release_factory(IDXGIFactory2 *);
static HRESULT stub_composition(IDXGIFactory2 *f,IUnknown *d,const DXGI_SWAP_CHAIN_DESC1 *s,IDXGIOutput *o,IDXGISwapChain1 **r) {return E_NOTIMPL;}
static factory_vtbl table={stub_core,route_hwnd,release_factory,stub_composition};
static IDXGIFactory2 bootstrap={&table}, actual={&table};
static int failure, loads, releases, factory_refs, pinned, protection=2, protect_calls, calls;
static const wchar_t *setting=L"1", *tier=L"";
static int module_id;
/* D3D12: its loader and the module with the device's table are two DLLs */
enum {D3D12_NO_DLL=1,D3D12_NO_EXPORT,D3D12_NO_DEVICE,D3D12_NO_PIN,D3D12_NO_SLOT};
static int d3d12_failure, d3d12_id, d3d12core_id, d3d12_loads, d3d12_releases, d3d12_pinned, device_refs, core_table_changes;
static UINT native_tier=4;
static HRESULT device_support(ID3D12Device *d,D3D12_FEATURE feature,void *data,UINT size) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS *options=data;
    if(feature!=D3D12_FEATURE_D3D12_OPTIONS){*(UINT *)data=9;return S_OK;}
    if(size!=sizeof(*options))return DXGI_ERROR_INVALID_CALL;
    options->other=9;options->TiledResourcesTier=native_tier;return S_OK;
}
static unsigned release_device(ID3D12Device *d) {return --device_refs;}
static device_vtbl device_table={device_support,release_device};
static ID3D12Device d3d12_device={&device_table};
static HRESULT create_d3d12_device(IUnknown *adapter,D3D_FEATURE_LEVEL level,REFIID iid,void **out) {
    assert(!adapter && level==D3D_FEATURE_LEVEL_11_0 && iid==&IID_ID3D12Device);
    if(d3d12_failure==D3D12_NO_DEVICE)return E_FAIL;
    *out=&d3d12_device;++device_refs;return S_OK;
}
/* the hidden window behind a composition swap chain, and the private data that holds it */
#define HIDDEN ((HWND)0x5678)
static DWORD hidden_thread=1;
static int hidden_windows, hidden_created, hidden_closed, hidden_fail, private_fail, swap_released;
static const IUnknown *private_data;
/* the swap chain's window, and what native DXGI and SetWindowPos were asked to do */
static DWORD window_thread=1;
static LONG window_style=WS_CAPTION;
static const wchar_t *window_class=L"Windows.UI.Core.CoreWindow";
static BOOL native_fullscreen;
static int native_set, native_resize, window_moves, move_fail;
static HRESULT swap_hwnd(IDXGISwapChain1 *s,HWND *out) {*out=(void *)0x1234;return S_OK;}
static HRESULT swap_set(IDXGISwapChain1 *s,BOOL on,IDXGIOutput *o) {++native_set;native_fullscreen=on;return S_OK;}
static HRESULT swap_get(IDXGISwapChain1 *s,BOOL *on,IDXGIOutput **o) {assert(!o);*on=native_fullscreen;return S_OK;}
static HRESULT swap_resize(IDXGISwapChain1 *s,const DXGI_MODE_DESC *m) {++native_resize;return m?S_OK:DXGI_ERROR_INVALID_CALL;}
static HRESULT swap_private(IDXGISwapChain1 *s,const GUID *guid,const IUnknown *object) {
    if(private_fail)return E_FAIL;
    assert(!private_data);private_data=object;IUnknown_AddRef((IUnknown *)object);return S_OK;
}
static unsigned swap_release(IDXGISwapChain1 *s) {
    IUnknown *object=(IUnknown *)private_data;
    ++swap_released;private_data=NULL;if(object)IUnknown_Release(object);return 0;
}
static swapchain_vtbl swap_table={swap_hwnd,swap_set,swap_get,swap_resize,swap_private,swap_release};
static DWORD GetWindowThreadProcessId(HWND h,DWORD *pid) {
    assert((h==(void *)0x1234 || (h==HIDDEN && hidden_windows)) && !pid);return h==HIDDEN?hidden_thread:window_thread;
}
static HWND CreateWindowExW(DWORD ex,const WCHAR *class,const WCHAR *title,DWORD style,int x,int y,int cx,int cy,HWND parent,void *menu,HMODULE m,void *arg) {
    /* never visible, and never in the taskbar or the foreground */
    assert(ex==(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE) && style==WS_POPUP && cx==1024 && cy==600 && !parent);
    if(hidden_fail)return NULL;
    assert(!hidden_windows);++hidden_windows;++hidden_created;return HIDDEN;
}
static BOOL DestroyWindow(HWND h) {assert(h==HIDDEN && hidden_thread==1);--hidden_windows;return 1;}
static BOOL PostMessageW(HWND h,UINT msg,size_t w,intptr_t l) {
    assert(h==HIDDEN && msg==WM_CLOSE && hidden_thread!=1);--hidden_windows;++hidden_closed;return 1;
}
static DWORD GetCurrentThreadId(void) {return 1;}
static int GetClassNameW(HWND h,WCHAR *out,int n) {assert(wcslen(window_class)<(size_t)n);wcscpy(out,window_class);return wcslen(out);}
static LONG GetWindowLongW(HWND h,int index) {return index==GWL_STYLE?window_style:0;}
static void SetRect(RECT *r,LONG a,LONG b,LONG c,LONG d) {r->left=a;r->top=b;r->right=c;r->bottom=d;}
static BOOL AdjustWindowRectEx(RECT *r,DWORD style,BOOL menu,DWORD ex) {r->left-=4;r->top-=30;r->right+=4;r->bottom+=4;return 1;}
static BOOL SetWindowPos(HWND h,HWND after,int x,int y,int cx,int cy,UINT flags) {
    /* a call without SWP_ASYNCWINDOWPOS waits for the window's thread */
    assert(cx==1032 && cy==634 && flags==(SWP_ASYNCWINDOWPOS|SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE));
    ++window_moves;return !move_fail;
}
static HRESULT create_factory(REFIID iid,void **out) {
    assert(iid==&IID_IDXGIFactory2);
    if(failure==3)return E_FAIL;
    *out=&bootstrap; ++factory_refs; return S_OK;
}
static unsigned release_factory(IDXGIFactory2 *f) {assert(f==&bootstrap);return --factory_refs;}
static HMODULE LoadLibraryW(const WCHAR *name) {
    if(!wcscmp(name,L"d3d12.dll")) {
        if(d3d12_failure==D3D12_NO_DLL)return NULL;
        ++d3d12_loads;return &d3d12_id;
    }
    assert(!wcscmp(name,L"dxgi.dll"));++loads;return failure==1?NULL:&module_id;
}
static HMODULE GetModuleHandleW(const WCHAR *name) {assert(!wcscmp(name,L"dxgi.dll"));return &module_id;}
static void *GetProcAddress(HMODULE m,const char *name) {
    if(m==&d3d12_id) {assert(!strcmp(name,"D3D12CreateDevice"));return d3d12_failure==D3D12_NO_EXPORT?NULL:create_d3d12_device;}
    assert(m==&module_id && !strcmp(name,"CreateDXGIFactory1"));return failure==2?NULL:create_factory;
}
static void FreeLibrary(HMODULE m) {if(m==&d3d12_id)++d3d12_releases;else {assert(m==&module_id);++releases;}}
static DWORD GetLastError(void) {return 5;}
static BOOL GetModuleHandleExW(DWORD flags,const WCHAR *address,HMODULE *out) {
    if((const void *)address>=(void *)&device_table && (const void *)address<(void *)(&device_table+1)) {
        if(flags&GET_MODULE_HANDLE_EX_FLAG_PIN) {if(d3d12_failure==D3D12_NO_PIN)return 0;d3d12_pinned=1;}
        *out=&d3d12core_id;return 1;
    }
    if(flags&GET_MODULE_HANDLE_EX_FLAG_PIN) {if(failure==5)return 0;pinned=1;}
    else if(failure==4)return 0;
    *out=&module_id;return 1;
}
static BOOL VirtualProtect(void *p,size_t n,DWORD requested,DWORD *previous) {
    assert(n==sizeof(void *));
    if(p==&device_table.CheckFeatureSupport) {
        if(d3d12_failure==D3D12_NO_SLOT)return 0;
        ++core_table_changes;*previous=protection;protection=requested;return 1;
    }
    assert(p==&table.CreateSwapChainForCoreWindow || p==&table.CreateSwapChainForComposition ||
           p==&swap_table.SetFullscreenState || p==&swap_table.ResizeTarget);
    ++protect_calls;
    if(failure==11 && protect_calls==3)return 0;
    if((failure==6 && protect_calls==1)||(failure==7 && protect_calls==2))return 0;
    *previous=protection;protection=requested;return 1;
}
static void *InterlockedExchangePointer(void **slot,void *p) {
    assert(protection==PAGE_READWRITE);void *old=*slot;*slot=p;return old;
}
static DWORD GetEnvironmentVariableW(const WCHAR *name,WCHAR *out,DWORD n) {
    const wchar_t *value=wcscmp(name,L"WINE_UWP_D3D12_MAX_TILED_TIER")?setting:tier;
    assert((value==tier || !wcscmp(name,L"WINE_UWP_DXVK_COREWINDOW")) && n==2);
    size_t len=wcslen(value);
    if(len<n)wcscpy(out,value);
    return len<n?len:len+1;
}
static BOOL InitOnceExecuteOnce(INIT_ONCE *once,BOOL (*cb)(INIT_ONCE *,void *,void **),void *arg,void **ctx) {
    if(!*once){assert(cb(once,arg,ctx));*once=1;}return 1;
}
'''
suffix = r'''
static IUnknown core;
static IUnknown device;
static DXGI_SWAP_CHAIN_DESC1 description={1024,600,87,DXGI_ALPHA_MODE_PREMULTIPLIED};
static IDXGIOutput output;
static IDXGISwapChain1 result={&swap_table};
static int core_refs=1, query_fail, handle_fail;
static HWND window=(void *)0x1234;
static HRESULT native_result=S_OK;
static HRESULT query(IUnknown *c,REFIID iid,void **out) {
    assert(c==&core && !memcmp(iid,&core_window_interop_iid,sizeof(GUID)));
    *out=NULL;if(query_fail)return E_NOTIMPL;
    ++core_refs;*out=&core;return S_OK;
}
static unsigned release(IUnknown *c) {assert(c==&core);return --core_refs;}
static HRESULT get_hwnd(IUnknown *c,HWND *out) {assert(c==&core);if(handle_fail)return E_FAIL;*out=window;return S_OK;}
static const IUnknownVtbl core_table={query,NULL,release,get_hwnd};
static HRESULT route_hwnd(IDXGIFactory2 *f,IUnknown *d,HWND w,const DXGI_SWAP_CHAIN_DESC1 *s,const void *fullscreen,IDXGIOutput *o,IDXGISwapChain1 **r) {
    assert(f==&actual && d==&device && !fullscreen && o==&output);
    if(w==HIDDEN)   /* the caller's description, but for the alpha mode a window can't have */
        assert(hidden_windows && s->Width==1024 && s->Height==600 && s->Format==87 && s->AlphaMode==DXGI_ALPHA_MODE_UNSPECIFIED);
    else assert(w==window && s==&description);
    ++calls;if(FAILED(native_result))return native_result;*r=&result;return S_OK;
}
static void check_swapchain(void) {
    const DXGI_MODE_DESC mode={1024,600};
    /* both methods redirected, once, and the table protected again */
    assert(swap_table.SetFullscreenState==core_window_set_fullscreen_state && swap_table.ResizeTarget==core_window_resize_target);
    assert(protection==2 && protect_calls==8);
#define FULLSCREEN(on) swap_table.SetFullscreenState(&result,on,NULL)
#define RESIZE(m) swap_table.ResizeTarget(&result,m)
    /* the window's own thread: DXVK's methods */
    assert(FULLSCREEN(TRUE)==S_OK && native_fullscreen && native_set==1);
    assert(RESIZE(&mode)==S_OK && native_resize==1 && !window_moves);
    /* another thread leaves what the window's thread entered, then has nothing left to do */
    window_thread=2;
    assert(FULLSCREEN(FALSE)==S_OK && !native_fullscreen && native_set==2);
    assert(FULLSCREEN(FALSE)==S_OK && native_set==2);
    assert(FULLSCREEN(TRUE)==DXGI_ERROR_NOT_CURRENTLY_AVAILABLE && !native_fullscreen && native_set==2);
    /* its resize is posted, and skipped for a window in full screen */
    assert(RESIZE(&mode)==S_OK && window_moves==1 && native_resize==1);
    window_style=0;assert(RESIZE(&mode)==S_OK && window_moves==1 && native_resize==1);window_style=WS_CAPTION;
    move_fail=1;assert(FAILED(RESIZE(&mode)) && window_moves==2);move_fail=0;
    assert(RESIZE(NULL)==DXGI_ERROR_INVALID_CALL && native_resize==2);
    /* any other window: DXVK's methods, from any thread */
    window_class=L"Other";
    assert(FULLSCREEN(TRUE)==S_OK && native_set==3 && RESIZE(&mode)==S_OK && native_resize==3 && window_moves==2);
    puts("full screen and resizing from the window's thread and another one: PASS");
}
static void check_composition(void) {
    DXGI_SWAP_CHAIN_DESC1 empty=description;
    IDXGISwapChain1 *swap=NULL;
    IUnknown *object;
    void *out;
    int before=calls;
#define COMPOSE(d,s,r) table.CreateSwapChainForComposition(&actual,d,s,&output,r)
    /* the window lives as long as the swap chain */
    assert(COMPOSE(&device,&description,&swap)==S_OK && swap==&result && calls==before+1);
    assert(hidden_windows==1 && private_data && description.AlphaMode==DXGI_ALPHA_MODE_PREMULTIPLIED);
    object=(IUnknown *)private_data;
    assert(IUnknown_QueryInterface(object,&IID_IUnknown,&out)==S_OK && out==object && IUnknown_Release(object)==1);
    assert(IUnknown_QueryInterface(object,&IID_ID3D12Device,&out)==E_NOINTERFACE && !out);
    IDXGISwapChain1_Release(swap);assert(!hidden_windows && !hidden_closed);
    /* released on another thread: the window's own has to destroy it */
    assert(COMPOSE(&device,&description,&swap)==S_OK && hidden_windows==1);
    hidden_thread=2;IDXGISwapChain1_Release(swap);assert(!hidden_windows && hidden_closed==1);hidden_thread=1;
    /* nothing is left behind by a failure */
    assert(hidden_created==2 && swap_released==2);
    swap=(void *)1;assert(COMPOSE(NULL,&description,&swap)==DXGI_ERROR_INVALID_CALL && !swap);
    swap=(void *)1;assert(COMPOSE(&device,NULL,&swap)==DXGI_ERROR_INVALID_CALL && !swap);
    assert(COMPOSE(&device,&description,NULL)==DXGI_ERROR_INVALID_CALL);
    empty.Width=0;assert(COMPOSE(&device,&empty,&swap)==DXGI_ERROR_INVALID_CALL);
    empty.Width=1024;empty.Height=0;assert(COMPOSE(&device,&empty,&swap)==DXGI_ERROR_INVALID_CALL && hidden_created==2);
    hidden_fail=1;assert(COMPOSE(&device,&description,&swap)==HRESULT_FROM_WIN32(5) && !swap);hidden_fail=0;
    native_result=E_FAIL;assert(COMPOSE(&device,&description,&swap)==E_FAIL && !swap && !hidden_windows && hidden_created==3);native_result=S_OK;
    private_fail=1;swap=(void *)1;
    assert(COMPOSE(&device,&description,&swap)==E_FAIL && !swap && !hidden_windows && hidden_created==4 && swap_released==3);private_fail=0;
    puts("composition swap chains and their hidden windows: PASS");
}
/* cases from 12: the tiled resources cap, which must never fail the adapter */
static int check_tier(int test) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS options={0};
    UINT other=0;
    static const wchar_t *const off[]={L"",L"0",L"x",L"12"};
    if(test>=18) tier=off[test-18];
    else {tier=L"3";d3d12_failure=test-12;}
    assert(__wine_uwp_prepare_dxgi()==S_OK && table.CreateSwapChainForCoreWindow==create_for_core_window && !releases);
    assert(__wine_uwp_prepare_dxgi()==S_OK && !device_refs && protection==2);
    if(test!=12) {
        assert(device_table.CheckFeatureSupport==device_support && !core_table_changes);
        assert(d3d12_loads==(test<18 && d3d12_failure!=D3D12_NO_DLL));
        assert(d3d12_releases==(d3d12_failure==D3D12_NO_EXPORT || d3d12_failure==D3D12_NO_DEVICE));
        return 0;
    }
    assert(d3d12_loads==1 && !d3d12_releases && d3d12_pinned && core_table_changes==2);
#define SUPPORT(f,p,n) device_table.CheckFeatureSupport(&d3d12_device,f,p,n)
    assert(SUPPORT(D3D12_FEATURE_D3D12_OPTIONS,&options,sizeof(options))==S_OK && options.TiledResourcesTier==3 && options.other==9);
    native_tier=2;   /* a cap, not a claim */
    assert(SUPPORT(D3D12_FEATURE_D3D12_OPTIONS,&options,sizeof(options))==S_OK && options.TiledResourcesTier==2);
    assert(SUPPORT(D3D12_FEATURE_ARCHITECTURE,&other,sizeof(other))==S_OK && other==9);
    assert(SUPPORT(D3D12_FEATURE_D3D12_OPTIONS,NULL,0)==DXGI_ERROR_INVALID_CALL);
    puts("tiled resources tier capped: PASS");
    return 0;
}
int main(int argc,char **argv) {
    failure=atoi(argv[1]);core.lpVtbl=&core_table;
    if(failure>=12) {int test=failure;failure=0;return check_tier(test);}
    if(failure==11) {
        /* without composition swap chains the CoreWindow ones still work */
        assert(__wine_uwp_prepare_dxgi()==S_OK && table.CreateSwapChainForCoreWindow==create_for_core_window);
        assert(table.CreateSwapChainForComposition==stub_composition && pinned && !releases && !factory_refs && protection==2);
        return 0;
    }
    if(failure>=8) setting=failure==8?L"":failure==9?L"0":L"true";
    assert(table.CreateSwapChainForCoreWindow(&actual,&device,&core,&description,&output,NULL)==E_NOTIMPL);
    HRESULT hr=__wine_uwp_prepare_dxgi();
    if(failure>=8) {assert(hr==S_OK && !loads && table.CreateSwapChainForCoreWindow==stub_core);return 0;}
    if(failure) {
        assert(FAILED(hr) && table.CreateSwapChainForCoreWindow==stub_core && !factory_refs && protection==2);
        assert(releases==(failure==1?0:1));return 0;
    }
    assert(hr==S_OK && pinned && !releases && !factory_refs && protection==2);
    assert(__wine_uwp_prepare_dxgi()==S_OK && loads==1 && protect_calls==4 && !d3d12_loads);
    IDXGISwapChain1 *swap=NULL;
#define CALL(d,w,s,r) table.CreateSwapChainForCoreWindow(&actual,d,w,s,&output,r)
    assert(CALL(&device,&core,&description,&swap)==S_OK && swap==&result && calls==1 && core_refs==1);
    swap=NULL;assert(CALL(&device,&core,&description,&swap)==S_OK && calls==2);
    check_swapchain();
    swap=(void *)1;assert(CALL(NULL,&core,&description,&swap)==DXGI_ERROR_INVALID_CALL && !swap);
    swap=(void *)1;assert(CALL(&device,NULL,&description,&swap)==DXGI_ERROR_INVALID_CALL && !swap);
    swap=(void *)1;assert(CALL(&device,&core,NULL,&swap)==DXGI_ERROR_INVALID_CALL && !swap);
    assert(CALL(&device,&core,&description,NULL)==DXGI_ERROR_INVALID_CALL);
    query_fail=1;swap=(void *)1;assert(CALL(&device,&core,&description,&swap)==DXGI_ERROR_INVALID_CALL && !swap && core_refs==1);query_fail=0;
    handle_fail=1;assert(CALL(&device,&core,&description,&swap)==E_FAIL && !swap && core_refs==1);handle_fail=0;
    window=NULL;assert(CALL(&device,&core,&description,&swap)==DXGI_ERROR_INVALID_CALL && !swap && core_refs==1);window=(void *)0x1234;
    native_result=E_FAIL;assert(CALL(&device,&core,&description,&swap)==E_FAIL && !swap && core_refs==1 && calls==3);
    native_result=S_OK;check_composition();
    puts("routing, errors, reference balance and idempotent installation: PASS");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='dxgi-corewindow-') as directory:
    directory = Path(directory)
    (directory / 'test.c').write_text(prefix + source + suffix)
    subprocess.run(['clang', '-std=c11', '-O1', '-g', '-fsanitize=address,undefined',
                    str(directory / 'test.c'), '-o', str(directory / 'test')], check=True)
    for case in range(22):
        subprocess.run([str(directory / 'test'), str(case)], check=True)
print('8 failed installations and 3 disabled settings: PASS')
print('5 failed and 4 disabled tiled resources caps: PASS')
