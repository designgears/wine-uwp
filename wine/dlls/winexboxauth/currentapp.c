/*
 * Windows.ApplicationModel.Store.CurrentApp: the legacy Store licensing API, answered from the account's purchases
 *
 * Copyright 2026 wine-uwp contributors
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

/*
 * Windows' own CurrentApp (Windows.ApplicationModel.Store.dll) asks the licence services (ClipSVC, LicenseManager and
 * the Store broker), none of which a prefix has, so every call failed (0x80070032, ERROR_NOT_SUPPORTED) and an app's
 * in-app purchases looked unbought. This answers it from the same places the Store does:
 *   - the public catalogue: the app's Store id and legacy AppId from its package family name
 *     (displaycatalog.mp.microsoft.com lookup), its add-ons (storeedgefd.dsx.mp.microsoft.com .../addons) and each
 *     add-on's InAppOfferToken (displaycatalog details), which is the product id this API knows add-ons by;
 *   - the signed-in Microsoft account's collections (collections.mp.microsoft.com, main.c's collections_query) for
 *     which of those add-ons it owns. Nothing is assumed owned that the account does not own.
 * LicenseInformation is read synchronously, usually at start-up, so the last answer is kept per app in xboxauth.bin
 * ("currentapp:<family>") and refreshed in the background; LicenseChanged fires when the refresh changes it. With no
 * kept answer, the first read waits for the refresh (at most CA_FIRST_WAIT_MS). With nobody signed in, every add-on
 * is inactive, and a purchase request (an app's "buy" or "restore" button) starts the browser sign-in, then asks
 * again: an add-on the account owns then reports AlreadyPurchased and becomes active.
 *
 * Buying is not possible here: an add-on the account does not own reports NotPurchased. The app licence itself is the
 * one StoreContext's stand-in reports (active, not a trial), the user having installed the app. Receipts are built
 * from the collections answer and are unsigned: Microsoft's signature cannot be produced here, so an app that checks
 * it will reject them.
 *
 * Slots (Windows.Foundation.UniversalApiContract.winmd): ICurrentApp {d52dc065} 6 LicenseInformation 7 LinkUri 8 AppId
 *   9 RequestAppPurchaseAsync 10 RequestProductPurchaseAsync(id, receipt) 11 LoadListingInformationAsync
 *   12 GetAppReceiptAsync 13 GetProductReceiptAsync; ICurrentAppWithConsumables {844e0071} 6 ReportConsumableFulfillment
 *   7 RequestProductPurchaseAsync(id) 8 (id, offer, display properties) 9 GetUnfulfilledConsumablesAsync;
 *   ICurrentAppStaticsWithFiltering {d36d6542} 6 ..ByProductIdsAsync 7 ..ByKeywordsAsync 8 ReportProductFulfillment;
 *   ICurrentApp2Statics {df4e6e2d} 6 GetCustomerPurchaseIdAsync 7 GetCustomerCollectionsIdAsync.
 * Parameterised IIDs from piid.py --signature (controls: IAsyncOperation<String> 3e1fe603, IIterable<String> e2fcc7c1).
 */

#include "private.h"

WINE_DEFAULT_DEBUG_CHANNEL(xboxauth);

LONG WINAPI GetCurrentPackageFamilyName( UINT32 *length, WCHAR *name );

static const GUID IID_ICurrentApp = {0xd52dc065,0xda3f,0x4685,{0x99,0x5e,0x9b,0x48,0x2e,0xb5,0xe6,0x03}};
static const GUID IID_ICurrentAppWithConsumables = {0x844e0071,0x9e4f,0x4f79,{0x99,0x5a,0x5f,0x91,0x17,0x2e,0x6c,0xef}};
static const GUID IID_ICurrentAppStaticsWithFiltering = {0xd36d6542,0x9085,0x438e,{0x97,0xba,0xa2,0x5c,0x97,0x6b,0xe2,0xfd}};
static const GUID IID_ICurrentApp2Statics = {0xdf4e6e2d,0x3171,0x4ad3,{0x86,0x14,0x2c,0x61,0x24,0x43,0x73,0xcb}};
static const GUID IID_ILicenseInformation = {0x8eb7dc30,0xf170,0x4ed5,{0x8e,0x21,0x15,0x16,0xda,0x3f,0xd3,0x67}};
static const GUID IID_IProductLicense = {0x363308c7,0x2bcf,0x4c0e,{0x8f,0x2f,0xe8,0x08,0xaa,0xa8,0xf9,0x9d}};
static const GUID IID_IProductLicenseWithFulfillment = {0xfc535c8a,0xf667,0x40f3,{0xba,0x3c,0x04,0x5a,0x63,0xab,0xb3,0xac}};
static const GUID IID_IListingInformation = {0x588b4abf,0xbc74,0x4383,{0xb7,0x8c,0x99,0x60,0x63,0x23,0xde,0xce}};
static const GUID IID_IListingInformation2 = {0xc0fd2c1d,0xb30e,0x4384,{0x84,0xea,0x72,0xfe,0xfa,0x82,0x22,0x3e}};
static const GUID IID_IProductListing = {0x45a7d6ad,0xc750,0x4d9c,{0x94,0x7c,0xb0,0x0d,0xcb,0xf9,0xe9,0xc2}};
static const GUID IID_IProductListingWithMetadata = {0x124da567,0x23f8,0x423e,{0x95,0x32,0x18,0x99,0x43,0xc4,0x0a,0xce}};
static const GUID IID_IProductListing2 = {0xf89e290f,0x73fe,0x494d,{0xa9,0x39,0x08,0xa9,0xb2,0x49,0x5a,0xbe}};
static const GUID IID_IProductListingWithConsumables = {0xeb9e9790,0x8f6b,0x481f,{0x93,0xa7,0x5c,0x3a,0x63,0x06,0x81,0x49}};
static const GUID IID_IPurchaseResults = {0xed50b37e,0x8656,0x4f65,{0xb8,0xc8,0xac,0x7e,0x0c,0xb1,0xa1,0xc2}};

static const GUID IID_IAsyncOperation_String = {0x3e1fe603,0xf897,0x5263,{0xb3,0x28,0x08,0x06,0x42,0x6b,0x8a,0x79}};
static const GUID IID_IAsyncOperation_ListingInformation = {0x161600f7,0x6d4f,0x500d,{0x93,0xa8,0x09,0xad,0x6b,0x5a,0xc4,0xab}};
static const GUID IID_IAsyncOperation_PurchaseResults = {0x241f6b10,0x6af6,0x5164,{0x85,0xeb,0xba,0xe6,0xbd,0xae,0x0b,0xe8}};
static const GUID IID_IAsyncOperation_FulfillmentResult = {0x5c8531ac,0x5d8d,0x5e07,{0xb6,0xee,0x7c,0xab,0x96,0x93,0x0e,0x8a}};
static const GUID IID_IAsyncOperation_VectorView_Unfulfilled = {0xf1cd679a,0x3a8f,0x5e1b,{0x82,0xf1,0xf2,0xfd,0x09,0x16,0xca,0x3f}};
static const GUID IID_IVectorView_Unfulfilled = {0xf0ae5962,0xe039,0x5105,{0xbc,0xc5,0x9b,0x55,0x2f,0x13,0xb1,0x02}};
static const GUID IID_IIterable_Unfulfilled = {0x2f4d1483,0xdd86,0x5fdb,{0x8c,0x44,0x06,0xc9,0x88,0x44,0xbf,0x3d}};
static const GUID IID_IIterator_Unfulfilled = {0xcb77cf2e,0xef57,0x5256,{0x97,0x53,0x21,0x4b,0xaa,0xda,0x23,0x01}};
static const GUID IID_IMapView_ProductLicense = {0xd6434f65,0xdd84,0x534c,{0xb5,0x79,0xcc,0x10,0xd6,0x9e,0xc3,0x0a}};
static const GUID IID_IKeyValuePair_ProductLicense = {0xff71c38c,0x3e6e,0x5e60,{0x99,0x4b,0x92,0x01,0x43,0x6d,0xee,0xd1}};
static const GUID IID_IIterable_KVP_ProductLicense = {0xffe05002,0x6e65,0x5001,{0xa7,0x52,0x9b,0x27,0xed,0x3e,0x28,0x39}};
static const GUID IID_IIterator_KVP_ProductLicense = {0x3f3c06e6,0x593f,0x557a,{0x8e,0x3c,0x45,0x51,0x3a,0xc0,0x1f,0x7c}};
static const GUID IID_IMapView_ProductListing = {0x3206de83,0xefbe,0x5791,{0xa4,0x87,0x2a,0xc9,0x74,0x20,0x6e,0xc6}};
static const GUID IID_IKeyValuePair_ProductListing = {0x61a02c5d,0x4007,0x573e,{0x8a,0x01,0x02,0x59,0x71,0x49,0x27,0xdf}};
static const GUID IID_IIterable_KVP_ProductListing = {0x3a7d9a2f,0x2a82,0x59f8,{0xbd,0x7c,0xd6,0x91,0xca,0x16,0x98,0x63}};
static const GUID IID_IIterator_KVP_ProductListing = {0x142a6937,0x1ae1,0x5aad,{0x8a,0xda,0x9a,0x8e,0xe0,0x34,0xe4,0xeb}};
/* the pairs' own vector view is never handed out; only its IIterable is */
static const GUID IID_pairs_view_unused = {0x6c1f3f0e,0x8a0b,0x4d5e,{0x9b,0x8c,0x52,0x77,0x69,0x6e,0x65,0x00}};

static const GUID IID_IUriRuntimeClassFactory_ = {0x44a9796f,0x723e,0x4fdf,{0xa2,0x18,0x03,0x3e,0x75,0xb0,0xc0,0x84}};

