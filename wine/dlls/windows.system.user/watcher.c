/*
 * Windows.System.UserWatcher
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

/* The one user (see main.c) is there from the start and never changes: a watcher that starts tells of it with Added, then
 * raises EnumerationCompleted, and nothing more comes until it is stopped. Without a watcher Microsoft.Xbox.GameChat fails,
 * and Gears of War: Ultimate Edition makes it again on every frame. */

#include "private.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(user);

struct changed_args
{
    IUserChangedEventArgs IUserChangedEventArgs_iface;
    IUser *user;
    LONG ref;
};

static inline struct changed_args *impl_from_IUserChangedEventArgs( IUserChangedEventArgs *iface )
{
    return CONTAINING_RECORD( iface, struct changed_args, IUserChangedEventArgs_iface );
}

static HRESULT WINAPI changed_args_QueryInterface( IUserChangedEventArgs *iface, REFIID iid, void **out )
{
    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IUserChangedEventArgs ))
    {
        IUserChangedEventArgs_AddRef( iface );
        *out = iface;
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI changed_args_AddRef( IUserChangedEventArgs *iface )
{
    return InterlockedIncrement( &impl_from_IUserChangedEventArgs( iface )->ref );
}

static ULONG WINAPI changed_args_Release( IUserChangedEventArgs *iface )
{
    struct changed_args *impl = impl_from_IUserChangedEventArgs( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        IUser_Release( impl->user );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI changed_args_GetIids( IUserChangedEventArgs *iface, ULONG *count, IID **iids )
{
    *count = 0;
    *iids = NULL;
    return S_OK;
}

static HRESULT WINAPI changed_args_GetRuntimeClassName( IUserChangedEventArgs *iface, HSTRING *name )
{
    return WindowsCreateString( RuntimeClass_Windows_System_UserChangedEventArgs,
                                ARRAY_SIZE(RuntimeClass_Windows_System_UserChangedEventArgs) - 1, name );
}

static HRESULT WINAPI changed_args_GetTrustLevel( IUserChangedEventArgs *iface, TrustLevel *level )
{
    *level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI changed_args_get_User( IUserChangedEventArgs *iface, IUser **value )
{
    if (!value) return E_POINTER;
    IUser_AddRef( (*value = impl_from_IUserChangedEventArgs( iface )->user) );
    return S_OK;
}

static const struct IUserChangedEventArgsVtbl changed_args_vtbl =
{
    changed_args_QueryInterface,
    changed_args_AddRef,
    changed_args_Release,
    changed_args_GetIids,
    changed_args_GetRuntimeClassName,
    changed_args_GetTrustLevel,
    changed_args_get_User,
};

struct watcher
{
    IUserWatcher IUserWatcher_iface;
    IUser *user;
    LONG ref;

    CRITICAL_SECTION cs;
    UserWatcherStatus status;

    struct list added;
    struct list removed;
    struct list updated;
    struct list changed;
    struct list changing;
    struct list enumerated;
    struct list stopped;
};

static inline struct watcher *impl_from_IUserWatcher( IUserWatcher *iface )
{
    return CONTAINING_RECORD( iface, struct watcher, IUserWatcher_iface );
}

static HRESULT WINAPI watcher_QueryInterface( IUserWatcher *iface, REFIID iid, void **out )
{
    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) || IsEqualGUID( iid, &IID_IUserWatcher ))
    {
        IUserWatcher_AddRef( iface );
        *out = iface;
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI watcher_AddRef( IUserWatcher *iface )
{
    return InterlockedIncrement( &impl_from_IUserWatcher( iface )->ref );
}

static ULONG WINAPI watcher_Release( IUserWatcher *iface )
{
    struct watcher *impl = impl_from_IUserWatcher( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    if (!ref)
    {
        typed_event_handlers_clear( &impl->added );
        typed_event_handlers_clear( &impl->removed );
        typed_event_handlers_clear( &impl->updated );
        typed_event_handlers_clear( &impl->changed );
        typed_event_handlers_clear( &impl->changing );
        typed_event_handlers_clear( &impl->enumerated );
        typed_event_handlers_clear( &impl->stopped );
        IUser_Release( impl->user );
        DeleteCriticalSection( &impl->cs );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI watcher_GetIids( IUserWatcher *iface, ULONG *count, IID **iids )
{
    *count = 0;
    *iids = NULL;
    return S_OK;
}

static HRESULT WINAPI watcher_GetRuntimeClassName( IUserWatcher *iface, HSTRING *name )
{
    return WindowsCreateString( RuntimeClass_Windows_System_UserWatcher,
                                ARRAY_SIZE(RuntimeClass_Windows_System_UserWatcher) - 1, name );
}

static HRESULT WINAPI watcher_GetTrustLevel( IUserWatcher *iface, TrustLevel *level )
{
    *level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI watcher_get_Status( IUserWatcher *iface, UserWatcherStatus *value )
{
    struct watcher *impl = impl_from_IUserWatcher( iface );

    if (!value) return E_POINTER;
    EnterCriticalSection( &impl->cs );
    *value = impl->status;
    LeaveCriticalSection( &impl->cs );
    return S_OK;
}

/* changes the status when it still is what the caller found: FALSE when a Start or Stop came in between */
static BOOL watcher_set_status( struct watcher *impl, UserWatcherStatus from, UserWatcherStatus to )
{
    BOOL ret;

    EnterCriticalSection( &impl->cs );
    if ((ret = impl->status == from)) impl->status = to;
    LeaveCriticalSection( &impl->cs );
    return ret;
}

static void CALLBACK watcher_enumerate( TP_CALLBACK_INSTANCE *instance, void *context )
{
    struct watcher *impl = context;
    IInspectable *sender = (IInspectable *)&impl->IUserWatcher_iface;
    struct changed_args *args;
    HRESULT init = RoInitialize( RO_INIT_MULTITHREADED );

    if ((args = calloc( 1, sizeof(*args) )))
    {
        args->IUserChangedEventArgs_iface.lpVtbl = &changed_args_vtbl;
        args->ref = 1;
        IUser_AddRef( (args->user = impl->user) );
        typed_event_handlers_notify( &impl->added, sender, (IInspectable *)&args->IUserChangedEventArgs_iface );
        IUserChangedEventArgs_Release( &args->IUserChangedEventArgs_iface );
    }
    if (watcher_set_status( impl, UserWatcherStatus_Started, UserWatcherStatus_EnumerationCompleted ))
        typed_event_handlers_notify( &impl->enumerated, sender, NULL );

    IUserWatcher_Release( &impl->IUserWatcher_iface );
    if (SUCCEEDED(init)) RoUninitialize();
}

static void CALLBACK watcher_stopped( TP_CALLBACK_INSTANCE *instance, void *context )
{
    struct watcher *impl = context;
    HRESULT init = RoInitialize( RO_INIT_MULTITHREADED );

    if (watcher_set_status( impl, UserWatcherStatus_Stopping, UserWatcherStatus_Stopped ))
        typed_event_handlers_notify( &impl->stopped, (IInspectable *)&impl->IUserWatcher_iface, NULL );

    IUserWatcher_Release( &impl->IUserWatcher_iface );
    if (SUCCEEDED(init)) RoUninitialize();
}

/* from: a bit for each status the call is allowed in */
static HRESULT watcher_change( struct watcher *impl, UINT32 from, UserWatcherStatus to, PTP_SIMPLE_CALLBACK callback )
{
    UserWatcherStatus old;
    HRESULT hr = S_OK;

    EnterCriticalSection( &impl->cs );
    old = impl->status;
    if (!(from & (1u << old))) hr = E_ILLEGAL_METHOD_CALL;
    else
    {
        impl->status = to;
        IUserWatcher_AddRef( &impl->IUserWatcher_iface );
        if (!TrySubmitThreadpoolCallback( callback, impl, NULL ))
        {
            hr = HRESULT_FROM_WIN32( GetLastError() );
            impl->status = old;
        }
    }
    LeaveCriticalSection( &impl->cs );

    if (FAILED(hr) && hr != E_ILLEGAL_METHOD_CALL) IUserWatcher_Release( &impl->IUserWatcher_iface );
    return hr;
}

static HRESULT WINAPI watcher_Start( IUserWatcher *iface )
{
    TRACE( "iface %p.\n", iface );
    return watcher_change( impl_from_IUserWatcher( iface ), (1u << UserWatcherStatus_Created) | (1u << UserWatcherStatus_Stopped) |
                           (1u << UserWatcherStatus_Aborted), UserWatcherStatus_Started, watcher_enumerate );
}

static HRESULT WINAPI watcher_Stop( IUserWatcher *iface )
{
    TRACE( "iface %p.\n", iface );
    return watcher_change( impl_from_IUserWatcher( iface ), (1u << UserWatcherStatus_Started) |
                           (1u << UserWatcherStatus_EnumerationCompleted), UserWatcherStatus_Stopping, watcher_stopped );
}

#define DEFINE_EVENT( name, type, field )                                                                               \
    static HRESULT WINAPI watcher_add_##name( IUserWatcher *iface, ITypedEventHandler_UserWatcher_##type *handler,      \
                                              EventRegistrationToken *token )                                           \
    {                                                                                                                   \
        if (!handler || !token) return E_POINTER;                                                                       \
        return typed_event_handlers_append( &impl_from_IUserWatcher( iface )->field,                                    \
                                            (ITypedEventHandler_IInspectable_IInspectable *)handler, token );           \
    }                                                                                                                   \
    static HRESULT WINAPI watcher_remove_##name( IUserWatcher *iface, EventRegistrationToken token )                    \
    {                                                                                                                   \
        return typed_event_handlers_remove( &impl_from_IUserWatcher( iface )->field, &token );                          \
    }

DEFINE_EVENT( Added, UserChangedEventArgs, added )
DEFINE_EVENT( Removed, UserChangedEventArgs, removed )
DEFINE_EVENT( Updated, UserChangedEventArgs, updated )
DEFINE_EVENT( AuthenticationStatusChanged, UserChangedEventArgs, changed )
DEFINE_EVENT( AuthenticationStatusChanging, UserAuthenticationStatusChangingEventArgs, changing )
DEFINE_EVENT( EnumerationCompleted, IInspectable, enumerated )
DEFINE_EVENT( Stopped, IInspectable, stopped )

static const struct IUserWatcherVtbl watcher_vtbl =
{
    watcher_QueryInterface,
    watcher_AddRef,
    watcher_Release,
    watcher_GetIids,
    watcher_GetRuntimeClassName,
    watcher_GetTrustLevel,
    watcher_get_Status,
    watcher_Start,
    watcher_Stop,
    watcher_add_Added,
    watcher_remove_Added,
    watcher_add_Removed,
    watcher_remove_Removed,
    watcher_add_Updated,
    watcher_remove_Updated,
    watcher_add_AuthenticationStatusChanged,
    watcher_remove_AuthenticationStatusChanged,
    watcher_add_AuthenticationStatusChanging,
    watcher_remove_AuthenticationStatusChanging,
    watcher_add_EnumerationCompleted,
    watcher_remove_EnumerationCompleted,
    watcher_add_Stopped,
    watcher_remove_Stopped,
};

HRESULT user_watcher_create( IUser *user, IUserWatcher **out )
{
    struct watcher *impl;

    *out = NULL;
    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    impl->IUserWatcher_iface.lpVtbl = &watcher_vtbl;
    impl->ref = 1;
    IUser_AddRef( (impl->user = user) );
    InitializeCriticalSection( &impl->cs );
    list_init( &impl->added );
    list_init( &impl->removed );
    list_init( &impl->updated );
    list_init( &impl->changed );
    list_init( &impl->changing );
    list_init( &impl->enumerated );
    list_init( &impl->stopped );
    *out = &impl->IUserWatcher_iface;
    return S_OK;
}
