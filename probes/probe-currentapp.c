/*
 * probe-currentapp [purchase TOKEN]: drives Windows.ApplicationModel.Store.CurrentApp as the package in
 * WINE_UWP_PACKAGE_FULL_NAME / WINE_UWP_PACKAGE_FAMILY_NAME (Wine's package identity comes from those), the way an
 * app's in-app purchase code does: LoadListingInformationAsync, GetAppReceiptAsync, LicenseInformation.ProductLicenses,
 * and with "purchase TOKEN" RequestProductPurchaseAsync(TOKEN) (ICurrentAppWithConsumables, PurchaseResults).
 *
 * No C runtime start-up (Wine's CRT objects do not link outside its build); build with clang against Wine's headers
 * and import libraries:
 *   W=~/src/wine-build
 *   clang --target=x86_64-windows -nostdinc -isystem ~/src/wine/include/msvcrt -I ~/src/wine/include -I $W/include \
 *       -c probes/probe-currentapp.c -o /tmp/pca.o
 *   clang --target=x86_64-windows -fuse-ld=lld -nostdlib /tmp/pca.o -o uwp-bin/build-probes/probe-currentapp.exe \
 *       -Wl,/subsystem:console -Wl,/entry:start $W/dlls/kernel32/x86_64-windows/libkernel32.a \
 *       $W/dlls/ucrtbase/x86_64-windows/libucrtbase.a $W/dlls/combase/x86_64-windows/libcombase.a
 */
#include <windows.h>
#include <stdio.h>
#include <winstring.h>
#include <roapi.h>

#define SLOT(obj, n, type) ((type)(*(void ***)(obj))[n])