enum { PRODUCT_UNKNOWN, PRODUCT_DURABLE, PRODUCT_CONSUMABLE };
enum { PURCHASE_SUCCEEDED, PURCHASE_ALREADY_PURCHASED, PURCHASE_NOT_FULFILLED, PURCHASE_NOT_PURCHASED };
enum { FULFILLMENT_SUCCEEDED, FULFILLMENT_NOTHING_TO_FULFILL };

#define CA_FIRST_WAIT_MS 15000

struct addon
{
    char *id;                   /* the Store id, 9P... */
    char *token;                /* InAppOfferToken: this API's product id */
    char *name, *description, *price, *currency, *tag;
    int type;
    BOOL owned;
    char *acquired;             /* from the collections answer, for receipts */
    char *order;
};

struct app_state
{
    SRWLOCK lock;
    char family[256];
    char *store_id, *app_id, *name, *description, *price, *currency, *market, *locale;
    UINT32 age;
    struct addon *addons;
    unsigned count;
    BOOL has_addons;            /* the catalogue says the app has add-ons, listed or not */
    BOOL known;                 /* the add-on list is known (kept or fetched) */
    BOOL catalogue_loaded;      /* fetched from the catalogue in this process */
    BOOL ownership_checked;     /* collections answered in this process */
    HANDLE refreshed;           /* set after the first background refresh */
    struct events license_changed;
};

static struct app_state app = { SRWLOCK_INIT };
static CRITICAL_SECTION refresh_cs;
static CRITICAL_SECTION_DEBUG refresh_cs_debug =
{
    0, 0, &refresh_cs,
    { &refresh_cs_debug.ProcessLocksList, &refresh_cs_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": refresh_cs") }
};
static CRITICAL_SECTION refresh_cs = { &refresh_cs_debug, -1, 0, 0, 0, 0 };

static void addon_free( struct addon *a )
{
    free( a->id );
    free( a->token );
    free( a->name );
    free( a->description );
    free( a->price );
    free( a->currency );
    free( a->tag );
    free( a->acquired );
    free( a->order );
}

static void addons_free( struct addon *addons, unsigned count )
{
    unsigned i;
    for (i = 0; i < count; i++) addon_free( &addons[i] );
    free( addons );
}

static void str_replace( char **dst, const char *src )
{
    free( *dst );
    *dst = str_dup( S(src) );
}

