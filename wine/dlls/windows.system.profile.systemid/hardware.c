/* WinRT Windows.System.Profile.SystemIdentification Implementation
 *
 * Copyright 2026 the wine-uwp contributors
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

#include "private.h"
#include "appmodel.h"
#include "initguid.h"
#include "robuffer.h"

WINE_DEFAULT_DEBUG_CHANNEL(systemid);

LONG WINAPI GetCurrentPackageFamilyName( UINT32 *length, WCHAR *name );

struct hardware_id_statics
{
    IActivationFactory IActivationFactory_iface;
    IHardwareIdentificationStatics IHardwareIdentificationStatics_iface;
    LONG ref;
};

static inline struct hardware_id_statics *impl_from_IActivationFactory( IActivationFactory *iface )
{
    return CONTAINING_RECORD( iface, struct hardware_id_statics, IActivationFactory_iface );
}

static HRESULT WINAPI factory_QueryInterface( IActivationFactory *iface, REFIID iid, void **out )
{
    struct hardware_id_statics *impl = impl_from_IActivationFactory( iface );

    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) ||
        IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IActivationFactory ))
    {
        *out = &impl->IActivationFactory_iface;
        IInspectable_AddRef( *out );
        return S_OK;
    }

    if (IsEqualGUID( iid, &IID_IHardwareIdentificationStatics ))
    {
        *out = &impl->IHardwareIdentificationStatics_iface;
        IInspectable_AddRef( *out );
        return S_OK;
    }

    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI factory_AddRef( IActivationFactory *iface )
{
    struct hardware_id_statics *impl = impl_from_IActivationFactory( iface );
    ULONG ref = InterlockedIncrement( &impl->ref );
    TRACE( "iface %p, ref %lu.\n", iface, ref );
    return ref;
}

static ULONG WINAPI factory_Release( IActivationFactory *iface )
{
    struct hardware_id_statics *impl = impl_from_IActivationFactory( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );
    TRACE( "iface %p, ref %lu.\n", iface, ref );
    return ref;
}

static HRESULT WINAPI factory_GetIids( IActivationFactory *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids );
    return E_NOTIMPL;
}

static HRESULT WINAPI factory_GetRuntimeClassName( IActivationFactory *iface, HSTRING *class_name )
{
    FIXME( "iface %p, class_name %p stub!\n", iface, class_name );
    return E_NOTIMPL;
}

static HRESULT WINAPI factory_GetTrustLevel( IActivationFactory *iface, TrustLevel *trust_level )
{
    FIXME( "iface %p, trust_level %p stub!\n", iface, trust_level );
    return E_NOTIMPL;
}

static HRESULT WINAPI factory_ActivateInstance( IActivationFactory *iface, IInspectable **instance )
{
    FIXME( "iface %p, instance %p stub!\n", iface, instance );
    return E_NOTIMPL;
}

static const struct IActivationFactoryVtbl factory_vtbl =
{
    factory_QueryInterface,
    factory_AddRef,
    factory_Release,
    /* IInspectable methods */
    factory_GetIids,
    factory_GetRuntimeClassName,
    factory_GetTrustLevel,
    /* IActivationFactory methods */
    factory_ActivateInstance,
};

struct hardware_token
{
    IHardwareToken IHardwareToken_iface;
    LONG ref;

    IBuffer *id;
    IBuffer *signature;
    IBuffer *certificate;
};

static inline struct hardware_token *impl_from_IHardwareToken( IHardwareToken *iface )
{
    return CONTAINING_RECORD( iface, struct hardware_token, IHardwareToken_iface );
}

