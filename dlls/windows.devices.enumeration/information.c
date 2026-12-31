/* DeviceInformation implementation.
 *
 * Copyright 2025 Vibhav Pant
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

#include "roapi.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(enumeration);

struct device_information
{
    IDeviceInformation IDeviceInformation_iface;
    IDeviceInformation2 IDeviceInformation2_iface;
    LONG ref;

    IMap_HSTRING_IInspectable *properties;
    HSTRING id;
    HSTRING name;
    boolean enabled;
    DeviceInformationKind kind;
};

static inline struct device_information *impl_from_IDeviceInformation( IDeviceInformation *iface )
{
    return CONTAINING_RECORD( iface, struct device_information, IDeviceInformation_iface );
}

static HRESULT WINAPI device_information_QueryInterface( IDeviceInformation *iface, REFIID iid, void **out )
{
    TRACE( "iface %p, iid %s, out %p\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) ||
        IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) ||
        IsEqualGUID( iid, &IID_IDeviceInformation ))
    {
        IUnknown_AddRef( iface );
        *out = iface;
        return S_OK;
    }
    if (IsEqualGUID( iid, &IID_IDeviceInformation2 ))
    {
        IUnknown_AddRef( iface );
        *out = &impl_from_IDeviceInformation( iface )->IDeviceInformation2_iface;
        return S_OK;
    }

    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI device_information_AddRef( IDeviceInformation *iface )
{
    struct device_information *impl = impl_from_IDeviceInformation( iface );
    ULONG ref = InterlockedIncrement( &impl->ref );
    TRACE( "iface %p, ref %lu.\n", iface, ref );
    return ref;
}

static ULONG WINAPI device_information_Release( IDeviceInformation *iface )
{
    struct device_information *impl = impl_from_IDeviceInformation( iface );
    ULONG ref = InterlockedDecrement( &impl->ref );

    TRACE( "iface %p, ref %lu.\n", iface, ref );

    if (!ref)
    {
        if (impl->properties) IMap_HSTRING_IInspectable_Release( impl->properties );
        WindowsDeleteString( impl->id );
        WindowsDeleteString( impl->name );
        free( impl );
    }

    return ref;
}

static HRESULT WINAPI device_information_GetIids( IDeviceInformation *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids );
    return E_NOTIMPL;
}

static HRESULT WINAPI device_information_GetRuntimeClassName( IDeviceInformation *iface, HSTRING *class_name )
{
    const static WCHAR *name = RuntimeClass_Windows_Devices_Enumeration_DeviceInformation;
    TRACE( "iface %p, class_name %p\n", iface, class_name );
    return WindowsCreateString( name, wcslen( name ), class_name );
}

static HRESULT WINAPI device_information_GetTrustLevel( IDeviceInformation *iface, TrustLevel *trust_level )
{
    FIXME( "iface %p, trust_level %p stub!\n", iface, trust_level );
    return E_NOTIMPL;
}

static HRESULT WINAPI device_information_get_Id( IDeviceInformation *iface, HSTRING *id )
{
    struct device_information *impl = impl_from_IDeviceInformation( iface );
    TRACE( "iface %p, id %p\n", iface, id );
    return WindowsDuplicateString( impl->id, id );
}

static HRESULT WINAPI device_information_get_Name( IDeviceInformation *iface, HSTRING *name )
{
    struct device_information *impl = impl_from_IDeviceInformation( iface );
    TRACE( "iface %p, name %p\n", iface, name );
    return WindowsDuplicateString( impl->name, name );
}

static HRESULT WINAPI device_information_get_IsEnabled( IDeviceInformation *iface, boolean *value )
{
    struct device_information *impl = impl_from_IDeviceInformation( iface );
    TRACE( "iface %p, value %p\n", iface, value );
    *value = impl->enabled;
    return S_OK;
}

static HRESULT WINAPI device_information_IsDefault( IDeviceInformation *iface, boolean *value )
{
    TRACE( "iface %p, value %p\n", iface, value );
    *value = FALSE;     /* Windows 11 says so of the default loudspeaker, too */
    return S_OK;
}

