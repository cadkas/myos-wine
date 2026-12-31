/* WinRT Windows.UI Implementation
 *
 * Copyright (C) 2023 Mohamad Al-Jaf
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
#include "initguid.h"
#include "weakref.h"

#include "wine/debug.h"
#include "wine/list.h"

WINE_DEFAULT_DEBUG_CHANNEL(ui);

struct uisettings
{
    IUISettings IUISettings_iface;
    IUISettings2 IUISettings2_iface;
    IUISettings3 IUISettings3_iface;
    IUISettings4 IUISettings4_iface;
    IUISettings5 IUISettings5_iface;
    IUISettings6 IUISettings6_iface;
    struct weak_reference_source weak_reference_source;
    struct list entry, listeners;
};

#ifndef SPI_GETMESSAGEDURATION
#define SPI_GETMESSAGEDURATION 0x2016
#define SPI_GETCARETBROWSING 0x104c
#endif

/* MyOS (0248): who wants to be told of changes.  Colours change while programs run (light and dark), the registry tells of it;
 * the others stay as they are. */
enum setting { TEXT_SIZE, COLOURS, EFFECTS, SCROLL_BARS, ANIMATIONS, MESSAGES };

struct listener
{
    struct list entry;
    enum setting what;
    INT64 token;
    ITypedEventHandler_UISettings_IInspectable *handler;    /* the arguments of the others look alike */
};

static CRITICAL_SECTION settings_cs;
static CRITICAL_SECTION_DEBUG settings_cs_debug =
{
    0, 0, &settings_cs,
    { &settings_cs_debug.ProcessLocksList, &settings_cs_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": settings_cs") }
};
static CRITICAL_SECTION settings_cs = { &settings_cs_debug, -1, 0, 0, 0, 0 };
static struct list heard_objects = LIST_INIT( heard_objects );

static DWORD setting_from_registry( const WCHAR *subkey, const WCHAR *name, DWORD otherwise )
{
    DWORD value, size = sizeof(value);

    if (RegGetValueW( HKEY_CURRENT_USER, subkey, name, RRF_RT_REG_DWORD, NULL, &value, &size )) return otherwise;
    return value;
}

static HKEY theme_key;
static HANDLE theme_event;
static DWORD theme_seen;

static DWORD theme_now(void)
{
    return setting_from_registry( L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", 1 );
}

static void CALLBACK theme_changed( void *context, BOOLEAN timeout )
{
    struct call { IInspectable *sender; ITypedEventHandler_UISettings_IInspectable *handler; } *calls = NULL, *more;
    struct uisettings *object;
    struct listener *listener;
    UINT count = 0, i;
    DWORD theme;

    RegNotifyChangeKeyValue( theme_key, TRUE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC, theme_event, TRUE );
    theme = theme_now();
    EnterCriticalSection( &settings_cs );
    if (theme != theme_seen)
    {
        theme_seen = theme;
        LIST_FOR_EACH_ENTRY( object, &heard_objects, struct uisettings, entry )
        {
            LIST_FOR_EACH_ENTRY( listener, &object->listeners, struct listener, entry )
            {
                IInspectable *sender = NULL;

                if (listener->what != COLOURS) continue;
                /* the object may be on its way out: its last reference is given back before it leaves the list */
                IWeakReference_Resolve( object->weak_reference_source.weak_reference, &IID_IInspectable, &sender );
                if (!sender) break;
                if (!(more = realloc( calls, (count + 1) * sizeof(*calls) )))
                {
                    IInspectable_Release( sender );
                    break;
                }
                calls = more;
                calls[count].sender = sender;
                calls[count].handler = listener->handler;
                ITypedEventHandler_UISettings_IInspectable_AddRef( listener->handler );
                count++;
            }
        }
    }
    LeaveCriticalSection( &settings_cs );
    for (i = 0; i < count; i++)
    {
        ITypedEventHandler_UISettings_IInspectable_Invoke( calls[i].handler, (IUISettings *)calls[i].sender, NULL );
        ITypedEventHandler_UISettings_IInspectable_Release( calls[i].handler );
        IInspectable_Release( calls[i].sender );
    }
    free( calls );
}

static BOOL WINAPI watch_theme( INIT_ONCE *once, void *param, void **context )
{
    HANDLE wait;

    if (RegCreateKeyExW( HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, NULL, 0,
                         KEY_NOTIFY | KEY_READ, NULL, &theme_key, NULL )) return TRUE;
    theme_seen = theme_now();
    if (!(theme_event = CreateEventW( NULL, FALSE, FALSE, NULL ))) return TRUE;
    RegisterWaitForSingleObject( &wait, theme_event, theme_changed, NULL, INFINITE, WT_EXECUTELONGFUNCTION );
    RegNotifyChangeKeyValue( theme_key, TRUE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC, theme_event, TRUE );
    return TRUE;
}

static HRESULT add_listener( struct uisettings *impl, enum setting what, void *handler, EventRegistrationToken *cookie )
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    static LONG64 last;
    struct listener *listener;

    TRACE( "object %p, setting %u, handler %p, cookie %p.\n", impl, what, handler, cookie );

    if (!handler || !cookie) return E_INVALIDARG;
    if (!(listener = calloc( 1, sizeof(*listener) ))) return E_OUTOFMEMORY;
    if (what == COLOURS) InitOnceExecuteOnce( &once, watch_theme, NULL, NULL );
    listener->what = what;
    listener->token = InterlockedIncrement64( &last );
    listener->handler = handler;
    ITypedEventHandler_UISettings_IInspectable_AddRef( listener->handler );
    cookie->value = listener->token;
    EnterCriticalSection( &settings_cs );
    if (list_empty( &impl->listeners )) list_add_tail( &heard_objects, &impl->entry );
    list_add_tail( &impl->listeners, &listener->entry );
    LeaveCriticalSection( &settings_cs );
    return S_OK;
}