static HRESULT WINAPI hardware_token_QueryInterface( IHardwareToken *iface, REFIID iid, void **out )
{
    struct hardware_token *impl = impl_from_IHardwareToken( iface );

    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) ||
        IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IHardwareToken ))
    {
        *out = &impl->IHardwareToken_iface;
        IInspectable_AddRef( *out );
        return S_OK;
    }

    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI hardware_token_AddRef( IHardwareToken *iface )
{
    struct hardware_token *impl = impl_from_IHardwareToken( iface );
    ULONG ref = InterlockedIncrement( &impl->ref );
    TRACE( "iface %p increasing refcount to %lu.\n", iface, ref );
    return ref;
}

static ULONG WINAPI hardware_token_Release( IHardwareToken *iface )
{
    struct hardware_token *impl = impl_from_IHardwareToken( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    TRACE( "iface %p decreasing refcount to %lu.\n", iface, ref );

    if (!ref)
    {
        IBuffer_Release( impl->id );
        IBuffer_Release( impl->signature );
        IBuffer_Release( impl->certificate );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI hardware_token_GetIids( IHardwareToken *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids );
    return E_NOTIMPL;
}

static HRESULT WINAPI hardware_token_GetRuntimeClassName( IHardwareToken *iface, HSTRING *class_name )
{
    FIXME( "iface %p, class_name %p stub!\n", iface, class_name );
    return E_NOTIMPL;
}

static HRESULT WINAPI hardware_token_GetTrustLevel( IHardwareToken *iface, TrustLevel *trust_level )
{
    FIXME( "iface %p, trust_level %p stub!\n", iface, trust_level );
    return E_NOTIMPL;
}

static HRESULT WINAPI hardware_token_get_Id( IHardwareToken *iface, IBuffer **value )
{
    struct hardware_token *impl = impl_from_IHardwareToken( iface );

    TRACE( "iface %p, value %p\n", iface, value );

    if (!value) return E_INVALIDARG;
    IBuffer_AddRef( (*value = impl->id) );
    return S_OK;
}

static HRESULT WINAPI hardware_token_get_Signature( IHardwareToken *iface, IBuffer **value )
{
    struct hardware_token *impl = impl_from_IHardwareToken( iface );

    TRACE( "iface %p, value %p\n", iface, value );

    if (!value) return E_INVALIDARG;
    IBuffer_AddRef( (*value = impl->signature) );
    return S_OK;
}

static HRESULT WINAPI hardware_token_get_Certificate( IHardwareToken *iface, IBuffer **value )
{
    struct hardware_token *impl = impl_from_IHardwareToken( iface );

    TRACE( "iface %p, value %p\n", iface, value );

    if (!value) return E_INVALIDARG;
    IBuffer_AddRef( (*value = impl->certificate) );
    return S_OK;
}

static const struct IHardwareTokenVtbl hardware_token_vtbl =
{
    hardware_token_QueryInterface,
    hardware_token_AddRef,
    hardware_token_Release,
    /* IInspectable methods */
    hardware_token_GetIids,
    hardware_token_GetRuntimeClassName,
    hardware_token_GetTrustLevel,
    /* IHardwareToken methods */
    hardware_token_get_Id,
    hardware_token_get_Signature,
    hardware_token_get_Certificate,
};

DEFINE_IINSPECTABLE( hardware_id_statics, IHardwareIdentificationStatics, struct hardware_id_statics, IActivationFactory_iface )

static HRESULT create_buffer( const void *data, UINT32 size, IBuffer **buffer )
{
    static const WCHAR name[] = L"Windows.Storage.Streams.Buffer";
    IBufferByteAccess *access = NULL;
    IBufferFactory *factory = NULL;
    HSTRING str = NULL;
    BYTE *bytes;
    HRESULT hr;

    *buffer = NULL;
    hr = WindowsCreateString( name, ARRAY_SIZE(name) - 1, &str );
    if (SUCCEEDED(hr)) hr = RoGetActivationFactory( str, &IID_IBufferFactory, (void **)&factory );
    if (SUCCEEDED(hr)) hr = IBufferFactory_Create( factory, size, buffer );
    if (SUCCEEDED(hr) && size)
    {
        hr = IBuffer_QueryInterface( *buffer, &IID_IBufferByteAccess, (void **)&access );
        if (SUCCEEDED(hr)) hr = IBufferByteAccess_Buffer( access, &bytes );
        if (SUCCEEDED(hr)) memcpy( bytes, data, size );
        if (SUCCEEDED(hr)) hr = IBuffer_put_Length( *buffer, size );
        if (access) IBufferByteAccess_Release( access );
    }
    if (FAILED(hr) && *buffer)
    {
        IBuffer_Release( *buffer );
        *buffer = NULL;
    }
    if (factory) IBufferFactory_Release( factory );
    WindowsDeleteString( str );
    return hr;
}

/* The id is a list of components, a 16-bit kind and a 16-bit value each, which are stable on one machine and differ
 * between publishers. Derive the values from the prefix's machine GUID and the package instead of the hardware's own
 * serial numbers. */
static HRESULT create_hardware_id( IBuffer **id )
{
    static const WORD kinds[] = { 1 /* processor */, 2 /* memory */, 3 /* disk */, 9 /* BIOS */ };
    WCHAR seed[64 + PACKAGE_FAMILY_NAME_MAX_LENGTH + 1] = {0};
    WORD components[ARRAY_SIZE(kinds)][2];
    UINT32 len = PACKAGE_FAMILY_NAME_MAX_LENGTH + 1;
    DWORD size = 64 * sizeof(WCHAR);
    UINT32 hash;
    int i, j;

    RegGetValueW( HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Cryptography", L"MachineGuid",
                  RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, NULL, seed, &size );
    if (GetCurrentPackageFamilyName( &len, seed + 64 )) seed[64] = 0;

    for (i = 0; i < ARRAY_SIZE(kinds); i++)
    {
        hash = (2166136261u ^ kinds[i]) * 16777619;
        for (j = 0; j < ARRAY_SIZE(seed); j++) hash = (hash ^ seed[j]) * 16777619;
        components[i][0] = kinds[i];
        components[i][1] = hash ^ (hash >> 16);
    }
    return create_buffer( components, sizeof(components), id );
}

static HRESULT WINAPI hardware_id_statics_GetPackageSpecificToken( IHardwareIdentificationStatics *iface, IBuffer *nonce,
                                                                   IHardwareToken **token )
{
    struct hardware_token *impl;
    HRESULT hr;

    FIXME( "iface %p, nonce %p, token %p: the token is not signed.\n", iface, nonce, token );

    if (!token) return E_INVALIDARG;
    *token = NULL;
    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;

    impl->IHardwareToken_iface.lpVtbl = &hardware_token_vtbl;
    impl->ref = 1;
    hr = create_hardware_id( &impl->id );
    if (SUCCEEDED(hr)) hr = create_buffer( NULL, 0, &impl->signature );
    if (SUCCEEDED(hr)) hr = create_buffer( NULL, 0, &impl->certificate );
    if (FAILED(hr))
    {
        if (impl->id) IBuffer_Release( impl->id );
        if (impl->signature) IBuffer_Release( impl->signature );
        free( impl );
        return hr;
    }

    *token = &impl->IHardwareToken_iface;
    return S_OK;
}

static const struct IHardwareIdentificationStaticsVtbl hardware_id_statics_vtbl =
{
    hardware_id_statics_QueryInterface,
    hardware_id_statics_AddRef,
    hardware_id_statics_Release,
    /* IInspectable methods */
    hardware_id_statics_GetIids,
    hardware_id_statics_GetRuntimeClassName,
    hardware_id_statics_GetTrustLevel,
    /* IHardwareIdentificationStatics methods */
    hardware_id_statics_GetPackageSpecificToken,
};

static struct hardware_id_statics hardware_id_statics =
{
    {&factory_vtbl},
    {&hardware_id_statics_vtbl},
    1,
};

IActivationFactory *hardware_id_factory = &hardware_id_statics.IActivationFactory_iface;