static const GUID IID_ICurrentApp = {0xd52dc065,0xda3f,0x4685,{0x99,0x5e,0x9b,0x48,0x2e,0xb5,0xe6,0x03}};
static const GUID IID_ICurrentAppWithConsumables = {0x844e0071,0x9e4f,0x4f79,{0x99,0x5a,0x5f,0x91,0x17,0x2e,0x6c,0xef}};
static const GUID IID_IIterable_KVP_ProductLicense = {0xffe05002,0x6e65,0x5001,{0xa7,0x52,0x9b,0x27,0xed,0x3e,0x28,0x39}};
static const GUID IID_IAsyncInfo_ = {0x00000036,0x0000,0x0000,{0xc0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};

typedef HRESULT (WINAPI *get_ptr)( void *, void ** );
typedef HRESULT (WINAPI *get_str)( void *, HSTRING * );
typedef HRESULT (WINAPI *get_bool)( void *, boolean * );
typedef HRESULT (WINAPI *get_u4)( void *, UINT32 * );
typedef HRESULT (WINAPI *qi_fn)( void *, const GUID *, void ** );
typedef ULONG (WINAPI *release_fn)( void * );

static void release( void *obj ) { if (obj) SLOT( obj, 2, release_fn )( obj ); }

static void print_hstring( const char *prefix, HSTRING s )
{
    UINT32 len;
    const WCHAR *w = WindowsGetStringRawBuffer( s, &len );
    char *a = malloc( len * 3 + 1 );
    int n = WideCharToMultiByte( CP_UTF8, 0, w, len, a, len * 3, NULL, NULL );
    a[n] = 0;
    printf( "%s%s\n", prefix, a );
    free( a );
}

/* waits for an IAsyncOperation<T> and gets its result (slot 8) */
static HRESULT wait_op( void *op, void *result )
{
    void *info = NULL;
    INT32 status = 0;
    HRESULT error = S_OK;
    int i;

    if (FAILED(SLOT( op, 0, qi_fn )( op, &IID_IAsyncInfo_, &info ))) return E_NOINTERFACE;
    for (i = 0; i < 1200; i++)
    {
        SLOT( info, 7, HRESULT (WINAPI *)(void *, INT32 *) )( info, &status );
        if (status) break;
        Sleep( 100 );
    }
    SLOT( info, 8, HRESULT (WINAPI *)(void *, HRESULT *) )( info, &error );
    release( info );
    if (status != 1) return status ? error : E_PENDING;
    return SLOT( op, 8, HRESULT (WINAPI *)(void *, void *) )( op, result );
}

void __cdecl start( void )
{
    char *cmd = GetCommandLineA(), *purchase = NULL;
    void *app = NULL, *li = NULL, *map = NULL, *iterable = NULL, *it = NULL, *op = NULL, *listing = NULL, *listings = NULL;
    HSTRING class, s = NULL;
    boolean has = FALSE;
    UINT32 size = 0;
    HRESULT hr;

    if ((purchase = strstr( cmd, " purchase " ))) purchase += strlen( " purchase " );
    RoInitialize( RO_INIT_MULTITHREADED );
    WindowsCreateString( L"Windows.ApplicationModel.Store.CurrentApp", 41, &class );
    hr = RoGetActivationFactory( class, &IID_ICurrentApp, &app );
    printf( "CurrentApp factory -> %#lx\n", hr );
    if (FAILED(hr)) ExitProcess( 1 );

    /* what PokerAlfie (Plugin.InAppBilling) does first: the listing, then the app receipt */
    hr = SLOT( app, 11, get_ptr )( app, &op );
    if (SUCCEEDED(hr)) hr = wait_op( op, &listing );
    printf( "LoadListingInformationAsync -> %#lx\n", hr );
    release( op );
    op = NULL;
    if (SUCCEEDED(hr))
    {
        SLOT( listing, 10, get_str )( listing, &s );
        print_hstring( "  Name: ", s );
        WindowsDeleteString( s );
        SLOT( listing, 8, get_ptr )( listing, &listings );
        SLOT( listings, 7, get_u4 )( listings, &size );
        printf( "  ProductListings: %u\n", size );
        release( listings );
        release( listing );
    }

    hr = SLOT( app, 12, get_ptr )( app, &op );
    if (SUCCEEDED(hr)) hr = wait_op( op, &s );
    printf( "GetAppReceiptAsync -> %#lx\n", hr );
    if (SUCCEEDED(hr)) print_hstring( "  ", s );
    WindowsDeleteString( s );
    release( op );
    op = NULL;

    /* LicenseInformation.ProductLicenses, every pair */
    SLOT( app, 6, get_ptr )( app, &li );
    SLOT( li, 6, get_ptr )( li, &map );
    SLOT( map, 7, get_u4 )( map, &size );
    printf( "ProductLicenses: %u\n", size );
    SLOT( map, 0, qi_fn )( map, &IID_IIterable_KVP_ProductLicense, &iterable );
    SLOT( iterable, 6, get_ptr )( iterable, &it );
    SLOT( it, 7, get_bool )( it, &has );
    while (has)
    {
        void *pair = NULL, *licence = NULL;
        boolean active = FALSE;
        HSTRING key = NULL;

        SLOT( it, 6, get_ptr )( it, &pair );
        SLOT( pair, 6, get_str )( pair, &key );
        SLOT( pair, 7, get_ptr )( pair, &licence );
        SLOT( licence, 7, get_bool )( licence, &active );
        printf( "  IsActive=%d ", active );
        print_hstring( "", key );
        WindowsDeleteString( key );
        release( licence );
        release( pair );
        SLOT( it, 8, get_bool )( it, &has );
    }
    release( it );
    release( iterable );
    release( map );
    release( li );

    if (purchase && *purchase)
    {
        void *consumables = NULL, *results = NULL;
        INT32 status = -1;
        WCHAR token[256];
        HSTRING t;

        MultiByteToWideChar( CP_UTF8, 0, purchase, -1, token, sizeof(token) / sizeof(token[0]) );
        WindowsCreateString( token, lstrlenW( token ), &t );
        SLOT( app, 0, qi_fn )( app, &IID_ICurrentAppWithConsumables, &consumables );
        hr = SLOT( consumables, 7, HRESULT (WINAPI *)(void *, HSTRING, void **) )( consumables, t, &op );
        if (SUCCEEDED(hr)) hr = wait_op( op, &results );
        printf( "RequestProductPurchaseAsync(%s) -> %#lx\n", purchase, hr );
        if (SUCCEEDED(hr))
        {
            SLOT( results, 6, HRESULT (WINAPI *)(void *, INT32 *) )( results, &status );
            printf( "  Status: %d (0 Succeeded, 1 AlreadyPurchased, 2 NotFulfilled, 3 NotPurchased)\n", status );
            SLOT( results, 8, get_str )( results, &s );
            print_hstring( "  ReceiptXml: ", s );
            WindowsDeleteString( s );
            release( results );
        }
        release( op );
        release( consumables );
        WindowsDeleteString( t );
    }
    release( app );
    fflush( stdout );
    ExitProcess( 0 );
}