/* token 0: all of them */
static HRESULT remove_listener( struct uisettings *impl, INT64 token )
{
    struct listener *listener, *next;
    struct list gone = LIST_INIT( gone );

    EnterCriticalSection( &settings_cs );
    LIST_FOR_EACH_ENTRY_SAFE( listener, next, &impl->listeners, struct listener, entry )
    {
        if (token && listener->token != token) continue;
        list_remove( &listener->entry );
        list_add_tail( &gone, &listener->entry );
    }
    if (!list_empty( &gone ) && list_empty( &impl->listeners )) list_remove( &impl->entry );
    LeaveCriticalSection( &settings_cs );
    LIST_FOR_EACH_ENTRY_SAFE( listener, next, &gone, struct listener, entry )
    {
        ITypedEventHandler_UISettings_IInspectable_Release( listener->handler );
        free( listener );
    }
    return S_OK;
}

static inline struct uisettings *impl_from_IUISettings( IUISettings *iface )
{
    return CONTAINING_RECORD( iface, struct uisettings, IUISettings_iface );
}

static HRESULT WINAPI uisettings_QueryInterface( IUISettings *iface, REFIID iid, void **out )
{
    struct uisettings *impl = impl_from_IUISettings( iface );

    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    *out = NULL;

    if (IsEqualGUID( iid, &IID_IUnknown ) ||
        IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) ||
        IsEqualGUID( iid, &IID_IUISettings ))
    {
        *out = &impl->IUISettings_iface;
    }
    else if (IsEqualGUID( iid, &IID_IUISettings2 ))
    {
        *out = &impl->IUISettings2_iface;
    }
    else if (IsEqualGUID( iid, &IID_IUISettings3 ))
    {
        *out = &impl->IUISettings3_iface;
    }
    else if (IsEqualGUID( iid, &IID_IUISettings4 ))
    {
        *out = &impl->IUISettings4_iface;
    }
    else if (IsEqualGUID( iid, &IID_IUISettings5 ))
    {
        *out = &impl->IUISettings5_iface;
    }
    else if (IsEqualGUID( iid, &IID_IUISettings6 ))
    {
        *out = &impl->IUISettings6_iface;
    }
    else if (IsEqualGUID( iid, &IID_IWeakReferenceSource ))
    {
        *out = &impl->weak_reference_source.IWeakReferenceSource_iface;
    }

    if (!*out)
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        return E_NOINTERFACE;
    }

    IUnknown_AddRef( (IUnknown*)*out );
    return S_OK;
}