static HRESULT WINAPI device_information_get_EnclosureLocation( IDeviceInformation *iface, IEnclosureLocation **location )
{
    TRACE( "iface %p, location %p\n", iface, location );
    *location = NULL;   /* nobody knows where it sits */
    return S_OK;
}

static HRESULT WINAPI device_information_get_Properties( IDeviceInformation *iface, IMapView_HSTRING_IInspectable **properties )
{
    struct device_information *impl = impl_from_IDeviceInformation( iface );
    TRACE( "iface %p, properties %p.\n", iface, properties );
    return IMap_HSTRING_IInspectable_GetView( impl->properties, properties );
}

static HRESULT WINAPI device_information_Update( IDeviceInformation *iface, IDeviceInformationUpdate *update )
{
    FIXME( "iface %p, update %p stub!\n", iface, update );
    return E_NOTIMPL;
}

static HRESULT WINAPI device_information_GetThumbnailAsync( IDeviceInformation *iface, IAsyncOperation_DeviceThumbnail **async )
{
    FIXME( "iface %p, async %p stub!\n", iface, async );
    return E_NOTIMPL;
}

static HRESULT WINAPI device_information_GetGlyphThumbnailAsync( IDeviceInformation *iface,
                                                                 IAsyncOperation_DeviceThumbnail **async )
{
    FIXME( "iface %p, async %p stub!\n", iface, async );
    return E_NOTIMPL;
}

static const struct IDeviceInformationVtbl device_information_vtbl =
{
    /* IUnknown */
    device_information_QueryInterface,
    device_information_AddRef,
    device_information_Release,
    /* IInspectable */
    device_information_GetIids,
    device_information_GetRuntimeClassName,
    device_information_GetTrustLevel,
    /* IDeviceInformation */
    device_information_get_Id,
    device_information_get_Name,
    device_information_get_IsEnabled,
    device_information_IsDefault,
    device_information_get_EnclosureLocation,
    device_information_get_Properties,
    device_information_Update,
    device_information_GetThumbnailAsync,
    device_information_GetGlyphThumbnailAsync,
};

DEFINE_IINSPECTABLE( device_information2, IDeviceInformation2, struct device_information, IDeviceInformation_iface );

static HRESULT WINAPI device_information2_get_Kind( IDeviceInformation2 *iface, DeviceInformationKind *value )
{
    struct device_information *impl = impl_from_IDeviceInformation2( iface );
    TRACE( "iface %p, value %p\n", iface, value );
    *value = impl->kind;
    return S_OK;
}