/* the date a durable add-on never expires: 9999-12-31T23:59:59Z, in 100 ns units since 1601 */
static INT64 forever( void )
{
    SYSTEMTIME st = { 9999, 12, 5, 31, 23, 59, 59, 0 };
    FILETIME ft;

    if (!SystemTimeToFileTime( &st, &ft )) return 0x7fffffffffffffffll;
    return ((INT64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

static int product_type( const char *s )
{
    if (!_stricmp( S(s), "Durable" )) return PRODUCT_DURABLE;
    if (!_stricmp( S(s), "Consumable" ) || !_stricmp( S(s), "UnmanagedConsumable" )) return PRODUCT_CONSUMABLE;
    return PRODUCT_UNKNOWN;
}

/* ---- the kept answer: "puid storeid appid|id type owned token|..." ----
 * One per app, in xboxauth.bin. Empty fields are "-"; the token is last, with '%' and '|' escaped (%25, %7C): a
 * publisher's offer token may contain spaces. The owned flags are the account's (puid): another account, or nobody,
 * starts from none until collections answers for it. */

static char *keep_key( void )
{
    return strf( "currentapp:%s", app.family );
}

static char *current_puid( void )
{
    char *puid = account_field( &account.puid );

    if (!puid || !*puid)
    {
        free( puid );
        puid = store_get( "puid" );
    }
    return puid;
}

static void keep_save( void )
{
    struct buf b = {0};
    char *key = keep_key(), *puid = current_puid();
    const char *t;
    unsigned i;

    AcquireSRWLockShared( &app.lock );
    buf_printf( &b, "%s %s %s", puid && *puid ? puid : "-", app.store_id && *app.store_id ? app.store_id : "-",
                app.app_id && *app.app_id ? app.app_id : "-" );
    for (i = 0; i < app.count; i++)
    {
        buf_printf( &b, "|%s %d %d ", app.addons[i].id, app.addons[i].type, app.addons[i].owned );
        for (t = app.addons[i].token; *t; t++)
        {
            if (*t == '%') buf_add( &b, "%25" );
            else if (*t == '|') buf_add( &b, "%7C" );
            else buf_addc( &b, *t );
        }
    }
    ReleaseSRWLockShared( &app.lock );
    store_update( key, buf_str( &b ), NULL );
    buf_free( &b );
    free( puid );
    free( key );
}

static char *unescape_token( const char *s )
{
    char *out = malloc( strlen( s ) + 1 ), *o = out;

    if (!out) return NULL;
    while (*s)
    {
        if (!strncmp( s, "%25", 3 )) { *o++ = '%'; s += 3; }
        else if (!strncmp( s, "%7C", 3 )) { *o++ = '|'; s += 3; }
        else *o++ = *s++;
    }
    *o = 0;
    return out;
}

static void keep_load( void )
{
    char *key = keep_key(), *kept = store_get( key ), *puid = current_puid(), *p, *next;
    char kept_puid[64] = "", store_id[64] = "", app_id[64] = "";
    struct addon *addons = NULL;
    unsigned count = 0;
    BOOL same_account;

    free( key );
    if (!kept || !*kept)
    {
        free( kept );
        free( puid );
        return;
    }
    if ((next = strchr( kept, '|' ))) *next++ = 0;
    if (sscanf( kept, "%63s %63s %63s", kept_puid, store_id, app_id ) != 3)
    {
        TRACE( "CurrentApp: ignoring a kept answer in an older format\n" );
        str_wipe_free( kept );
        free( puid );
        return;
    }
    same_account = puid && *puid && !strcmp( kept_puid, puid );
    free( puid );
    for (p = next; p && *p; p = next)
    {
        char id[64];
        int type, owned, used = 0;
        void *grown;

        if ((next = strchr( p, '|' ))) *next++ = 0;
        if (sscanf( p, "%63s %d %d %n", id, &type, &owned, &used ) != 3 || !used || !p[used]) continue;
        if (!(grown = realloc( addons, (count + 1) * sizeof(*addons) ))) break;
        addons = grown;
        memset( &addons[count], 0, sizeof(*addons) );
        addons[count].id = str_dup( id );
        addons[count].token = unescape_token( p + used );
        addons[count].type = type;
        addons[count].owned = owned && same_account;
        count++;
    }
    AcquireSRWLockExclusive( &app.lock );
    str_replace( &app.store_id, strcmp( store_id, "-" ) ? store_id : "" );
    str_replace( &app.app_id, strcmp( app_id, "-" ) ? app_id : "" );
    addons_free( app.addons, app.count );
    app.addons = addons;
    app.count = count;
    app.known = TRUE;
    ReleaseSRWLockExclusive( &app.lock );
    TRACE( "CurrentApp: kept answer for %s: %u add-ons%s\n", debugstr_a(app.family), count,
           same_account ? "" : ", for another account or nobody: none owned" );
    str_wipe_free( kept );
}

/* ---- the catalogue ---- */

static struct json *get_json( const char *url )
{
    struct buf resp = {0};
    struct json *j = NULL;
    DWORD status = http_request( L"GET", url, "Accept: application/json\r\n", NULL, 0, &resp );

    if (status == 200) j = json_parse( resp.p, resp.n );
    else TRACE( "CurrentApp: %s: HTTP %lu\n", debugstr_a(url), status );
    buf_free( &resp );
    return j;
}

static void market_and_locale( char *market, char *locale )
{
    WCHAR geo[16], loc[LOCALE_NAME_MAX_LENGTH];

    strcpy( market, "US" );
    strcpy( locale, "en-US" );
    if (GetUserDefaultGeoName( geo, ARRAY_SIZE(geo) ) == 3 && geo[0] < 0x80 && geo[1] < 0x80)
    {
        market[0] = toupper( geo[0] );
        market[1] = toupper( geo[1] );
    }
    if (GetUserDefaultLocaleName( loc, ARRAY_SIZE(loc) ))
    {
        char *l = narrow( loc, wcslen( loc ) );
        if (l && *l && strlen( l ) < 32) strcpy( locale, l );
        free( l );
    }
}

/* the app's Store id, legacy AppId, listing and add-ons; FALSE when the catalogue could not be asked */
static BOOL catalogue_load( void )
{
    char market[8], locale[32], *url;
    const struct json *product, *ids, *props, *list;
    struct json *j;
    struct addon *addons = NULL;
    unsigned count = 0, i;
    char *store_id = NULL, *app_id = NULL, *name = NULL, *description = NULL, *price = NULL, *currency = NULL;
    UINT32 age = 0;
    BOOL has_addons;

    market_and_locale( market, locale );
    url = strf( "https://displaycatalog.mp.microsoft.com/v7.0/products/lookup?alternateId=PackageFamilyName&value=%s"
                "&market=%s&languages=%s,neutral&fieldsTemplate=details", app.family, market, locale );
    j = get_json( url );
    free( url );
    if (!j) return FALSE;
    product = json_at( json_get( j, "Products" ), 0 );
    store_id = str_dup( json_str( json_get( product, "ProductId" ) ) );
    ids = json_get( product, "AlternateIds" );
    for (i = 0; i < json_count( ids ); i++)
        if (!strcmp( json_str( json_get( json_at( ids, i ), "IdType" ) ), "LegacyWindowsStoreProductId" ))
            app_id = str_dup( json_str( json_get( json_at( ids, i ), "Value" ) ) );
    age = json_get( json_at( json_get( product, "MarketProperties" ), 0 ), "MinimumUserAge" )->number;
    has_addons = json_get( json_get( product, "Properties" ), "HasAddOns" )->boolean;
    json_free( j );
    if (!store_id || !*store_id)
    {
        TRACE( "CurrentApp: %s is not in the Store catalogue\n", debugstr_a(app.family) );
        free( store_id );
        free( app_id );
        return FALSE;
    }

    /* the storefront: the listing as the Store shows it (formatted prices), and the add-ons */
    url = strf( "https://storeedgefd.dsx.mp.microsoft.com/v9.0/products/%s?market=%s&locale=%s&deviceFamily=Windows.Desktop",
                store_id, market, locale );
    if ((j = get_json( url )))
    {
        const struct json *p = json_get( j, "Payload" );
        name = str_dup( json_str( json_get( p, "Title" ) ) );
        description = str_dup( json_str( json_get( p, "Description" ) ) );
        price = str_dup( json_str( json_get( p, "DisplayPrice" ) ) );
        currency = str_dup( json_str( json_get( p, "CurrencyCode" ) ) );
        json_free( j );
    }
    free( url );
    url = strf( "https://storeedgefd.dsx.mp.microsoft.com/v9.0/products/%s/addons?market=%s&locale=%s"
                "&deviceFamily=Windows.Desktop", store_id, market, locale );
    j = get_json( url );
    free( url );
    if (!j)
    {
        free( store_id ); free( app_id ); free( name ); free( description ); free( price ); free( currency );
        return FALSE;
    }
    list = json_get( json_get( j, "Payload" ), "AddOns" );
    if (json_count( list ) && (addons = calloc( json_count( list ), sizeof(*addons) )))
    {
        for (i = 0; i < json_count( list ); i++)
        {
            const struct json *a = json_at( list, i );
            struct addon *d = &addons[count];
            if (!*json_str( json_get( a, "ProductId" ) )) continue;
            d->id = str_dup( json_str( json_get( a, "ProductId" ) ) );
            d->name = str_dup( json_str( json_get( a, "Title" ) ) );
            d->description = str_dup( json_str( json_get( a, "Description" ) ) );
            d->price = str_dup( json_str( json_get( a, "DisplayPrice" ) ) );
            d->currency = str_dup( json_str( json_get( json_at( json_get( a, "Skus" ), 0 ), "CurrencyCode" ) ) );
            d->tag = str_dup( json_str( json_get( a, "Tag" ) ) );
            d->type = product_type( json_str( json_get( a, "ProductType" ) ) );
            count++;
        }
    }
    json_free( j );

    /* the offer tokens, from the catalogue's details of the add-ons, twenty at a time */
    for (i = 0; i < count; i += 20)
    {
        struct buf ids_list = {0};
        const struct json *products;
        unsigned k, n;

        for (k = i; k < count && k < i + 20; k++) buf_printf( &ids_list, "%s%s", k > i ? "," : "", addons[k].id );
        url = strf( "https://displaycatalog.mp.microsoft.com/v7.0/products?bigIds=%s&market=%s&languages=%s,neutral"
                    "&fieldsTemplate=details", buf_str( &ids_list ), market, locale );
        buf_free( &ids_list );
        j = get_json( url );
        free( url );
        products = json_get( j, "Products" );
        for (n = 0; n < json_count( products ); n++)
        {
            const struct json *p = json_at( products, n );
            const char *id = json_str( json_get( p, "ProductId" ) );
            props = json_get( p, "Properties" );
            for (k = 0; k < count; k++)
                if (!strcmp( addons[k].id, id )) str_replace( &addons[k].token, json_str( json_get( props, "InAppOfferToken" ) ) );
        }
        json_free( j );
    }
    /* an add-on without a token cannot be named through this API */
    for (i = 0; i < count; )
    {
        if (addons[i].token && *addons[i].token) { i++; continue; }
        TRACE( "CurrentApp: add-on %s has no InAppOfferToken\n", debugstr_a(addons[i].id) );
        addon_free( &addons[i] );
        memmove( addons + i, addons + i + 1, (--count - i) * sizeof(*addons) );
    }

    AcquireSRWLockExclusive( &app.lock );
    /* keep what the account owned until collections says otherwise */
    for (i = 0; i < count; i++)
    {
        unsigned k;
        for (k = 0; k < app.count; k++) if (!strcmp( app.addons[k].id, addons[i].id )) addons[i].owned = app.addons[k].owned;
    }
    addons_free( app.addons, app.count );
    app.addons = addons;
    app.count = count;
    str_replace( &app.store_id, store_id );
    if (app_id) str_replace( &app.app_id, app_id );
    str_replace( &app.name, name );
    str_replace( &app.description, description );
    str_replace( &app.price, price );
    str_replace( &app.currency, currency );
    str_replace( &app.market, market );
    str_replace( &app.locale, locale );
    app.age = age;
    app.has_addons = has_addons;
    app.known = TRUE;
    app.catalogue_loaded = TRUE;
    ReleaseSRWLockExclusive( &app.lock );
    TRACE( "CurrentApp: %s is %s, %u add-ons\n", debugstr_a(app.family), debugstr_a(store_id), count );
    free( store_id ); free( app_id ); free( name ); free( description ); free( price ); free( currency );
    return TRUE;
}

/* ---- ownership ---- */

/* an item of the account's collection that may be one of this app's add-ons */
struct owned_item
{
    char *id, *token, *acquired, *order;
    int type;
};

static void owned_items_free( struct owned_item *items, unsigned count )
{
    unsigned i;
    for (i = 0; i < count; i++)
    {
        free( items[i].id );
        free( items[i].token );
        free( items[i].acquired );
        free( items[i].order );
    }
    free( items );
}

/* The account's add-on items, every page. The service ignores parentProductId and productTypes in this request, and
 * selecting by productSkuIds would miss an add-on the storefront no longer lists (retired, or never sold there), so
 * this reads the whole collection and keeps the items an app could name: durables and consumables with an offer
 * token. */
static HRESULT collection_addon_items( struct owned_item **out, unsigned *out_count )
{
    struct owned_item *items = NULL;
    unsigned count = 0, page, i;
    char *continuation = NULL;
    HRESULT hr = S_OK;

    for (page = 0; page < 50; page++)
    {
        const struct json *list;
        char *filter, *cont = continuation ? json_escape( continuation ) : NULL;
        struct json *j;

        filter = strf( "%s%s%s\"maxPageSize\":100,\"market\":\"US\",\"validityType\":\"Valid\"",
                       cont ? "\"continuationToken\":\"" : "", cont ? cont : "", cont ? "\"," : "" );
        free( cont );
        /* a licence request, as ClipSVC's is on Windows: it may register this prefix's Store device */
        hr = collections_query( filter, TRUE, &j );
        free( filter );
        if (FAILED(hr)) break;
        list = json_get( j, "items" );
        for (i = 0; i < json_count( list ); i++)
        {
            const struct json *item = json_at( list, i );
            const char *token = json_str( json_get( item, "inAppOfferToken" ) );
            int type = product_type( json_str( json_get( item, "productKind" ) ) );
            struct owned_item *grown;

            if (!*token || type == PRODUCT_UNKNOWN) continue;
            if (!(grown = realloc( items, (count + 1) * sizeof(*items) ))) break;
            items = grown;
            items[count].id = str_dup( json_str( json_get( item, "productId" ) ) );
            items[count].token = str_dup( token );
            items[count].acquired = str_dup( json_str( json_get( item, "acquiredDate" ) ) );
            items[count].order = str_dup( *json_str( json_get( item, "orderId" ) ) ? json_str( json_get( item, "orderId" ) )
                                                                                   : json_str( json_get( item, "itemId" ) ) );
            items[count].type = type;
            count++;
        }
        free( continuation );
        continuation = *json_str( json_get( j, "continuationToken" ) ) ? str_dup( json_str( json_get( j, "continuationToken" ) ) )
                                                                       : NULL;
        json_free( j );
        if (!continuation) break;
    }
    free( continuation );
    if (FAILED(hr))
    {
        owned_items_free( items, count );
        return hr;
    }
    TRACE( "CurrentApp: the account has %u add-on items\n", count );
    *out = items;
    *out_count = count;
    return S_OK;
}

/* Of the owned items not in the storefront's list, which belong to this app (the catalogue's addOnParent)?
 * Those are added as add-ons: the account owns them whether or not they are still sold. */
static void add_unlisted_addons( struct owned_item *items, unsigned count, const char *store_id )
{
    char market[8], locale[32];
    unsigned i, k, n;

    market_and_locale( market, locale );
    for (i = 0; i < count; i += 20)
    {
        struct buf ids = {0};
        const struct json *products;
        struct json *j;
        char *url;

        for (k = i; k < count && k < i + 20; k++)
        {
            BOOL listed = FALSE;
            unsigned a;
            AcquireSRWLockShared( &app.lock );
            for (a = 0; a < app.count; a++) if (!_stricmp( app.addons[a].id, items[k].id )) listed = TRUE;
            ReleaseSRWLockShared( &app.lock );
            if (!listed) buf_printf( &ids, "%s%s", ids.n ? "," : "", items[k].id );
        }
        if (!ids.n)
        {
            buf_free( &ids );
            continue;
        }
        url = strf( "https://displaycatalog.mp.microsoft.com/v7.0/products?bigIds=%s&market=%s&languages=%s,neutral"
                    "&fieldsTemplate=details", buf_str( &ids ), market, locale );
        buf_free( &ids );
        j = get_json( url );
        free( url );
        products = json_get( j, "Products" );
        for (n = 0; n < json_count( products ); n++)
        {
            const struct json *p = json_at( products, n ), *related, *lp;
            const char *id = json_str( json_get( p, "ProductId" ) );
            struct owned_item *it = NULL;
            struct addon *grown;
            BOOL ours = FALSE;
            unsigned r;

            related = json_get( json_at( json_get( p, "MarketProperties" ), 0 ), "RelatedProducts" );
            for (r = 0; r < json_count( related ); r++)
            {
                const struct json *rel = json_at( related, r );
                if (!strcmp( json_str( json_get( rel, "RelationshipType" ) ), "addOnParent" ) &&
                    !_stricmp( json_str( json_get( rel, "RelatedProductId" ) ), store_id ))
                    ours = TRUE;
            }
            for (k = i; k < count && k < i + 20; k++) if (!_stricmp( items[k].id, id )) it = &items[k];
            if (!ours || !it) continue;
            lp = json_at( json_get( p, "LocalizedProperties" ), 0 );
            AcquireSRWLockExclusive( &app.lock );
            if ((grown = realloc( app.addons, (app.count + 1) * sizeof(*app.addons) )))
            {
                struct addon *a = &grown[app.count++];
                app.addons = grown;
                memset( a, 0, sizeof(*a) );
                a->id = str_dup( id );
                a->token = str_dup( it->token );
                a->name = str_dup( json_str( json_get( lp, "ProductTitle" ) ) );
                a->description = str_dup( json_str( json_get( lp, "ShortDescription" ) ) );
                a->price = str_dup( "" );
                a->currency = str_dup( "" );
                a->tag = str_dup( "" );
                a->type = it->type;
                TRACE( "CurrentApp: %s (%s) is not listed in the Store any more; the account owns it\n",
                       debugstr_a(a->token), a->id );
            }
            ReleaseSRWLockExclusive( &app.lock );
        }
        json_free( j );
    }
}

/* Which add-ons the account owns. S_OK when collections answered; *changed when that changed an add-on's state.
 * Matching is by Store id only: an offer token is chosen by each publisher and need not be unique across apps. */
static HRESULT ownership_check( BOOL *changed )
{
    struct owned_item *items;
    unsigned i, k, count;
    char *store_id;
    BOOL has_addons;
    HRESULT hr;

    *changed = FALSE;
    AcquireSRWLockShared( &app.lock );
    has_addons = app.count || app.has_addons;
    store_id = str_dup( S(app.store_id) );
    ReleaseSRWLockShared( &app.lock );
    /* nothing to own: never register a device for an app without add-ons */
    if (!has_addons || !*store_id)
    {
        free( store_id );
        return S_OK;
    }
    if (FAILED(hr = collection_addon_items( &items, &count )))
    {
        TRACE( "CurrentApp: collections not asked: %#lx\n", hr );
        free( store_id );
        return hr;
    }
    add_unlisted_addons( items, count, store_id );
    free( store_id );

    AcquireSRWLockExclusive( &app.lock );
    for (k = 0; k < app.count; k++)
    {
        struct addon *a = &app.addons[k];
        BOOL owned = FALSE;

        for (i = 0; i < count; i++)
        {
            if (_stricmp( a->id, items[i].id )) continue;
            owned = TRUE;
            free( a->acquired );
            free( a->order );
            a->acquired = str_dup( items[i].acquired );
            a->order = str_dup( items[i].order );
        }
        if (a->owned != owned) *changed = TRUE;
        a->owned = owned;
        TRACE( "CurrentApp: %s (%s) %s\n", debugstr_a(a->token), a->id, owned ? "owned" : "not owned" );
    }
    app.ownership_checked = TRUE;
    ReleaseSRWLockExclusive( &app.lock );
    owned_items_free( items, count );
    return S_OK;
}

static void raise_license_changed( void );

/* the catalogue once, then the account; force asks collections again */
static HRESULT app_refresh( BOOL force )
{
    BOOL changed = FALSE, checked;
    HRESULT hr = S_OK;

    EnterCriticalSection( &refresh_cs );
    if (!app.catalogue_loaded && !catalogue_load()) hr = XA_E_NETWORK;
    AcquireSRWLockShared( &app.lock );
    checked = app.ownership_checked;
    ReleaseSRWLockShared( &app.lock );
    if (SUCCEEDED(hr) && (force || !checked)) hr = ownership_check( &changed );
    if (app.catalogue_loaded) keep_save();
    LeaveCriticalSection( &refresh_cs );
    if (changed) raise_license_changed();
    return hr;
}

static DWORD WINAPI refresh_thread( void *arg )
{
    app_refresh( FALSE );
    SetEvent( app.refreshed );
    return 0;
}

static BOOL app_init( void )
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    BOOL pending = FALSE;

    if (InitOnceBeginInitialize( &once, 0, &pending, NULL ) && pending)
    {
        UINT32 len = ARRAY_SIZE(app.family);
        WCHAR family[256];
        HANDLE thread;
        char *f;

        events_init( &app.license_changed );
        app.refreshed = CreateEventW( NULL, TRUE, FALSE, NULL );
        if (!GetCurrentPackageFamilyName( &len, family ) && (f = narrow( family, wcslen( family ) )))
        {
            if (strlen( f ) < sizeof(app.family)) strcpy( app.family, f );
            free( f );
        }
        if (*app.family)
        {
            keep_load();
            if ((thread = CreateThread( NULL, 0, refresh_thread, NULL, 0, NULL ))) CloseHandle( thread );
            else SetEvent( app.refreshed );
        }
        else
        {
            TRACE( "CurrentApp: the process has no package identity\n" );
            SetEvent( app.refreshed );
        }
        InitOnceComplete( &once, 0, NULL );
    }
    return *app.family != 0;
}

/* the first read with nothing kept waits for the first refresh */
static void app_wait_known( void )
{
    BOOL known;

    AcquireSRWLockShared( &app.lock );
    known = app.known && app.ownership_checked;
    ReleaseSRWLockShared( &app.lock );
    if (known) return;
    AcquireSRWLockShared( &app.lock );
    known = app.known;
    ReleaseSRWLockShared( &app.lock );
    if (!known) WaitForSingleObject( app.refreshed, CA_FIRST_WAIT_MS );
}

/* ---- a read-only IMapView<String, T> ---- */

struct map_view
{
    struct object obj;
    GUID pairs_iterable, pairs_iterator, pair;
    const WCHAR *pair_name;
    HSTRING *keys;
    IInspectable **values;
    UINT32 count;
};

static struct map_view *map_from( void *iface, int n )
{
    return CONTAINING_RECORD( OBJ_AT(iface, n), struct map_view, obj );
}

static void map_destroy( struct object *obj )
{
    struct map_view *map = CONTAINING_RECORD( obj, struct map_view, obj );
    UINT32 i;

    for (i = 0; i < map->count; i++)
    {
        WindowsDeleteString( map->keys[i] );
        IInspectable_Release( map->values[i] );
    }
    free( map->keys );
    free( map->values );
}

static int map_find( struct map_view *map, HSTRING key )
{
    const WCHAR *k = WindowsGetStringRawBuffer( key, NULL );
    UINT32 i;

    for (i = 0; i < map->count; i++)
        if (!wcscmp( WindowsGetStringRawBuffer( map->keys[i], NULL ), k )) return i;
    return -1;
}

static HRESULT WINAPI map_Lookup( void *iface, HSTRING key, IInspectable **v )
{
    struct map_view *map = map_from( iface, 0 );
    int i;

    if (!v) return E_POINTER;
    if ((i = map_find( map, key )) < 0)
    {
        char *k = from_hstr( key );
        TRACE( "CurrentApp: no product %s\n", debugstr_a(k) );
        free( k );
        *v = NULL;
        return E_BOUNDS;
    }
    IInspectable_AddRef( (*v = map->values[i]) );
    return S_OK;
}

static HRESULT WINAPI map_get_Size( void *iface, UINT32 *v )
{
    if (!v) return E_POINTER;
    *v = map_from( iface, 0 )->count;
    return S_OK;
}

static HRESULT WINAPI map_HasKey( void *iface, HSTRING key, boolean *v )
{
    if (!v) return E_POINTER;
    *v = map_find( map_from( iface, 0 ), key ) >= 0;
    return S_OK;
}

static HRESULT WINAPI map_Split( void *iface, void **first, void **second )
{
    if (!first || !second) return E_POINTER;
    *first = *second = NULL;
    return S_OK;
}

/* IKeyValuePair<String, T> */
struct pair
{
    struct object obj;
    HSTRING key;
    IInspectable *value;
};

static void pair_destroy( struct object *obj )
{
    struct pair *p = CONTAINING_RECORD( obj, struct pair, obj );
    WindowsDeleteString( p->key );
    IInspectable_Release( p->value );
}

static HRESULT WINAPI pair_get_Key( void *iface, HSTRING *v )
{
    if (!v) return E_POINTER;
    return WindowsDuplicateString( CONTAINING_RECORD( OBJ_AT(iface, 0), struct pair, obj )->key, v );
}

static HRESULT WINAPI pair_get_Value( void *iface, IInspectable **v )
{
    if (!v) return E_POINTER;
    IInspectable_AddRef( (*v = CONTAINING_RECORD( OBJ_AT(iface, 0), struct pair, obj )->value) );
    return S_OK;
}

static const void *pair_vtbl[] = { OBJ_METHODS(0), pair_get_Key, pair_get_Value };

static HRESULT WINAPI map_First( void *iface, IInspectable **v )
{
    struct map_view *map = map_from( iface, 1 );
    struct vector_view *pairs;
    HRESULT hr;
    UINT32 i;

    if (!v) return E_POINTER;
    *v = NULL;
    if (!(pairs = vector_view_create( &IID_pairs_view_unused, &map->pairs_iterable, &map->pairs_iterator,
                                      L"Windows.Foundation.Collections.IIterable`1" )))
        return E_OUTOFMEMORY;
    for (i = 0; i < map->count; i++)
    {
        struct pair *p = object_create( sizeof(*p), map->pair_name, "KeyValuePair", pair_destroy );
        if (!p) break;
        object_add( &p->obj, pair_vtbl, &map->pair );
        WindowsDuplicateString( map->keys[i], &p->key );
        IInspectable_AddRef( (p->value = map->values[i]) );
        vector_view_add( pairs, (IInspectable *)&p->obj.vtbl[0] );
    }
    hr = SLOT( &pairs->obj.vtbl[1], 6, HRESULT (WINAPI *)(void *, IInspectable **) )( &pairs->obj.vtbl[1], v );
    obj_Release( &pairs->obj );
    return hr;
}

static const void *map_vtbl[] = { OBJ_METHODS(0), map_Lookup, map_get_Size, map_HasKey, map_Split };
static const void *map_iterable_vtbl[] = { OBJ_METHODS(1), map_First };

static struct map_view *map_create( const GUID *view, const GUID *iterable, const GUID *iterator, const GUID *pair,
                                    const WCHAR *name, const WCHAR *pair_name )
{
    struct map_view *map = object_create( sizeof(*map), name, "MapView", map_destroy );
    if (!map) return NULL;
    object_add( &map->obj, map_vtbl, view );
    object_add( &map->obj, map_iterable_vtbl, iterable );
    map->pairs_iterable = *iterable;
    map->pairs_iterator = *iterator;
    map->pair = *pair;
    map->pair_name = pair_name;
    return map;
}

/* takes the reference to value */
static void map_add( struct map_view *map, const char *key, IInspectable *value )
{
    HSTRING *keys = realloc( map->keys, (map->count + 1) * sizeof(*keys) );
    IInspectable **values = keys ? realloc( map->values, (map->count + 1) * sizeof(*values) ) : NULL;

    if (keys) map->keys = keys;
    if (!values || FAILED(to_hstr( key, &map->keys[map->count] )))
    {
        IInspectable_Release( value );
        return;
    }
    map->values = values;
    map->values[map->count++] = value;
}

/* ---- ProductLicense ---- */

struct product_license
{
    struct object obj;
    char *token;
    BOOL active, consumable;
};

static struct product_license *license_from( void *iface, int n )
{
    return CONTAINING_RECORD( OBJ_AT(iface, n), struct product_license, obj );
}

static void product_license_destroy( struct object *obj )
{
    free( CONTAINING_RECORD( obj, struct product_license, obj )->token );
}

static HRESULT WINAPI pl_get_ProductId( void *iface, HSTRING *v ) { return to_hstr( license_from( iface, 0 )->token, v ); }
static HRESULT WINAPI pl_get_IsActive( void *iface, boolean *v )
{
    struct product_license *l = license_from( iface, 0 );
    if (!v) return E_POINTER;
    *v = l->active;
    TRACE( "CurrentApp: ProductLicenses[%s].IsActive -> %d\n", debugstr_a(l->token), l->active );
    return S_OK;
}
static HRESULT WINAPI pl_get_ExpirationDate( void *iface, INT64 *v )
{
    if (!v) return E_POINTER;
    *v = license_from( iface, 0 )->active ? forever() : 0;
    return S_OK;
}
static HRESULT WINAPI pl_get_IsConsumable( void *iface, boolean *v )
{
    if (!v) return E_POINTER;
    *v = license_from( iface, 1 )->consumable;
    return S_OK;
}

static const void *pl_vtbl[] = { OBJ_METHODS(0), pl_get_ProductId, pl_get_IsActive, pl_get_ExpirationDate };
static const void *pl_fulfillment_vtbl[] = { OBJ_METHODS(1), pl_get_IsConsumable };

/* every add-on of the app, active when the account owns it */
static IInspectable *product_licenses( void )
{
    struct map_view *map;
    unsigned i;

    app_wait_known();
    if (!(map = map_create( &IID_IMapView_ProductLicense, &IID_IIterable_KVP_ProductLicense, &IID_IIterator_KVP_ProductLicense,
                            &IID_IKeyValuePair_ProductLicense,
                            L"Windows.Foundation.Collections.IMapView`2<String, Windows.ApplicationModel.Store.ProductLicense>",
                            L"Windows.Foundation.Collections.IKeyValuePair`2<String, Windows.ApplicationModel.Store.ProductLicense>" )))
        return NULL;
    AcquireSRWLockShared( &app.lock );
    for (i = 0; i < app.count; i++)
    {
        struct product_license *l = object_create( sizeof(*l), L"Windows.ApplicationModel.Store.ProductLicense",
                                                   "ProductLicense", product_license_destroy );
        if (!l) break;
        object_add( &l->obj, pl_vtbl, &IID_IProductLicense );
        object_add( &l->obj, pl_fulfillment_vtbl, &IID_IProductLicenseWithFulfillment );
        l->token = str_dup( app.addons[i].token );
        /* a consumable's licence is active while a purchase is unfulfilled; collections lists only those */
        l->active = app.addons[i].owned;
        l->consumable = app.addons[i].type == PRODUCT_CONSUMABLE;
        map_add( map, app.addons[i].token, (IInspectable *)&l->obj.vtbl[0] );
    }
    ReleaseSRWLockShared( &app.lock );
    return (IInspectable *)&map->obj.vtbl[0];
}

/* ---- LicenseInformation ---- */

static HRESULT WINAPI li_get_ProductLicenses( void *iface, IInspectable **v )
{
    if (!v) return E_POINTER;
    return (*v = product_licenses()) ? S_OK : E_OUTOFMEMORY;
}
static HRESULT WINAPI li_get_IsActive( void *iface, boolean *v )
{
    if (!v) return E_POINTER;
    *v = TRUE;
    return S_OK;
}
static HRESULT WINAPI li_get_IsTrial( void *iface, boolean *v )
{
    if (!v) return E_POINTER;
    *v = FALSE;
    return S_OK;
}
static HRESULT WINAPI li_get_ExpirationDate( void *iface, INT64 *v )
{
    if (!v) return E_POINTER;
    *v = forever();
    return S_OK;
}
static HRESULT WINAPI li_add_LicenseChanged( void *iface, IUnknown *handler, INT64 *token )
{
    return events_add( &app.license_changed, handler, token );
}
static HRESULT WINAPI li_remove_LicenseChanged( void *iface, INT64 token )
{
    return events_remove( &app.license_changed, token );
}

static const void *li_vtbl[] =
{
    OBJ_METHODS(0), li_get_ProductLicenses, li_get_IsActive, li_get_IsTrial, li_get_ExpirationDate,
    li_add_LicenseChanged, li_remove_LicenseChanged
};

static struct object license_information;

static IInspectable *license_information_get( void )
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    BOOL pending = FALSE;

    if (InitOnceBeginInitialize( &once, 0, &pending, NULL ) && pending)
    {
        object_init_static( &license_information, L"Windows.ApplicationModel.Store.LicenseInformation", "LicenseInformation" );
        object_add( &license_information, li_vtbl, &IID_ILicenseInformation );
        InitOnceComplete( &once, 0, NULL );
    }
    return (IInspectable *)&license_information.vtbl[0];
}

/* LicenseChangedEventHandler is a plain delegate: Invoke() is slot 3, with no arguments */
static void raise_license_changed( void )
{
    struct events *e = &app.license_changed;
    IUnknown **handlers;
    unsigned i, count;

    EnterCriticalSection( &e->cs );
    count = e->count;
    if ((handlers = calloc( count ? count : 1, sizeof(*handlers) )))
        for (i = 0; i < count; i++) IUnknown_AddRef( (handlers[i] = e->items[i].handler) );
    LeaveCriticalSection( &e->cs );
    if (!handlers) return;
    TRACE( "CurrentApp: LicenseChanged, %u handlers\n", count );
    for (i = 0; i < count; i++)
    {
        SLOT( handlers[i], 3, HRESULT (WINAPI *)(void *) )( handlers[i] );
        IUnknown_Release( handlers[i] );
    }
    free( handlers );
}

/* ---- ProductListing and ListingInformation ---- */

struct product_listing
{
    struct object obj;
    char *token, *name, *description, *price, *currency, *tag;
    int type;
};

static struct product_listing *listing_from( void *iface, int n )
{
    return CONTAINING_RECORD( OBJ_AT(iface, n), struct product_listing, obj );
}

static void product_listing_destroy( struct object *obj )
{
    struct product_listing *l = CONTAINING_RECORD( obj, struct product_listing, obj );
    free( l->token ); free( l->name ); free( l->description ); free( l->price ); free( l->currency ); free( l->tag );
}

static HRESULT WINAPI pg_get_ProductId( void *iface, HSTRING *v ) { return to_hstr( listing_from( iface, 0 )->token, v ); }
static HRESULT WINAPI pg_get_FormattedPrice( void *iface, HSTRING *v ) { return to_hstr( listing_from( iface, 0 )->price, v ); }
static HRESULT WINAPI pg_get_Name( void *iface, HSTRING *v ) { return to_hstr( listing_from( iface, 0 )->name, v ); }
static HRESULT WINAPI pg_get_Description( void *iface, HSTRING *v ) { return to_hstr( listing_from( iface, 1 )->description, v ); }
static HRESULT WINAPI pg_get_Keywords( void *iface, IInspectable **v )
{
    struct vector_view *view;
    static const GUID IID_IVectorView_String = {0x2f13c006,0xa03a,0x5f69,{0xb0,0x90,0x75,0xa4,0x3e,0x33,0x42,0x3e}};
    static const GUID IID_IIterable_String = {0xe2fcc7c1,0x3bfc,0x5a0b,{0xb2,0xb0,0x72,0xe7,0x69,0xd1,0xcb,0x7e}};
    static const GUID IID_IIterator_String = {0x8c304ebb,0x6615,0x50a4,{0x88,0x29,0x87,0x9e,0xcd,0x44,0x32,0x36}};

    if (!v) return E_POINTER;
    /* the catalogue does not publish an add-on's keywords: none. Answer the IIterable, as the signature says. */
    if (!(view = vector_view_create( &IID_IVectorView_String, &IID_IIterable_String, &IID_IIterator_String,
                                     L"Windows.Foundation.Collections.IVectorView`1<String>" )))
        return E_OUTOFMEMORY;
    *v = (IInspectable *)&view->obj.vtbl[1];
    return S_OK;
}
static HRESULT WINAPI pg_get_ProductType( void *iface, INT32 *v )
{
    if (!v) return E_POINTER;
    *v = listing_from( iface, 1 )->type;
    return S_OK;
}
static HRESULT WINAPI pg_get_Tag( void *iface, HSTRING *v ) { return to_hstr( listing_from( iface, 1 )->tag, v ); }
static HRESULT WINAPI pg_get_ImageUri( void *iface, IInspectable **v )
{
    if (!v) return E_POINTER;
    *v = NULL;  /* "null if no image": the add-ons' catalogue entries carry none */
    return S_OK;
}
static HRESULT WINAPI pg_get_FormattedBasePrice( void *iface, HSTRING *v ) { return to_hstr( listing_from( iface, 2 )->price, v ); }
static HRESULT WINAPI pg_get_SaleEndDate( void *iface, INT64 *v )
{
    if (!v) return E_POINTER;
    *v = 0;
    return S_OK;
}
static HRESULT WINAPI pg_get_IsOnSale( void *iface, boolean *v )
{
    if (!v) return E_POINTER;
    *v = FALSE;
    return S_OK;
}
static HRESULT WINAPI pg_get_CurrencyCode( void *iface, HSTRING *v ) { return to_hstr( listing_from( iface, 2 )->currency, v ); }
static HRESULT WINAPI pg_get_ProductType_consumables( void *iface, INT32 *v )
{
    if (!v) return E_POINTER;
    *v = listing_from( iface, 3 )->type;
    return S_OK;
}

static const void *pg_vtbl[] = { OBJ_METHODS(0), pg_get_ProductId, pg_get_FormattedPrice, pg_get_Name };
static const void *pg_metadata_vtbl[] =
{
    OBJ_METHODS(1), pg_get_Description, pg_get_Keywords, pg_get_ProductType, pg_get_Tag, pg_get_ImageUri
};
static const void *pg2_vtbl[] = { OBJ_METHODS(2), pg_get_FormattedBasePrice, pg_get_SaleEndDate, pg_get_IsOnSale, pg_get_CurrencyCode };
static const void *pg_consumables_vtbl[] = { OBJ_METHODS(3), pg_get_ProductType_consumables };

struct listing
{
    struct object obj;
    char *market, *description, *price, *name, *currency;
    UINT32 age;
    IInspectable *products;
};

static struct listing *info_from( void *iface, int n )
{
    return CONTAINING_RECORD( OBJ_AT(iface, n), struct listing, obj );
}

static void listing_destroy( struct object *obj )
{
    struct listing *l = CONTAINING_RECORD( obj, struct listing, obj );
    free( l->market ); free( l->description ); free( l->price ); free( l->name ); free( l->currency );
    if (l->products) IInspectable_Release( l->products );
}

static HRESULT WINAPI ls_get_CurrentMarket( void *iface, HSTRING *v ) { return to_hstr( info_from( iface, 0 )->market, v ); }
static HRESULT WINAPI ls_get_Description( void *iface, HSTRING *v ) { return to_hstr( info_from( iface, 0 )->description, v ); }
static HRESULT WINAPI ls_get_ProductListings( void *iface, IInspectable **v )
{
    if (!v) return E_POINTER;
    IInspectable_AddRef( (*v = info_from( iface, 0 )->products) );
    return S_OK;
}
static HRESULT WINAPI ls_get_FormattedPrice( void *iface, HSTRING *v ) { return to_hstr( info_from( iface, 0 )->price, v ); }
static HRESULT WINAPI ls_get_Name( void *iface, HSTRING *v ) { return to_hstr( info_from( iface, 0 )->name, v ); }
static HRESULT WINAPI ls_get_AgeRating( void *iface, UINT32 *v )
{
    if (!v) return E_POINTER;
    *v = info_from( iface, 0 )->age;
    return S_OK;
}
static HRESULT WINAPI ls_get_FormattedBasePrice( void *iface, HSTRING *v ) { return to_hstr( info_from( iface, 1 )->price, v ); }
static HRESULT WINAPI ls_get_CurrencyCode( void *iface, HSTRING *v ) { return to_hstr( info_from( iface, 1 )->currency, v ); }

static const void *ls_vtbl[] =
{
    OBJ_METHODS(0), ls_get_CurrentMarket, ls_get_Description, ls_get_ProductListings, ls_get_FormattedPrice, ls_get_Name,
    ls_get_AgeRating
};
static const void *ls2_vtbl[] = { OBJ_METHODS(1), ls_get_FormattedBasePrice, pg_get_SaleEndDate, pg_get_IsOnSale, ls_get_CurrencyCode };

/* the listing, with every add-on, or with the ones named in ids */
static HRESULT listing_create( BOOL filtered, char **ids, unsigned id_count, IInspectable **out )
{
    struct listing *info;
    struct map_view *map;
    unsigned i, k;

    if (!(map = map_create( &IID_IMapView_ProductListing, &IID_IIterable_KVP_ProductListing, &IID_IIterator_KVP_ProductListing,
                            &IID_IKeyValuePair_ProductListing,
                            L"Windows.Foundation.Collections.IMapView`2<String, Windows.ApplicationModel.Store.ProductListing>",
                            L"Windows.Foundation.Collections.IKeyValuePair`2<String, Windows.ApplicationModel.Store.ProductListing>" )))
        return E_OUTOFMEMORY;
    if (!(info = object_create( sizeof(*info), L"Windows.ApplicationModel.Store.ListingInformation", "ListingInformation",
                                listing_destroy )))
    {
        obj_Release( &map->obj );
        return E_OUTOFMEMORY;
    }
    object_add( &info->obj, ls_vtbl, &IID_IListingInformation );
    object_add( &info->obj, ls2_vtbl, &IID_IListingInformation2 );
    info->products = (IInspectable *)&map->obj.vtbl[0];
    AcquireSRWLockShared( &app.lock );
    info->market = str_dup( S(app.market) );
    info->description = str_dup( S(app.description) );
    info->price = str_dup( S(app.price) );
    info->name = str_dup( S(app.name) );
    info->currency = str_dup( S(app.currency) );
    info->age = app.age;
    for (i = 0; i < app.count; i++)
    {
        const struct addon *a = &app.addons[i];
        struct product_listing *l;

        if (filtered)
        {
            for (k = 0; k < id_count; k++) if (!strcmp( ids[k], a->token )) break;
            if (k == id_count) continue;
        }
        if (!(l = object_create( sizeof(*l), L"Windows.ApplicationModel.Store.ProductListing", "ProductListing",
                                 product_listing_destroy )))
            break;
        object_add( &l->obj, pg_vtbl, &IID_IProductListing );
        object_add( &l->obj, pg_metadata_vtbl, &IID_IProductListingWithMetadata );
        object_add( &l->obj, pg2_vtbl, &IID_IProductListing2 );
        object_add( &l->obj, pg_consumables_vtbl, &IID_IProductListingWithConsumables );
        l->token = str_dup( a->token );
        l->name = str_dup( S(a->name) );
        l->description = str_dup( S(a->description) );
        l->price = str_dup( S(a->price) );
        l->currency = str_dup( S(a->currency) );
        l->tag = str_dup( S(a->tag) );
        l->type = a->type;
        map_add( map, a->token, (IInspectable *)&l->obj.vtbl[0] );
    }
    ReleaseSRWLockShared( &app.lock );
    *out = (IInspectable *)&info->obj.vtbl[0];
    return S_OK;
}

struct listing_ctx
{
    BOOL filtered;      /* only the add-ons named in ids */
    char **ids;
    unsigned count;
};

static void listing_ctx_free( void *arg )
{
    struct listing_ctx *ctx = arg;
    unsigned i;
    for (i = 0; i < ctx->count; i++) free( ctx->ids[i] );
    free( ctx->ids );
    free( ctx );
}

static HRESULT listing_work( struct async *op, void *arg )
{
    struct listing_ctx *ctx = arg;
    IInspectable *info;
    BOOL loaded;
    HRESULT hr;

    app_refresh( FALSE );
    AcquireSRWLockShared( &app.lock );
    loaded = app.catalogue_loaded;
    ReleaseSRWLockShared( &app.lock );
    /* the catalogue is the listing: without it there is nothing to show, as when Windows' Store is unreachable */
    if (!loaded) return HRESULT_FROM_WIN32(12029); /* ERROR_INTERNET_CANNOT_CONNECT */
    if (FAILED(hr = listing_create( ctx->filtered, ctx->ids, ctx->count, &info ))) return hr;
    op->iface = (IUnknown *)info;
    return S_OK;
}

static HRESULT start_listing( IInspectable *ids, void **v )
{
    struct listing_ctx *ctx;
    struct async *op;

    if (!v) return E_POINTER;
    *v = NULL;
    if (!(ctx = calloc( 1, sizeof(*ctx) ))) return E_OUTOFMEMORY;
    if (ids)
    {
        /* IIterable<String>.First, then IIterator<String> Current / HasCurrent / MoveNext */
        IInspectable *it = NULL;
        boolean has = FALSE;

        ctx->filtered = TRUE;
        if (SUCCEEDED(SLOT( ids, 6, HRESULT (WINAPI *)(void *, IInspectable **) )( ids, &it )) && it)
        {
            SLOT( it, 7, HRESULT (WINAPI *)(void *, boolean *) )( it, &has );
            while (has)
            {
                HSTRING s = NULL;
                void *grown;
                if (FAILED(SLOT( it, 6, HRESULT (WINAPI *)(void *, HSTRING *) )( it, &s ))) break;
                if ((grown = realloc( ctx->ids, (ctx->count + 1) * sizeof(*ctx->ids) )))
                {
                    ctx->ids = grown;
                    ctx->ids[ctx->count++] = from_hstr( s );
                }
                WindowsDeleteString( s );
                if (FAILED(SLOT( it, 8, HRESULT (WINAPI *)(void *, boolean *) )( it, &has ))) break;
            }
            IInspectable_Release( it );
        }
    }
    if (!(op = async_start( &IID_IAsyncOperation_ListingInformation, R_IFACE, "LoadListingInformationAsync",
                            listing_work, ctx, listing_ctx_free )))
        return E_OUTOFMEMORY;
    *v = &op->obj.vtbl[0];
    return S_OK;
}

/* ---- receipts ---- */

static void xml_attr( struct buf *b, const char *name, const char *value )
{
    const char *p;

    buf_printf( b, " %s=\"", name );
    for (p = S(value); *p; p++)
    {
        switch (*p)
        {
        case '&': buf_add( b, "&amp;" ); break;
        case '<': buf_add( b, "&lt;" ); break;
        case '>': buf_add( b, "&gt;" ); break;
        case '"': buf_add( b, "&quot;" ); break;
        default: buf_addc( b, *p );
        }
    }
    buf_addc( b, '"' );
}

/* Windows' receipt layout, unsigned (only Microsoft can sign one); token NULL: the app and every owned add-on */
static char *receipt( const char *token, BOOL with_app )
{
    struct buf b = {0};
    SYSTEMTIME st;
    char date[32], *ret;
    unsigned i;

    GetSystemTime( &st );
    sprintf( date, "%04u-%02u-%02uT%02u:%02u:%02uZ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond );
    buf_add( &b, "<Receipt Version=\"2.0\"" );
    xml_attr( &b, "ReceiptDate", date );
    xml_attr( &b, "ReceiptDeviceId", "" );
    buf_add( &b, " xmlns=\"http://schemas.microsoft.com/windows/2012/store/receipt\">" );
    AcquireSRWLockShared( &app.lock );
    if (with_app)
    {
        buf_add( &b, "<AppReceipt" );
        xml_attr( &b, "Id", S(app.app_id) );
        xml_attr( &b, "AppId", app.family );
        xml_attr( &b, "LicenseType", "Full" );
        xml_attr( &b, "PurchaseDate", date );
        buf_add( &b, " />" );
    }
    for (i = 0; i < app.count; i++)
    {
        const struct addon *a = &app.addons[i];
        if (!a->owned || (token && strcmp( token, a->token ))) continue;
        buf_add( &b, "<ProductReceipt" );
        xml_attr( &b, "Id", S(a->order) );
        xml_attr( &b, "AppId", app.family );
        xml_attr( &b, "ProductId", a->token );
        xml_attr( &b, "PurchaseDate", a->acquired && *a->acquired ? a->acquired : date );
        xml_attr( &b, "ProductType", a->type == PRODUCT_CONSUMABLE ? "Consumable" : "Durable" );
        xml_attr( &b, "MicrosoftProductId", a->id );
        xml_attr( &b, "MicrosoftAppId", S(app.store_id) );
        buf_add( &b, " />" );
    }
    ReleaseSRWLockShared( &app.lock );
    buf_add( &b, "</Receipt>" );
    ret = str_dup( buf_str( &b ) );
    buf_free( &b );
    return ret;
}

static HRESULT receipt_work( struct async *op, void *arg )
{
    app_refresh( FALSE );
    op->s1 = receipt( arg, arg == NULL );
    TRACE( "CurrentApp: receipt for %s\n", arg ? debugstr_a(arg) : "the app" );
    return op->s1 ? S_OK : E_OUTOFMEMORY;
}

/* ---- purchases: sign in when nobody is, ask the account again, and report what it owns ---- */

struct purchase_ctx
{
    char *token;
    BOOL with_results;  /* PurchaseResults (else the receipt string) */
    BOOL include_receipt;
};

static void purchase_ctx_free( void *arg )
{
    struct purchase_ctx *ctx = arg;
    free( ctx->token );
    free( ctx );
}

struct purchase_results
{
    struct object obj;
    INT32 status;
    char *receipt;
};

static void purchase_results_destroy( struct object *obj )
{
    free( CONTAINING_RECORD( obj, struct purchase_results, obj )->receipt );
}

static HRESULT WINAPI pr_get_Status( void *iface, INT32 *v )
{
    if (!v) return E_POINTER;
    *v = CONTAINING_RECORD( OBJ_AT(iface, 0), struct purchase_results, obj )->status;
    return S_OK;
}
static HRESULT WINAPI pr_get_TransactionId( void *iface, GUID *v )
{
    if (!v) return E_POINTER;
    memset( v, 0, sizeof(*v) );
    return S_OK;
}
static HRESULT WINAPI pr_get_ReceiptXml( void *iface, HSTRING *v )
{
    return to_hstr( S(CONTAINING_RECORD( OBJ_AT(iface, 0), struct purchase_results, obj )->receipt), v );
}
static HRESULT WINAPI pr_get_OfferId( void *iface, HSTRING *v ) { return to_hstr( "", v ); }

static const void *pr_vtbl[] = { OBJ_METHODS(0), pr_get_Status, pr_get_TransactionId, pr_get_ReceiptXml, pr_get_OfferId };

static HRESULT purchase_work( struct async *op, void *arg )
{
    struct purchase_ctx *ctx = arg;
    struct purchase_results *results;
    INT32 status = PURCHASE_NOT_PURCHASED;
    BOOL found = FALSE, owned = FALSE;
    HRESULT hr;
    unsigned i;

    hr = app_refresh( TRUE );
    if (hr == XA_E_NO_ACCOUNT)
    {
        /* the Store would show its account picker: the browser sign-in, then the account's purchases again */
        TRACE( "CurrentApp: purchase of %s: nobody signed in, starting the sign-in\n", debugstr_a(ctx->token) );
        if (SUCCEEDED(hr = sign_in_with_device_code( &op->cancelled ))) hr = app_refresh( TRUE );
    }
    if (op->cancelled) return E_ABORT;
    AcquireSRWLockShared( &app.lock );
    for (i = 0; i < app.count; i++)
    {
        if (strcmp( app.addons[i].token, S(ctx->token) )) continue;
        found = TRUE;
        owned = app.addons[i].owned;
    }
    ReleaseSRWLockShared( &app.lock );
    if (owned) status = PURCHASE_ALREADY_PURCHASED;
    TRACE( "CurrentApp: purchase of %s: %s (hr %#lx)\n", debugstr_a(ctx->token),
           owned ? "already purchased" : found ? "not owned; buying is not possible here" : "no such add-on", hr );
    if (!ctx->with_results)
    {
        /* the old RequestProductPurchaseAsync: the receipt string, empty without one; failing when not bought */
        if (!owned) return found ? E_FAIL : E_INVALIDARG;
        op->s1 = ctx->include_receipt ? receipt( ctx->token, FALSE ) : str_dup( "" );
        return op->s1 ? S_OK : E_OUTOFMEMORY;
    }
    if (!(results = object_create( sizeof(*results), L"Windows.ApplicationModel.Store.PurchaseResults", "PurchaseResults",
                                   purchase_results_destroy )))
        return E_OUTOFMEMORY;
    object_add( &results->obj, pr_vtbl, &IID_IPurchaseResults );
    results->status = status;
    results->receipt = owned ? receipt( ctx->token, FALSE ) : str_dup( "" );
    op->iface = (IUnknown *)&results->obj.vtbl[0];
    return S_OK;
}

static HRESULT start_purchase( HSTRING id, BOOL with_results, BOOL include_receipt, void **v )
{
    struct purchase_ctx *ctx;
    struct async *op;

    if (!v) return E_POINTER;
    *v = NULL;
    if (!(ctx = calloc( 1, sizeof(*ctx) ))) return E_OUTOFMEMORY;
    ctx->token = from_hstr( id );
    ctx->with_results = with_results;
    ctx->include_receipt = include_receipt;
    TRACE( "CurrentApp.RequestProductPurchaseAsync(%s)\n", debugstr_a(ctx->token) );
    if (!(op = async_start( with_results ? &IID_IAsyncOperation_PurchaseResults : &IID_IAsyncOperation_String,
                            with_results ? R_IFACE : R_STRINGS1, "RequestProductPurchaseAsync", purchase_work, ctx,
                            purchase_ctx_free )))
        return E_OUTOFMEMORY;
    *v = &op->obj.vtbl[0];
    return S_OK;
}

/* ---- the statics ---- */

static HRESULT WINAPI ca_ActivateInstance( void *iface, IInspectable **out )
{
    if (out) *out = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI ca_get_LicenseInformation( void *iface, IInspectable **v )
{
    if (!v) return E_POINTER;
    TRACE( "CurrentApp.LicenseInformation\n" );
    *v = license_information_get();
    return S_OK;
}

static HRESULT WINAPI ca_get_LinkUri( void *iface, IInspectable **v )
{
    IActivationFactory *factory;
    HSTRING class, str;
    char *url;
    HRESULT hr;

    if (!v) return E_POINTER;
    *v = NULL;
    app_wait_known();
    AcquireSRWLockShared( &app.lock );
    url = strf( "https://apps.microsoft.com/detail/%s", S(app.store_id) );
    ReleaseSRWLockShared( &app.lock );
    if (FAILED(hr = to_hstrw( L"Windows.Foundation.Uri", &class ))) goto done;
    hr = RoGetActivationFactory( class, &IID_IUriRuntimeClassFactory_, (void **)&factory );
    WindowsDeleteString( class );
    if (FAILED(hr)) goto done;
    if (SUCCEEDED(hr = to_hstr( url, &str )))
    {
        hr = SLOT( factory, 6, HRESULT (WINAPI *)(void *, HSTRING, IInspectable **) )( factory, str, v );
        WindowsDeleteString( str );
    }
    IActivationFactory_Release( factory );
done:
    free( url );
    return hr;
}

static HRESULT WINAPI ca_get_AppId( void *iface, GUID *v )
{
    char *braced = NULL;
    WCHAR *w = NULL;

    if (!v) return E_POINTER;
    memset( v, 0, sizeof(*v) );
    app_wait_known();
    AcquireSRWLockShared( &app.lock );
    if (app.app_id && *app.app_id) braced = strf( "{%s}", app.app_id );
    ReleaseSRWLockShared( &app.lock );
    if (braced && (w = widen( braced ))) CLSIDFromString( w, v );
    free( braced );
    free( w );
    return S_OK;
}

static HRESULT WINAPI ca_RequestAppPurchaseAsync( void *iface, boolean include_receipt, void **v )
{
    struct async *op;

    if (!v) return E_POINTER;
    /* the app is installed and licensed (see LicenseInformation): an empty receipt, or the app's */
    TRACE( "CurrentApp.RequestAppPurchaseAsync\n" );
    if (!(op = async_create( &IID_IAsyncOperation_String, R_STRINGS1, "RequestAppPurchaseAsync" ))) return E_OUTOFMEMORY;
    op->s1 = include_receipt ? receipt( NULL, TRUE ) : str_dup( "" );
    async_finish( op, op->s1 ? S_OK : E_OUTOFMEMORY );
    *v = &op->obj.vtbl[0];
    return S_OK;
}

static HRESULT WINAPI ca_RequestProductPurchaseAsync_receipt( void *iface, HSTRING id, boolean include_receipt, void **v )
{
    return start_purchase( id, FALSE, include_receipt, v );
}

static HRESULT WINAPI ca_LoadListingInformationAsync( void *iface, void **v )
{
    TRACE( "CurrentApp.LoadListingInformationAsync\n" );
    return start_listing( NULL, v );
}

static HRESULT WINAPI ca_GetAppReceiptAsync( void *iface, void **v )
{
    struct async *op;

    if (!v) return E_POINTER;
    TRACE( "CurrentApp.GetAppReceiptAsync\n" );
    if (!(op = async_start( &IID_IAsyncOperation_String, R_STRINGS1, "GetAppReceiptAsync", receipt_work, NULL, NULL )))
        return E_OUTOFMEMORY;
    *v = &op->obj.vtbl[0];
    return S_OK;
}

static HRESULT WINAPI ca_GetProductReceiptAsync( void *iface, HSTRING id, void **v )
{
    struct async *op;
    char *token;

    if (!v) return E_POINTER;
    if (!(token = from_hstr( id ))) return E_OUTOFMEMORY;
    TRACE( "CurrentApp.GetProductReceiptAsync(%s)\n", debugstr_a(token) );
    if (!(op = async_start( &IID_IAsyncOperation_String, R_STRINGS1, "GetProductReceiptAsync", receipt_work, token, free )))
        return E_OUTOFMEMORY;
    *v = &op->obj.vtbl[0];
    return S_OK;
}

/* ICurrentAppWithConsumables */

static HRESULT WINAPI ca_ReportConsumableFulfillmentAsync( void *iface, HSTRING id, GUID transaction, void **v )
{
    struct async *op;

    if (!v) return E_POINTER;
    /* nothing can be bought here, so nothing is waiting to be fulfilled */
    TRACE( "CurrentApp.ReportConsumableFulfillmentAsync -> NothingToFulfill\n" );
    if (!(op = async_create( &IID_IAsyncOperation_FulfillmentResult, R_I4, "ReportConsumableFulfillmentAsync" )))
        return E_OUTOFMEMORY;
    op->i4 = FULFILLMENT_NOTHING_TO_FULFILL;
    async_finish( op, S_OK );
    *v = &op->obj.vtbl[0];
    return S_OK;
}

static HRESULT WINAPI ca_RequestProductPurchaseAsync( void *iface, HSTRING id, void **v )
{
    return start_purchase( id, TRUE, TRUE, v );
}

static HRESULT WINAPI ca_RequestProductPurchaseWithDisplayPropertiesAsync( void *iface, HSTRING id, HSTRING offer,
                                                                          IInspectable *props, void **v )
{
    return start_purchase( id, TRUE, TRUE, v );
}

static HRESULT WINAPI ca_GetUnfulfilledConsumablesAsync( void *iface, void **v )
{
    struct vector_view *view;

    if (!v) return E_POINTER;
    if (!(view = vector_view_create( &IID_IVectorView_Unfulfilled, &IID_IIterable_Unfulfilled, &IID_IIterator_Unfulfilled,
            L"Windows.Foundation.Collections.IVectorView`1<Windows.ApplicationModel.Store.UnfulfilledConsumable>" )))
        return E_OUTOFMEMORY;
    return completed_iface( &IID_IAsyncOperation_VectorView_Unfulfilled, "GetUnfulfilledConsumablesAsync",
                            (IUnknown *)&view->obj.vtbl[0], v );
}

/* ICurrentAppStaticsWithFiltering */

static HRESULT WINAPI ca_LoadListingInformationByProductIdsAsync( void *iface, IInspectable *ids, void **v )
{
    TRACE( "CurrentApp.LoadListingInformationByProductIdsAsync\n" );
    return start_listing( ids, v );
}

static HRESULT WINAPI ca_LoadListingInformationByKeywordsAsync( void *iface, IInspectable *keywords, void **v )
{
    /* the catalogue publishes no keywords, so no add-on matches any */
    struct listing_ctx *ctx;
    struct async *op;

    if (!v) return E_POINTER;
    TRACE( "CurrentApp.LoadListingInformationByKeywordsAsync -> no add-ons\n" );
    if (!(ctx = calloc( 1, sizeof(*ctx) ))) return E_OUTOFMEMORY;
    ctx->filtered = TRUE;
    if (!(op = async_start( &IID_IAsyncOperation_ListingInformation, R_IFACE, "LoadListingInformationByKeywordsAsync",
                            listing_work, ctx, listing_ctx_free )))
        return E_OUTOFMEMORY;
    *v = &op->obj.vtbl[0];
    return S_OK;
}

static HRESULT WINAPI ca_ReportProductFulfillment( void *iface, HSTRING id )
{
    TRACE( "CurrentApp.ReportProductFulfillment: nothing to fulfill\n" );
    return S_OK;
}

/* ICurrentApp2Statics: ids for the app's own service, which need a Store service ticket the app brings */

static HRESULT WINAPI ca_GetCustomerPurchaseIdAsync( void *iface, HSTRING ticket, HSTRING user, void **v )
{
    if (v) *v = NULL;
    FIXME( "CurrentApp.GetCustomerPurchaseIdAsync: not implemented\n" );
    return E_NOTIMPL;
}

static HRESULT WINAPI ca_GetCustomerCollectionsIdAsync( void *iface, HSTRING ticket, HSTRING user, void **v )
{
    if (v) *v = NULL;
    FIXME( "CurrentApp.GetCustomerCollectionsIdAsync: not implemented\n" );
    return E_NOTIMPL;
}

static const void *ca_activation_vtbl[] = { OBJ_METHODS(0), ca_ActivateInstance };
static const void *ca_statics_vtbl[] =
{
    OBJ_METHODS(1), ca_get_LicenseInformation, ca_get_LinkUri, ca_get_AppId, ca_RequestAppPurchaseAsync,
    ca_RequestProductPurchaseAsync_receipt, ca_LoadListingInformationAsync, ca_GetAppReceiptAsync, ca_GetProductReceiptAsync
};
static const void *ca_consumables_vtbl[] =
{
    OBJ_METHODS(2), ca_ReportConsumableFulfillmentAsync, ca_RequestProductPurchaseAsync,
    ca_RequestProductPurchaseWithDisplayPropertiesAsync, ca_GetUnfulfilledConsumablesAsync
};
static const void *ca_filtering_vtbl[] =
{
    OBJ_METHODS(3), ca_LoadListingInformationByProductIdsAsync, ca_LoadListingInformationByKeywordsAsync,
    ca_ReportProductFulfillment
};
static const void *ca_statics2_vtbl[] = { OBJ_METHODS(4), ca_GetCustomerPurchaseIdAsync, ca_GetCustomerCollectionsIdAsync };

static struct object ca_factory;

IActivationFactory *current_app_factory( void )
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    BOOL pending = FALSE;

    app_init();
    if (InitOnceBeginInitialize( &once, 0, &pending, NULL ) && pending)
    {
        object_init_static( &ca_factory, L"Windows.ApplicationModel.Store.CurrentApp", "CurrentApp" );
        object_add( &ca_factory, ca_activation_vtbl, &IID_IActivationFactory );
        object_add( &ca_factory, ca_statics_vtbl, &IID_ICurrentApp );
        object_add( &ca_factory, ca_consumables_vtbl, &IID_ICurrentAppWithConsumables );
        object_add( &ca_factory, ca_filtering_vtbl, &IID_ICurrentAppStaticsWithFiltering );
        object_add( &ca_factory, ca_statics2_vtbl, &IID_ICurrentApp2Statics );
        InitOnceComplete( &once, 0, NULL );
    }
    return (IActivationFactory *)&ca_factory.vtbl[0];
}