static ULONG WINAPI uisettings_AddRef( IUISettings *iface )
{
    struct uisettings *impl = impl_from_IUISettings( iface );
    ULONG ref = weak_reference_strong_add_ref( &impl->weak_reference_source );
    TRACE( "iface %p, ref %lu.\n", iface, ref );
    return ref;
}

static ULONG WINAPI uisettings_Release( IUISettings *iface )
{
    struct uisettings *impl = impl_from_IUISettings( iface );
    ULONG ref = weak_reference_strong_release( &impl->weak_reference_source );

    TRACE( "iface %p, ref %lu.\n", iface, ref );

    if (!ref)
    {
        remove_listener( impl, 0 );
        free( impl );
    }
    return ref;
}

static HRESULT WINAPI uisettings_GetIids( IUISettings *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids );
    return E_NOTIMPL;
}

static HRESULT WINAPI uisettings_GetRuntimeClassName( IUISettings *iface, HSTRING *class_name )
{
    static const WCHAR name[] = L"Windows.UI.ViewManagement.UISettings";

    return WindowsCreateString( name, ARRAY_SIZE(name) - 1, class_name );
}

static HRESULT WINAPI uisettings_GetTrustLevel( IUISettings *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI uisettings_get_HandPreference( IUISettings *iface, enum HandPreference *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    *value = GetSystemMetrics( SM_MENUDROPALIGNMENT ) ? HandPreference_RightHanded : HandPreference_LeftHanded;
    return S_OK;
}

static HRESULT WINAPI uisettings_get_CursorSize( IUISettings *iface, struct Size *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    value->Width = GetSystemMetrics( SM_CXCURSOR );
    value->Height = GetSystemMetrics( SM_CYCURSOR );
    return S_OK;
}

static HRESULT WINAPI uisettings_get_ScrollBarSize( IUISettings *iface, struct Size *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    value->Width = GetSystemMetrics( SM_CXVSCROLL );
    value->Height = GetSystemMetrics( SM_CYHSCROLL );
    return S_OK;
}

static HRESULT WINAPI uisettings_get_ScrollBarArrowSize( IUISettings *iface, struct Size *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    value->Width = GetSystemMetrics( SM_CXHSCROLL );
    value->Height = GetSystemMetrics( SM_CYVSCROLL );
    return S_OK;
}

static HRESULT WINAPI uisettings_get_ScrollBarThumbBoxSize( IUISettings *iface, struct Size *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    value->Width = GetSystemMetrics( SM_CXHTHUMB );
    value->Height = GetSystemMetrics( SM_CYVTHUMB );
    return S_OK;
}

static HRESULT WINAPI uisettings_get_MessageDuration( IUISettings *iface, UINT32 *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    if (!SystemParametersInfoW( SPI_GETMESSAGEDURATION, 0, value, 0 )) *value = 5;
    return S_OK;
}

static HRESULT WINAPI uisettings_get_AnimationsEnabled( IUISettings *iface, boolean *value )
{
    BOOL enabled, ret;

    TRACE( "iface %p, value %p.\n", iface, value );

    ret = SystemParametersInfoW( SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0 );
    if (!ret) return E_FAIL;

    *value = !!enabled;
    return S_OK;
}

static HRESULT WINAPI uisettings_get_CaretBrowsingEnabled( IUISettings *iface, boolean *value )
{
    BOOL enabled = FALSE;

    TRACE( "iface %p, value %p.\n", iface, value );
    SystemParametersInfoW( SPI_GETCARETBROWSING, 0, &enabled, 0 );
    *value = !!enabled;
    return S_OK;
}

static HRESULT WINAPI uisettings_get_CaretBlinkRate( IUISettings *iface, UINT32 *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    *value = GetCaretBlinkTime();
    return S_OK;
}

static HRESULT WINAPI uisettings_get_CaretWidth( IUISettings *iface, UINT32 *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    if (!SystemParametersInfoW( SPI_GETCARETWIDTH, 0, value, 0 )) *value = 1;
    return S_OK;
}

static HRESULT WINAPI uisettings_get_DoubleClickTime( IUISettings *iface, UINT32 *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    *value = GetDoubleClickTime();
    return S_OK;
}

static HRESULT WINAPI uisettings_get_MouseHoverTime( IUISettings *iface, UINT32 *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    if (!SystemParametersInfoW( SPI_GETMOUSEHOVERTIME, 0, value, 0 )) *value = 400;
    return S_OK;
}

static void colorref_to_winui_color( COLORREF colorref, Color *color )
{
    color->A = 255;
    color->R = GetRValue( colorref );
    color->G = GetGValue( colorref );
    color->B = GetBValue( colorref );
}

static HRESULT WINAPI uisettings_UIElementColor( IUISettings *iface, enum UIElementType element, struct Color *value )
{
    TRACE( "iface %p, element %d value %p.\n", iface, element, value );

    switch (element)
    {
#define X( element_type, syscolor_index )                                \
    case element_type:                                                   \
        colorref_to_winui_color( GetSysColor( syscolor_index ), value ); \
        break;

    X( UIElementType_ActiveCaption, COLOR_ACTIVECAPTION )
    X( UIElementType_Background, COLOR_BACKGROUND )
    X( UIElementType_ButtonFace, COLOR_BTNFACE )
    X( UIElementType_ButtonText, COLOR_BTNTEXT )
    X( UIElementType_CaptionText, COLOR_CAPTIONTEXT )
    X( UIElementType_GrayText, COLOR_GRAYTEXT )
    X( UIElementType_Highlight, COLOR_HIGHLIGHT )
    X( UIElementType_HighlightText, COLOR_HIGHLIGHTTEXT )
    X( UIElementType_Hotlight, COLOR_HOTLIGHT )
    X( UIElementType_InactiveCaption, COLOR_INACTIVECAPTION )
    X( UIElementType_InactiveCaptionText, COLOR_INACTIVECAPTIONTEXT )
    X( UIElementType_Window, COLOR_WINDOW )
    X( UIElementType_WindowText, COLOR_WINDOWTEXT )

#undef X
    default:
        memset( value, 0, sizeof(*value) );
        break;
    }

    return S_OK;
}

static const struct IUISettingsVtbl uisettings_vtbl =
{
    uisettings_QueryInterface,
    uisettings_AddRef,
    uisettings_Release,

    /* IInspectable methods */
    uisettings_GetIids,
    uisettings_GetRuntimeClassName,
    uisettings_GetTrustLevel,

    /* IUISettings methods */
    uisettings_get_HandPreference,
    uisettings_get_CursorSize,
    uisettings_get_ScrollBarSize,
    uisettings_get_ScrollBarArrowSize,
    uisettings_get_ScrollBarThumbBoxSize,
    uisettings_get_MessageDuration,
    uisettings_get_AnimationsEnabled,
    uisettings_get_CaretBrowsingEnabled,
    uisettings_get_CaretBlinkRate,
    uisettings_get_CaretWidth,
    uisettings_get_DoubleClickTime,
    uisettings_get_MouseHoverTime,
    uisettings_UIElementColor
};

DEFINE_IINSPECTABLE( uisettings2, IUISettings2, struct uisettings, IUISettings_iface );

static HRESULT WINAPI uisettings2_get_TextScaleFactor( IUISettings2 *iface, DOUBLE *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    *value = min( max( setting_from_registry( L"Software\\Microsoft\\Accessibility", L"TextScaleFactor", 100 ), 100 ), 225 ) / 100.0;
    return S_OK;
}

static HRESULT WINAPI uisettings2_add_TextScaleFactorChanged( IUISettings2 *iface, ITypedEventHandler_UISettings_IInspectable *handler,
        EventRegistrationToken *cookie )
{
    return add_listener( impl_from_IUISettings2( iface ), TEXT_SIZE, handler, cookie );
}

static HRESULT WINAPI uisettings2_remove_TextScaleFactorChanged( IUISettings2 *iface, EventRegistrationToken cookie )
{
    return remove_listener( impl_from_IUISettings2( iface ), cookie.value );
}

static const struct IUISettings2Vtbl uisettings2_vtbl =
{
    uisettings2_QueryInterface,
    uisettings2_AddRef,
    uisettings2_Release,

    /* IInspectable methods */
    uisettings2_GetIids,
    uisettings2_GetRuntimeClassName,
    uisettings2_GetTrustLevel,

    /* IUISettings2 methods */
    uisettings2_get_TextScaleFactor,
    uisettings2_add_TextScaleFactorChanged,
    uisettings2_remove_TextScaleFactorChanged
};

DEFINE_IINSPECTABLE( uisettings3, IUISettings3, struct uisettings, IUISettings_iface );

static DWORD get_app_theme(void)
{
    static const WCHAR *subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    static const WCHAR *name = L"AppsUseLightTheme";
    static const HKEY root = HKEY_CURRENT_USER;
    DWORD ret = 0, len = sizeof(ret), type;
    HKEY hkey;

    if (RegOpenKeyExW( root, subkey, 0, KEY_QUERY_VALUE, &hkey )) return 1;
    if (RegQueryValueExW( hkey, name, NULL, &type, (BYTE *)&ret, &len ) || type != REG_DWORD) ret = 1;
    RegCloseKey( hkey );
    return ret;
}

/* Windows 11's blue: three lighter tones, the colour itself, three darker ones, and one that is seen beside them.
 * Windows 10 had other tones and another blue (0078D7). */
static const DWORD windows11_palette[8] = { 0x00ffeb99, 0x00ffc24c, 0x00f89100, 0x00d47800, 0x00c06700, 0x00923e00, 0x00681a00, 0x000c63f7 };
static const DWORD windows10_palette[7] = { 0x00ffd8a6, 0x00edb976, 0x00e39c42, 0x00d77800, 0x009e5a00, 0x00754200, 0x00422600 };

static DWORD initialize_accent_palette( HKEY hkey, DWORD offset )
{
    RegSetValueExW( hkey, L"AccentPalette", 0, REG_BINARY, (const BYTE *)windows11_palette, sizeof(windows11_palette) );
    return windows11_palette[offset];
}

static void dword_to_color( DWORD color, Color *out )
{
    out->R = color & 0xFF;
    out->G = (color >> 8) & 0xFF;
    out->B = (color >> 16) & 0xFF;
    out->A = 0xFF;
}

static void get_accent_palette_color( DWORD offset, Color *out )
{
    DWORD palette[8];
    DWORD ret = 0, len = sizeof(palette), type;
    HKEY hkey;

    if (!RegCreateKeyW( HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", &hkey ))
    {
        /* seven colours and Windows 10's ones: written by an older version of this library, nobody has chosen them */
        if (RegQueryValueExW( hkey, L"AccentPalette", NULL, &type, (BYTE *)&palette, &len ) || type != REG_BINARY ||
            len < sizeof(windows10_palette) || (len == sizeof(windows10_palette) && !memcmp( palette, windows10_palette, len )))
            ret = initialize_accent_palette( hkey, offset );
        else
            ret = palette[offset];
        RegCloseKey( hkey );
    }
    dword_to_color( ret, out );
}

static void set_color_value( BYTE a, BYTE r, BYTE g, BYTE b, Color *out )
{
    out->A = a;
    out->R = r;
    out->G = g;
    out->B = b;
}

static HRESULT WINAPI uisettings3_GetColorValue( IUISettings3 *iface, UIColorType type, Color *value )
{
    DWORD theme;

    TRACE( "iface %p, type %d, value %p.\n", iface, type, value );

    switch (type)
    {
    case UIColorType_Foreground:
        theme = get_app_theme();
        set_color_value( 255, theme ? 0 : 255, theme ? 0 : 255, theme ? 0 : 255, value );
        break;
    case UIColorType_Background:
        theme = get_app_theme();
        set_color_value( 255, theme ? 255 : 0, theme ? 255 : 0, theme ? 255 : 0, value );
        break;
    case UIColorType_Accent:
        get_accent_palette_color( 3, value );
        break;
    case UIColorType_AccentDark1:
        get_accent_palette_color( 4, value );
        break;
    case UIColorType_AccentDark2:
        get_accent_palette_color( 5, value );
        break;
    case UIColorType_AccentDark3:
        get_accent_palette_color( 6, value );
        break;
    case UIColorType_AccentLight1:
        get_accent_palette_color( 2, value );
        break;
    case UIColorType_AccentLight2:
        get_accent_palette_color( 1, value );
        break;
    case UIColorType_AccentLight3:
        get_accent_palette_color( 0, value );
        break;
    default:
        FIXME( "type %d not implemented.\n", type );
        return E_NOTIMPL;
    }

    TRACE( "Returning value.A = %d, value.R = %d, value.G = %d, value.B = %d\n", value->A, value->R, value->G, value->B );
    return S_OK;
}

static HRESULT WINAPI uisettings3_add_ColorValuesChanged( IUISettings3 *iface, ITypedEventHandler_UISettings_IInspectable *handler, EventRegistrationToken *cookie )
{
    return add_listener( impl_from_IUISettings3( iface ), COLOURS, handler, cookie );
}

static HRESULT WINAPI uisettings3_remove_ColorValuesChanged( IUISettings3 *iface, EventRegistrationToken cookie )
{
    return remove_listener( impl_from_IUISettings3( iface ), cookie.value );
}

static const struct IUISettings3Vtbl uisettings3_vtbl =
{
    uisettings3_QueryInterface,
    uisettings3_AddRef,
    uisettings3_Release,
    /* IInspectable methods */
    uisettings3_GetIids,
    uisettings3_GetRuntimeClassName,
    uisettings3_GetTrustLevel,
    /* IUISettings3 methods */
    uisettings3_GetColorValue,
    uisettings3_add_ColorValuesChanged,
    uisettings3_remove_ColorValuesChanged,
};

DEFINE_IINSPECTABLE( uisettings4, IUISettings4, struct uisettings, IUISettings_iface );

static HRESULT WINAPI uisettings4_get_AdvancedEffectsEnabled( IUISettings4 *iface, boolean *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    *value = !!setting_from_registry( L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"EnableTransparency", 1 );
    return S_OK;
}

static HRESULT WINAPI uisettings4_add_AdvancedEffectsEnabledChanged( IUISettings4 *iface, ITypedEventHandler_UISettings_IInspectable *handler, EventRegistrationToken *cookie )
{
    return add_listener( impl_from_IUISettings4( iface ), EFFECTS, handler, cookie );
}

static HRESULT WINAPI uisettings4_remove_AdvancedEffectsEnabledChanged( IUISettings4 *iface, EventRegistrationToken cookie )
{
    return remove_listener( impl_from_IUISettings4( iface ), cookie.value );
}

static const struct IUISettings4Vtbl uisettings4_vtbl =
{
    uisettings4_QueryInterface,
    uisettings4_AddRef,
    uisettings4_Release,
    /* IInspectable methods */
    uisettings4_GetIids,
    uisettings4_GetRuntimeClassName,
    uisettings4_GetTrustLevel,
    /* IUISettings4 methods */
    uisettings4_get_AdvancedEffectsEnabled,
    uisettings4_add_AdvancedEffectsEnabledChanged,
    uisettings4_remove_AdvancedEffectsEnabledChanged,
};

DEFINE_IINSPECTABLE( uisettings5, IUISettings5, struct uisettings, IUISettings_iface );

static HRESULT WINAPI uisettings5_get_AutoHideScrollBars( IUISettings5 *iface, boolean *value )
{
    TRACE( "iface %p, value %p.\n", iface, value );
    *value = !!setting_from_registry( L"Control Panel\\Accessibility", L"DynamicScrollbars", 1 );
    return S_OK;
}

static HRESULT WINAPI uisettings5_add_AutoHideScrollBarsChanged( IUISettings5 *iface, ITypedEventHandler_UISettings_UISettingsAutoHideScrollBarsChangedEventArgs *handler,
                                                                 EventRegistrationToken *cookie )
{
    return add_listener( impl_from_IUISettings5( iface ), SCROLL_BARS, handler, cookie );
}

static HRESULT WINAPI uisettings5_remove_AutoHideScrollBarsChanged( IUISettings5 *iface, EventRegistrationToken cookie )
{
    return remove_listener( impl_from_IUISettings5( iface ), cookie.value );
}

static const struct IUISettings5Vtbl uisettings5_vtbl =
{
    uisettings5_QueryInterface,
    uisettings5_AddRef,
    uisettings5_Release,
    /* IInspectable methods */
    uisettings5_GetIids,
    uisettings5_GetRuntimeClassName,
    uisettings5_GetTrustLevel,
    /* IUISettings5 methods */
    uisettings5_get_AutoHideScrollBars,
    uisettings5_add_AutoHideScrollBarsChanged,
    uisettings5_remove_AutoHideScrollBarsChanged,
};

DEFINE_IINSPECTABLE( uisettings6, IUISettings6, struct uisettings, IUISettings_iface );

static HRESULT WINAPI uisettings6_add_AnimationsEnabledChanged( IUISettings6 *iface,
        ITypedEventHandler_UISettings_UISettingsAnimationsEnabledChangedEventArgs *handler, EventRegistrationToken *cookie )
{
    return add_listener( impl_from_IUISettings6( iface ), ANIMATIONS, handler, cookie );
}

static HRESULT WINAPI uisettings6_remove_AnimationsEnabledChanged( IUISettings6 *iface, EventRegistrationToken cookie )
{
    return remove_listener( impl_from_IUISettings6( iface ), cookie.value );
}

static HRESULT WINAPI uisettings6_add_MessageDurationChanged( IUISettings6 *iface,
        ITypedEventHandler_UISettings_UISettingsMessageDurationChangedEventArgs *handler, EventRegistrationToken *cookie )
{
    return add_listener( impl_from_IUISettings6( iface ), MESSAGES, handler, cookie );
}

static HRESULT WINAPI uisettings6_remove_MessageDurationChanged( IUISettings6 *iface, EventRegistrationToken cookie )
{
    return remove_listener( impl_from_IUISettings6( iface ), cookie.value );
}

static const struct IUISettings6Vtbl uisettings6_vtbl =
{
    uisettings6_QueryInterface,
    uisettings6_AddRef,
    uisettings6_Release,
    /* IInspectable methods */
    uisettings6_GetIids,
    uisettings6_GetRuntimeClassName,
    uisettings6_GetTrustLevel,
    /* IUISettings6 methods */
    uisettings6_add_AnimationsEnabledChanged,
    uisettings6_remove_AnimationsEnabledChanged,
    uisettings6_add_MessageDurationChanged,
    uisettings6_remove_MessageDurationChanged,
};

struct uisettings_statics
{
    IActivationFactory IActivationFactory_iface;
    LONG ref;
};

static inline struct uisettings_statics *impl_from_IActivationFactory( IActivationFactory *iface )
{
    return CONTAINING_RECORD( iface, struct uisettings_statics, IActivationFactory_iface );
}

static HRESULT WINAPI factory_QueryInterface( IActivationFactory *iface, REFIID iid, void **out )
{
    struct uisettings_statics *impl = impl_from_IActivationFactory( iface );

    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) ||
        IsEqualGUID( iid, &IID_IInspectable ) ||
        IsEqualGUID( iid, &IID_IAgileObject ) ||
        IsEqualGUID( iid, &IID_IActivationFactory ))
    {
        *out = &impl->IActivationFactory_iface;
        IInspectable_AddRef( *out );
        return S_OK;
    }

    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI factory_AddRef( IActivationFactory *iface )
{
    struct uisettings_statics *impl = impl_from_IActivationFactory( iface );
    ULONG ref = InterlockedIncrement( &impl->ref );
    TRACE( "iface %p, ref %lu.\n", iface, ref );
    return ref;
}

static ULONG WINAPI factory_Release( IActivationFactory *iface )
{
    struct uisettings_statics *impl = impl_from_IActivationFactory( iface );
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
    struct uisettings *impl;
    HRESULT hr;

    TRACE( "iface %p, instance %p.\n", iface, instance );

    if (!(impl = calloc( 1, sizeof(*impl) )))
    {
        *instance = NULL;
        return E_OUTOFMEMORY;
    }

    impl->IUISettings_iface.lpVtbl = &uisettings_vtbl;
    impl->IUISettings2_iface.lpVtbl = &uisettings2_vtbl;
    impl->IUISettings3_iface.lpVtbl = &uisettings3_vtbl;
    impl->IUISettings4_iface.lpVtbl = &uisettings4_vtbl;
    impl->IUISettings5_iface.lpVtbl = &uisettings5_vtbl;
    impl->IUISettings6_iface.lpVtbl = &uisettings6_vtbl;
    list_init( &impl->listeners );

    if (FAILED(hr = weak_reference_source_init( &impl->weak_reference_source,
                                                (IUnknown *)&impl->IUISettings_iface )))
    {
        *instance = NULL;
        free( impl );
        return hr;
    }

    *instance = (IInspectable *)&impl->IUISettings5_iface;
    return S_OK;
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

static struct uisettings_statics uisettings_statics =
{
    {&factory_vtbl},
    1,
};

IActivationFactory *uisettings_factory = &uisettings_statics.IActivationFactory_iface;