/* A device that is there without having been paired: nothing here pairs devices for programs yet. */
static HRESULT WINAPI pairing_QueryInterface( IDeviceInformationPairing *iface, REFIID iid, void **out )
{
    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || IsEqualGUID( iid, &IID_IAgileObject ) ||
        IsEqualGUID( iid, &IID_IDeviceInformationPairing ))
    {
        *out = iface;
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI pairing_AddRef( IDeviceInformationPairing *iface )
{
    return 2;
}

static ULONG WINAPI pairing_Release( IDeviceInformationPairing *iface )
{
    return 1;
}

static HRESULT WINAPI pairing_GetIids( IDeviceInformationPairing *iface, ULONG *iid_count, IID **iids )
{
    *iid_count = 0;
    *iids = NULL;
    return S_OK;
}

static HRESULT WINAPI pairing_GetRuntimeClassName( IDeviceInformationPairing *iface, HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.Devices.Enumeration.DeviceInformationPairing";
    return WindowsCreateString( name, ARRAY_SIZE( name ) - 1, class_name );
}

static HRESULT WINAPI pairing_GetTrustLevel( IDeviceInformationPairing *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI pairing_get_no( IDeviceInformationPairing *iface, boolean *value )
{
    *value = FALSE;
    return S_OK;
}

static HRESULT WINAPI pairing_PairAsync( IDeviceInformationPairing *iface, IInspectable **operation )
{
    FIXME( "iface %p, operation %p stub!\n", iface, operation );
    *operation = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI pairing_PairWithProtectionLevelAsync( IDeviceInformationPairing *iface, INT32 level, IInspectable **operation )
{
    FIXME( "iface %p, level %d, operation %p stub!\n", iface, level, operation );
    *operation = NULL;
    return E_NOTIMPL;
}

static const struct IDeviceInformationPairingVtbl pairing_vtbl =
{
    pairing_QueryInterface,
    pairing_AddRef,
    pairing_Release,
    pairing_GetIids,
    pairing_GetRuntimeClassName,
    pairing_GetTrustLevel,
    pairing_get_no,
    pairing_get_no,
    pairing_PairAsync,
    pairing_PairWithProtectionLevelAsync,
};

static HRESULT WINAPI device_information2_get_Pairing( IDeviceInformation2 *iface, IDeviceInformationPairing **value )
{
    static IDeviceInformationPairing pairing = { &pairing_vtbl };
    TRACE( "iface %p, value %p\n", iface, value );
    *value = &pairing;
    return S_OK;
}

static const struct IDeviceInformation2Vtbl device_information2_vtbl =
{
    device_information2_QueryInterface,
    device_information2_AddRef,
    device_information2_Release,
    /* IInspectable */
    device_information2_GetIids,
    device_information2_GetRuntimeClassName,
    device_information2_GetTrustLevel,
    /* IDeviceInformation2 */
    device_information2_get_Kind,
    device_information2_get_Pairing,
};

static const char *debugstr_DEVPROPKEY( const DEVPROPKEY *key )
{
    if (!key) return "(null)";
    return wine_dbg_sprintf( "{%s, %04lx}", debugstr_guid( &key->fmtid ), key->pid );
}

static HRESULT create_device_properties( const DEVPROPERTY *props, ULONG len, IMap_HSTRING_IInspectable **map )
{
    static const WCHAR *propertyset_name = RuntimeClass_Windows_Foundation_Collections_PropertySet;
    static const WCHAR *propertyvalue_name = RuntimeClass_Windows_Foundation_PropertyValue;

    IPropertyValueStatics *propval_statics = NULL;
    IPropertySet *propset;
    HSTRING_HEADER hdr;
    HSTRING str;
    HRESULT hr;
    ULONG i;

    TRACE( "props %p, len %lu, map %p.\n", props, len, map );

    WindowsCreateStringReference( propertyset_name, wcslen( propertyset_name ), &hdr, &str );
    if (FAILED(hr = RoActivateInstance( str, (IInspectable **)&propset ))) return hr;
    hr = IPropertySet_QueryInterface( propset, &IID_IMap_HSTRING_IInspectable, (void **)map );
    IPropertySet_Release( propset );
    if (FAILED(hr)) goto done;

    WindowsCreateStringReference( propertyvalue_name, wcslen( propertyvalue_name ), &hdr, &str );
    hr = RoGetActivationFactory( str, &IID_IPropertyValueStatics, (void **)&propval_statics );

    for (i = 0; SUCCEEDED(hr) && i < len; i++)
    {
        const DEVPROPERTY *prop = &props[i];
        const DEVPROPKEY *propkey = &prop->CompKey.Key;
        HSTRING canonical_name;
        IInspectable *val;
        boolean replaced;
        WCHAR *name;

        switch (prop->Type)
        {
        case DEVPROP_TYPE_BOOLEAN:
            hr = IPropertyValueStatics_CreateBoolean( propval_statics, !!*(DEVPROP_BOOLEAN *)prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_BYTE:
        case DEVPROP_TYPE_SBYTE:
            hr = IPropertyValueStatics_CreateUInt8( propval_statics, *(BYTE *)prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_UINT16:
            hr = IPropertyValueStatics_CreateUInt16( propval_statics, *(UINT16 *)prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_INT16:
            hr = IPropertyValueStatics_CreateInt16( propval_statics, *(INT16 *)prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_UINT32:
            hr = IPropertyValueStatics_CreateUInt32( propval_statics, *(UINT32 *)prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_INT32:
            hr = IPropertyValueStatics_CreateInt32( propval_statics, *(INT32 *)prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_UINT64:
            hr = IPropertyValueStatics_CreateUInt64( propval_statics, *(UINT64 *)prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_INT64:
            hr = IPropertyValueStatics_CreateInt64( propval_statics, *(INT64 *)prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_FLOAT:
            hr = IPropertyValueStatics_CreateSingle( propval_statics, *(FLOAT *)prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_DOUBLE:
            hr = IPropertyValueStatics_CreateDouble( propval_statics, *(DOUBLE *)prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_GUID:
            hr = IPropertyValueStatics_CreateGuid( propval_statics, *(GUID *)prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_FILETIME:
            hr = IPropertyValueStatics_CreateDateTime( propval_statics, *(DateTime *)prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_STRING:
        {
            WindowsCreateStringReference( prop->Buffer, wcslen( prop->Buffer ), &hdr, &str );
            hr = IPropertyValueStatics_CreateString( propval_statics, str, &val );
            break;
        }
        case DEVPROP_TYPE_BINARY:
            hr = IPropertyValueStatics_CreateUInt8Array( propval_statics, prop->BufferSize, prop->Buffer, &val );
            break;
        case DEVPROP_TYPE_EMPTY:        /* asked for, but the device has none: Windows has the name in the list without a value */
            val = NULL;
            break;
        default:
            FIXME("Unsupported DEVPROPTYPE: %#lx\n", prop->Type );
            continue;
        }
        if (FAILED(hr)) break;
        if (SUCCEEDED(hr = PSGetNameFromPropertyKey( (PROPERTYKEY *)propkey, &name )))
        {
            hr = WindowsCreateString( name, wcslen( name ), &canonical_name );
            CoTaskMemFree( name );
        }
        else if (hr == TYPE_E_ELEMENTNOTFOUND)
        {
            const GUID *fmtid = &propkey->fmtid;
            WCHAR buf[80];

            WARN( "Unknown property key: %s\n", debugstr_DEVPROPKEY( propkey ) );
            swprintf( buf, ARRAY_SIZE( buf ), L"{%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x} %lu", fmtid->Data1, fmtid->Data2, fmtid->Data3,
                      fmtid->Data4[0], fmtid->Data4[1], fmtid->Data4[2], fmtid->Data4[3], fmtid->Data4[4], fmtid->Data4[5], fmtid->Data4[6], fmtid->Data4[7], propkey->pid );
            hr = WindowsCreateString( buf, wcslen( buf ), &canonical_name );
        }

        if (SUCCEEDED(hr))
        {
            hr = IMap_HSTRING_IInspectable_Insert( *map, canonical_name, val, &replaced );
            WindowsDeleteString( canonical_name );
        }
        if (val) IInspectable_Release( val );
    }

done:
    if (propval_statics) IPropertyValueStatics_Release( propval_statics );
    if (FAILED(hr) && *map) IMap_HSTRING_IInspectable_Release( *map );
    return hr;
}

static const char *debugstr_DEV_OBJECT_TYPE( DEV_OBJECT_TYPE type )
{
    static const char *str[] = {
        "DevObjectTypeUnknown",
        "DevObjectTypeDeviceInterface",
        "DevObjectTypeDeviceContainer",
        "DevObjectTypeDevice",
        "DevObjectTypeDeviceInterfaceClass",
        "DevObjectTypeAEP",
        "DevObjectTypeAEPContainer",
        "DevObjectTypeDeviceInstallerClass",
        "DevObjectTypeDeviceInterfaceDisplay",
        "DevObjectTypeDeviceContainerDisplay",
        "DevObjectTypeAEPService",
        "DevObjectTypeDevicePanel",
        "DevObjectTypeAEPProtocol",
    };
    if (type >= ARRAY_SIZE( str )) return wine_dbg_sprintf( "(unknown %d)", type );
    return wine_dbg_sprintf( "%s", str[type] );
}

static const char *debugstr_DEV_OBJECT( const DEV_OBJECT *obj )
{
    if (!obj) return "(null)";
    return wine_dbg_sprintf( "{%s, %s, %lu, %p}", debugstr_DEV_OBJECT_TYPE( obj->ObjectType ), debugstr_w( obj->pszObjectId ), obj->cPropertyCount,
                             obj->pProperties );
}

static const DEVPROPERTY *find_property( const DEV_OBJECT *obj, const DEVPROPKEY *key )
{
    for (ULONG i = 0; i < obj->cPropertyCount; i++)
        if (IsEqualDevPropKey( obj->pProperties[i].CompKey.Key, *key )) return &obj->pProperties[i];
    return NULL;
}

/* asked = the properties the program wants; those the device does not have are in the list without a value */
HRESULT device_information_create( const DEV_OBJECT *obj, const DEVPROPCOMPKEY *asked, ULONG asked_len, DeviceInformationKind kind, IDeviceInformation **info )
{
    static const DEVPROPKEY name_key = {{0xb725f130,0x47ef,0x101a,{0xa5,0xf1,0x02,0x60,0x8c,0x9e,0xeb,0xac}},10};
    static const DEVPROPKEY enabled_key = {{0x026e516e,0xb814,0x414b,{0x83,0xcd,0x85,0x6d,0x6f,0xef,0x48,0x22}},3};
    static const DEVPROPKEY default_key = {{0x78c34fc8,0x104a,0x4aca,{0x9e,0xa4,0x52,0x4d,0x52,0x99,0x6e,0x57}},86};
    struct device_information *impl;
    DEVPROPERTY *props, empty = {0};
    const DEVPROPERTY *prop;
    DEVPROP_BOOLEAN no = DEVPROP_FALSE;
    ULONG count = 0;
    HRESULT hr;

    TRACE( "obj %s, info %p\n", debugstr_DEV_OBJECT( obj ), info );

    if (!(impl = calloc( 1, sizeof(*impl) ))) return E_OUTOFMEMORY;
    if (!(props = calloc( asked_len + 1, sizeof(*props) )))
    {
        free( impl );
        return E_OUTOFMEMORY;
    }
    for (ULONG i = 0; i < asked_len; i++)
    {
        if ((prop = find_property( obj, &asked[i].Key )) && prop->Type == DEVPROP_TYPE_EMPTY) prop = NULL;
        if (prop) props[count] = *prop;
        else props[count] = empty;
        props[count].CompKey = asked[i];
        if (!prop && IsEqualDevPropKey( asked[i].Key, default_key ))
        {
            props[count].Type = DEVPROP_TYPE_BOOLEAN;
            props[count].BufferSize = sizeof(no);
            props[count].Buffer = &no;
        }
        count++;
    }
    impl->IDeviceInformation_iface.lpVtbl = &device_information_vtbl;
    impl->IDeviceInformation2_iface.lpVtbl = &device_information2_vtbl;
    impl->ref = 1;
    impl->kind = kind;
    if ((prop = find_property( obj, &enabled_key )) && prop->Type == DEVPROP_TYPE_BOOLEAN) impl->enabled = !!*(DEVPROP_BOOLEAN *)prop->Buffer;
    if ((prop = find_property( obj, &name_key )) && prop->Type == DEVPROP_TYPE_STRING) WindowsCreateString( prop->Buffer, wcslen( prop->Buffer ), &impl->name );
    hr = asked_len ? create_device_properties( props, count, &impl->properties ) : create_device_properties( obj->pProperties, obj->cPropertyCount, &impl->properties );
    free( props );
    if (FAILED(hr))
    {
        WindowsDeleteString( impl->name );
        free( impl );
        return hr;
    }

    if (FAILED(hr = WindowsCreateString( obj->pszObjectId, wcslen( obj->pszObjectId ), &impl->id )))
    {
        IMap_HSTRING_IInspectable_Release( impl->properties );
        WindowsDeleteString( impl->name );
        free( impl );
        return hr;
    }

    *info = &impl->IDeviceInformation_iface;
    TRACE( "created DeviceInformation %p\n", impl );
    return S_OK;
}
