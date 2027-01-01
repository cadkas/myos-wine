/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/*
 * win32srv_proto.h — Wire protocol between Wine clients and win32srv.
 *
 * Architectural model: a single userland task (WIN32SRV.EXE) owns all
 * cross-task Win32 sync objects (events, ...). Clients talk to the server
 * over two MyOS message queues:
 *
 *   - Server RX queue (shared):  name = WSR_SERVER_QNAME ("win32srv")
 *   - Client RX queue (private): name = "winclt:<pid>"
 *
 * Every request from a client carries its pid so the server knows where
 * to send the reply / wake notification. Clients match replies against
 * requests via a monotonic req_id.
 *
 * A NtWaitFor*Object* call translates to WSR_OP_WAIT. The server enqueues
 * the client as a waiter on each handle, then either replies immediately
 * (a handle is already signaled) or later, when any task changes an
 * object's state (SET_EVENT / PULSE_EVENT / CLOSE_HANDLE).
 */
#ifndef WIN32SRV_PROTO_H
#define WIN32SRV_PROTO_H

#include <stdint.h>
#include <stddef.h>

/* Server queue name (fixed). */
#define WSR_SERVER_QNAME   "win32srv"

/* Client queue name prefix. Full name: "winclt:<pid>" (e.g. "winclt:7"). */
#define WSR_CLIENT_QPREFIX "winclt:"

/* msg_t.type discriminators (used by MyOS msgq_send/recv type field). */
#define WSR_MSG_REQUEST    0x57535201u  /* 'WSR\x01' */
#define WSR_MSG_REPLY      0x57535202u  /* 'WSR\x02' */
#define WSR_REPLY_DATA_SIZE 2048u

/* Opcodes (wsr_request_t.op). */
enum {
    WSR_OP_CREATE_EVENT = 1,  /* manual_reset, initial_state → handle */
    WSR_OP_SET_EVENT    = 2,  /* handle */
    WSR_OP_RESET_EVENT  = 3,  /* handle */
    WSR_OP_PULSE_EVENT  = 4,  /* handle: set → wake → reset */
    WSR_OP_CLOSE_HANDLE = 5,  /* handle */
    WSR_OP_WAIT         = 6,  /* count, handles[], wait_all, timeout_ms */
    WSR_OP_PING         = 7,  /* round-trip check, returns status=0 */
    WSR_OP_CANCEL_WAIT  = 8,  /* req_id */
    WSR_OP_QUEUE_GET_EVENT = 9,  /* tid, initial_signaled -> event handle */
    WSR_OP_QUEUE_UPDATE    = 10, /* tid, bits/masks, event action */
    WSR_OP_QUEUE_POST_MESSAGE   = 11, /* tid, posted message bits -> msg id */
    WSR_OP_QUEUE_REMOVE_MESSAGE = 12, /* tid, msg id */
    WSR_OP_QUEUE_PEEK_MESSAGE   = 13, /* tid, hwnd/range/filter, optional remove -> msg id */
    WSR_OP_INPUT_GET_STATE      = 14, /* session input/focus state -> state */
    WSR_OP_INPUT_SET_STATE      = 15, /* mask + state -> previous state */
    WSR_OP_TIMER_SET            = 16, /* tid, hwnd/msg/id/rate -> id */
    WSR_OP_TIMER_KILL           = 17, /* tid, hwnd/msg/id */
    WSR_OP_TIMER_QUERY          = 18, /* tid, timer bits -> due bits / next timeout */
    WSR_OP_TIMER_PEEK           = 19, /* tid, hwnd/range, optional remove -> timer payload */
    WSR_OP_SESSION_OPEN         = 20, /* ensure/map shared session metadata */
    WSR_OP_SESSION_ALLOC_HANDLE = 21, /* allocate global user handle slot */
    WSR_OP_SESSION_ALLOC_OBJECT = 22, /* allocate shared_object_t slot/id */
    WSR_OP_SESSION_SET_ENTRY    = 23, /* publish user_entry metadata */
    WSR_OP_SESSION_INVALIDATE   = 24, /* clear user_entry metadata */
    WSR_OP_PROCESS_REGISTER     = 25, /* pid/metadata -> server process state */
    WSR_OP_PROCESS_INIT_DONE    = 26, /* pid finished initial process setup */
    WSR_OP_PROCESS_GET_IDLE_EVENT = 27, /* pid -> input idle event handle */
    WSR_OP_PROCESS_EXIT         = 28, /* pid died / explicit cleanup */
    WSR_OP_CLIPBOARD_OPEN       = 29, /* window -> owner */
    WSR_OP_CLIPBOARD_CLOSE      = 30, /* close open clipboard, returns notify list */
    WSR_OP_CLIPBOARD_EMPTY      = 31, /* clear formats and set owner=open window */
    WSR_OP_CLIPBOARD_SET_DATA   = 32, /* variable-size data chunk */
    WSR_OP_CLIPBOARD_GET_DATA   = 33, /* format/offset -> data chunk */
    WSR_OP_CLIPBOARD_GET_FORMATS = 34, /* optional format -> count/list */
    WSR_OP_CLIPBOARD_ENUM_FORMATS = 35, /* previous -> next format */
    WSR_OP_CLIPBOARD_RELEASE    = 36, /* owner release */
    WSR_OP_CLIPBOARD_GET_INFO   = 37, /* open window/owner/viewer/seqno */
    WSR_OP_CLIPBOARD_SET_VIEWER = 38, /* viewer/previous -> old viewer */
    WSR_OP_CLIPBOARD_ADD_LISTENER = 39, /* add listener hwnd */
    WSR_OP_CLIPBOARD_REMOVE_LISTENER = 40, /* remove listener hwnd */
    WSR_OP_HOTKEY_REGISTER       = 41, /* window/id/flags/vkey -> replaced old combo */
    WSR_OP_HOTKEY_UNREGISTER     = 42, /* window/id -> old combo */
    WSR_OP_RAWINPUT_GET_BUFFER   = 43, /* rawinput buffer metadata/data */
    WSR_OP_RAWINPUT_UPDATE_DEVICES = 44, /* variable-size registered devices */
    WSR_OP_HOOK_SET              = 45, /* variable-size module data */
    WSR_OP_HOOK_REMOVE           = 46, /* handle or id/proc -> removed hook */
    WSR_OP_HOOK_START_CHAIN      = 47, /* id/event -> first matching hook */
    WSR_OP_HOOK_GET_INFO         = 48, /* handle/get_next/event -> hook info */
    WSR_OP_KEYBOARD_REPEAT       = 49, /* update/query keyboard repeat state */
    WSR_OP_CURSOR_RECORD         = 50, /* record cursor point */
    WSR_OP_CURSOR_GET_HISTORY    = 51, /* return recent cursor points */
    WSR_OP_KEY_STATE_GET         = 52, /* async/input key state query */
    WSR_OP_KEY_STATE_SET         = 53, /* variable-size key state update */
    WSR_OP_KEY_STATE_APPLY_MESSAGE = 54, /* apply keyboard/mouse msg transition */
    WSR_OP_USER_ATOM_ADD         = 55, /* variable-size UTF-16 name -> atom */
    WSR_OP_USER_ATOM_GET_NAME    = 56, /* atom -> UTF-16 name */
    WSR_OP_WINSTATION_CREATE     = 57, /* variable-size UTF-16 name -> handle */
    WSR_OP_WINSTATION_OPEN       = 58, /* variable-size UTF-16 name -> handle */
    WSR_OP_WINSTATION_VALIDATE   = 59, /* handle -> object metadata */
    WSR_OP_DESKTOP_CREATE        = 60, /* winstation/name/flags -> handle */
    WSR_OP_DESKTOP_OPEN          = 61, /* winstation/name -> handle */
    WSR_OP_DESKTOP_VALIDATE      = 62, /* handle -> object metadata */
    WSR_OP_WINOBJ_ENUM           = 63, /* handle 0=winstations else desktops */
    WSR_OP_WINOBJ_SET_INFO       = 64, /* handle/flags/object flags -> metadata */
    WSR_OP_SPECIAL_WINDOWS_GET   = 65, /* Shell/Progman/Taskman state */
    WSR_OP_SPECIAL_WINDOWS_SET   = 66, /* update selected special windows */
    WSR_OP_SPECIAL_WINDOWS_CLEAR = 67, /* clear references to destroyed window */
    WSR_OP_TIMER_CLEAR_WINDOW    = 68, /* remove all timers bound to hwnd */
    WSR_OP_QUEUE_CLEAR_WINDOW    = 69, /* remove posted messages bound to hwnd */
    WSR_OP_SEND_RESULT_SET       = 70, /* tid, result bits/value */
    WSR_OP_SEND_RESULT_GET       = 71, /* tid, optional remove -> result */
    WSR_OP_CLASS_CREATE          = 72, /* variable-size name -> atom/locator */
    WSR_OP_CLASS_DESTROY         = 73, /* atom or variable-size name -> client ptr */
    WSR_OP_WINDOW_PROP_SET       = 74, /* hwnd/atom or name -> lparam */
    WSR_OP_WINDOW_PROP_GET       = 75, /* hwnd/atom or name -> lparam */
    WSR_OP_WINDOW_PROP_REMOVE    = 76, /* hwnd/atom or name -> previous lparam */
    WSR_OP_WINDOW_PROP_LIST      = 77, /* hwnd -> property list */
    WSR_OP_WINDOW_PROP_CLEAR     = 78, /* hwnd -> remove all properties */
    WSR_OP_WINDOW_TEXT_SET       = 79, /* hwnd + UTF-16 text bytes */
    WSR_OP_WINDOW_TEXT_GET       = 80, /* hwnd -> UTF-16 text bytes */
    WSR_OP_WINDOW_TEXT_CLEAR     = 81, /* hwnd -> remove text */
    WSR_OP_WINDOW_LAYERED_SET    = 82, /* hwnd -> color key/alpha/flags */
    WSR_OP_WINDOW_LAYERED_GET    = 83, /* hwnd -> color key/alpha/flags */
    WSR_OP_WINDOW_LAYERED_CLEAR  = 84, /* hwnd -> remove layered info */
    WSR_OP_WINDOW_REGION_SET     = 85, /* variable-size hwnd region rects */
    WSR_OP_WINDOW_REGION_GET     = 86, /* hwnd -> region rects */
    WSR_OP_WINDOW_REGION_CLEAR   = 87, /* hwnd -> remove region */
    WSR_OP_WINDOW_META_SET       = 88, /* hwnd parent/owner/tid metadata */
    WSR_OP_WINDOW_META_GET       = 89, /* hwnd parent/owner/tid metadata */
    WSR_OP_WINDOW_META_CLEAR     = 90, /* hwnd -> remove metadata */
    WSR_OP_WINDOW_INFO_SET       = 91, /* hwnd style/ex/id/instance/userdata */
    WSR_OP_WINDOW_INFO_GET       = 92, /* hwnd style/ex/id/instance/userdata */
    WSR_OP_WINDOW_RECTS_SET      = 93, /* hwnd window/client/visible/surface rects */
    WSR_OP_WINDOW_RECTS_GET      = 94, /* hwnd window/client/visible/surface rects */
    WSR_OP_WINDOW_RECTS_CLEAR    = 95, /* hwnd -> remove rect metadata */
    WSR_OP_WINDOW_ZORDER_SET     = 96, /* hwnd parent/previous -> z-order */
    WSR_OP_WINDOW_ZORDER_GET     = 97, /* parent -> z-order list */
    WSR_OP_WINDOW_PAINT_SET      = 98, /* hwnd -> update/erase/ncpaint bits */
    WSR_OP_WINDOW_PAINT_GET      = 99, /* hwnd -> update/erase/ncpaint bits */
    WSR_OP_WINDOW_PAINT_CLEAR    = 100, /* hwnd -> clear paint metadata */
    WSR_OP_WINDOW_PAINT_QUERY_TID = 101, /* tid -> pending paint summary */
    WSR_OP_WINDOW_DESTROY        = 102, /* hwnd -> clear all per-window server metadata */
    WSR_OP_QUEUE_POST_MESSAGE_PAYLOAD = 103, /* variable-size queue message payload */
    WSR_OP_SEND_RESULT_SET_PAYLOAD = 104, /* variable-size sent-reply payload */
    WSR_OP_QUEUE_MESSAGE_GET_PAYLOAD = 105, /* msg id/offset -> payload chunk */
    WSR_OP_WINDOW_CHILDREN_FROM_POINT = 106, /* parent/point -> hit-test children */
    WSR_OP_QUEUE_POST_MESSAGE_PAYLOAD_CHUNK = 107, /* chunked queue payload post */
    WSR_OP_SEND_RESULT_SET_PAYLOAD_CHUNK = 108, /* chunked sent-reply payload */
    WSR_OP_WINDOW_UPDATE_REGION = 109, /* hwnd/from_child/flags -> update target + rects */
    WSR_OP_WINDOW_VISIBLE_REGION = 110, /* hwnd/dcx flags -> visible target + rects */
    WSR_OP_WINDOW_CLASS_WINDOWS = 111, /* parent/child/class atom -> hwnd list */
    WSR_OP_MOUSE_DBLCLK_CLASSIFY = 112, /* hittest-stage mouse dblclk state */
    WSR_OP_WINDOW_CREATE        = 113, /* atomically initialize hwnd server state */
    WSR_OP_MOUSE_MESSAGE_TRANSFORM = 114, /* post-hittest mouse client/NC transform */
    WSR_OP_MOUSE_ACTIVATE_PREPARE = 115, /* post-hittest WM_MOUSEACTIVATE decision metadata */
    WSR_OP_MOUSE_SETCURSOR_PREPARE = 116, /* post-hittest WM_SETCURSOR decision metadata */
    WSR_OP_WINOBJ_CONTEXT_GET = 117, /* process/thread/input desktop context */
    WSR_OP_WINOBJ_CONTEXT_SET = 118, /* update process/thread/input desktop context */
    WSR_OP_WINOBJ_CLOSE = 119, /* release winstation/desktop handle ref */
    WSR_OP_WINDOW_LIST = 120, /* parent/window/flags -> hwnd list */
    WSR_OP_CLASS_QUERY = 121, /* atom or variable-size name -> class metadata/name */
    WSR_OP_CLASS_INFO_GET = 122, /* hwnd/offset/size -> class long/extra */
    WSR_OP_CLASS_INFO_SET = 123, /* hwnd/offset/size/value -> old class info */
    WSR_OP_WINDOW_PLACEMENT_SET = 124, /* hwnd -> WINDOWPLACEMENT state */
    WSR_OP_WINDOW_PLACEMENT_GET = 125, /* hwnd -> WINDOWPLACEMENT state */
    WSR_OP_WINDOW_POS_SET      = 126, /* hwnd -> rect/style/z-order/paint state */
    WSR_OP_WINDOW_SHOW_OWNED_POPUPS = 127, /* owner/show -> hide/restore owned popups */
    WSR_OP_WINDOW_DESTROY_THREAD = 128, /* owner_tid + skips -> destroy thread windows */
    WSR_OP_WINDOW_SCROLL_SET   = 129, /* hwnd/bar -> standard scroll state */
    WSR_OP_WINDOW_SCROLL_GET   = 130, /* hwnd/bar -> standard scroll state */
    WSR_OP_WINDOW_EXTRA_GET    = 131, /* hwnd/offset/size -> window extra bytes */
    WSR_OP_WINDOW_EXTRA_SET    = 132, /* hwnd/offset/size/value -> old bytes */
    WSR_OP_QUEUE_QUERY_MESSAGE_BITS = 133, /* tid -> queued message wake/change bits */
    WSR_OP_CURSOR_SET          = 134, /* update cursor position and/or clip */
    WSR_OP_WINOBJ_SECURITY_GET = 135, /* handle -> security descriptor bytes */
    WSR_OP_WINOBJ_SECURITY_SET = 136, /* handle + descriptor bytes -> security state */
    WSR_OP_SENT_DELIVERY_TAKE  = 137, /* tid -> in-flight sent-message delivery */
    WSR_OP_QUEUE_ALLOC_MESSAGE_ID = 138, /* allocate server-owned queue msg id */
    WSR_OP_QUEUE_ALLOC_HARDWARE_ID = 139, /* allocate server-owned hardware msg id */
    WSR_OP_WINDOW_ZORDER_UPDATE = 140, /* hwnd/rect -> expose rect by z-order */
    WSR_OP_THREAD_INPUT_ATTACH = 141, /* tid_from/tid_to attach or detach input queues */
    WSR_OP_WINSTATION_MONITORS_SET = 142, /* server-owned monitor list + serial */
    WSR_OP_HOOK_FINISH_CHAIN    = 143, /* id -> finish hook chain */
    WSR_OP_WINDOW_IS_HUNG       = 144, /* hwnd -> hung-app boolean */
    WSR_OP_WINDOW_RECTS_OFFSET_DESCENDANTS = 145, /* parent/dx/dy -> offset descendants */
    WSR_OP_WINDOW_TREE_GET      = 146, /* hwnd -> parent/owner/sibling/child tree */
    WSR_OP_WINDOW_PARENTS_GET   = 147, /* hwnd -> parent chain */
    WSR_OP_WINDOW_OFFSET_GET    = 148, /* from/to hwnd -> client offset */
    WSR_OP_WINDOW_PARENT_PAINT_SET = 149, /* hwnd -> mark parent chain paint */
    WSR_OP_ADDREF_HANDLE        = 150, /* handle -> retain server object */
    WSR_OP_QUEUE_STATUS         = 151, /* queue_query_bits.tid -> value=posted bits, send_result.bits,
                                        * timer.bits/next_timeout_ms, window_paint.total: the four
                                        * per-wait status queries of win32u in ONE round trip */
    WSR_OP_WINOBJ_SECURITY_LABEL_SET = 152, /* fails closed on servers without mandatory labels */
    WSR_OP_WINSTATION_CREATE_SECURE = 153, /* UTF-16 name followed by self-relative descriptor */
    WSR_OP_DESKTOP_CREATE_SECURE = 154,
    WSR_OP_HOTKEY_FIND = 156, /* hotkey.flags (MOD_ALT 1 | CONTROL 2 | SHIFT 4 | WIN 8), hotkey.vkey -> the registered
                               * hotkey of any process: window, id, flags; replaced = the registering thread */
    WSR_OP_WINOBJ_DUP = 155, /* winobj.handle -> a second handle to the same window station /
                              * desktop; winobj.flags = the process that gets it (0 = the caller) */
    WSR_OP_WINDOW_REDRAW_BELOW = 157, /* window_paint.window, .paint_flags = RDW_*: every visible window below it is marked
                                       * for painting (or no longer is); the answer is the one of PARENT_PAINT_SET: the
                                       * threads they belong to, total = how many windows */
    /* What there is to paint is known to the server alone; these two have no answer (wsr_window_paint_request_t).
     * A server that takes them says so in wsr_session_counts_t.paints. */
    WSR_OP_WINDOW_EXPOSE = 158, /* SetWindowPos has moved, resized, shown or hidden `window`: rects[0] = its visible
                                 * rectangle before (empty = not to be seen), [1] = after, [2] = the part of [1] whose
                                 * picture went along; paint_flags = SET_WINPOS_PAINT_*; needs_ncpaint = the frame has changed */
    WSR_OP_WINDOW_REDRAW = 159, /* RedrawWindow: paint_flags = RDW_*, rects = the parts (none = everything); the screen's
                                 * coordinates, or the window's client area's when needs_update is set */
    WSR_OP_WINDOW_ABOVE = 160,  /* window_query.window is about to appear on the screen: window_tree.prev_sibling = the window there that
                                 * lies directly above it, of the same kind ("always on top" or not); 0 = none */
};

/* Reply statuses. Values match NT STATUS_* semantics where relevant. */
#define WSR_STATUS_SUCCESS       0x00000000u  /* generic OK */
#define WSR_STATUS_WAIT_OBJECT_0 0x00000000u  /* handle 0 signaled (add index) */
#define WSR_STATUS_TIMEOUT       0x00000102u  /* STATUS_TIMEOUT */
#define WSR_STATUS_PENDING       0x00000103u  /* still blocked */
#define WSR_STATUS_INVALID       0xC0000008u  /* STATUS_INVALID_HANDLE */
#define WSR_STATUS_INVALID_PARAMETER 0xC000000Du
#define WSR_STATUS_NO_MEMORY     0xC0000017u
#define WSR_STATUS_ACCESS_DENIED 0xC0000022u
#define WSR_STATUS_BUFFER_TOO_SMALL 0xC0000023u
#define WSR_STATUS_OBJECT_NAME_NOT_FOUND 0xC0000034u
#define WSR_STATUS_BUFFER_OVERFLOW 0x80000005u
#define WSR_STATUS_FAILED        0xC0000001u  /* STATUS_UNSUCCESSFUL */

/* Payload limit mirrors MyOS msgqueue MSGQ_MSG_SIZE. Wait requests may use a
 * variable-size payload up to this limit. */
#define WSR_MSG_MAX_PAYLOAD      8192u
#define WSR_BULK_MAX_PAYLOAD     (2u * 1024u * 1024u)

/* Client HANDLE tagging uses the high bit, so raw server handles stay below it.
 * Keep the low range reserved: after tagging it collides with Win32 predefined
 * handles such as HKEY_CURRENT_USER and with local Wine sentinels. */
#define WSR_SERVER_HANDLE_FIRST  0x1001u
#define WSR_SERVER_HANDLE_MAX    0x7fffffffu

/* Inline compatibility size for fixed wsr_request_t WAIT messages. */
#define WSR_WAIT_INLINE_HANDLES  64u

enum {
    WSR_QUEUE_EVENT_UNCHANGED = 0,
    WSR_QUEUE_EVENT_SET       = 1,
    WSR_QUEUE_EVENT_RESET     = 2,
};

#define WSR_INPUT_FOREGROUND      0x00000001u
#define WSR_INPUT_FOCUS           0x00000002u
#define WSR_INPUT_ACTIVE          0x00000004u
#define WSR_INPUT_CAPTURE         0x00000008u
#define WSR_INPUT_CARET           0x00000010u
#define WSR_INPUT_MENU_OWNER      0x00000020u
#define WSR_INPUT_MOVE_SIZE       0x00000040u
#define WSR_INPUT_DESKTOP         0x00000080u
#define WSR_INPUT_LAST_TIME       0x00000100u
#define WSR_INPUT_SHOWN_IN        0x00000200u       /* input_state.object: where the thread's state is shown from now on (wsr_thread_input_view_t) */

#define WSR_INPUT_ALL_WINDOWS \
    (WSR_INPUT_FOREGROUND | WSR_INPUT_FOCUS | WSR_INPUT_ACTIVE | \
     WSR_INPUT_CAPTURE | WSR_INPUT_CARET | WSR_INPUT_MENU_OWNER | \
     WSR_INPUT_MOVE_SIZE)

#define WSR_IMAGE_SUBSYSTEM_WINDOWS_GUI 2u
#define WSR_IMAGE_SUBSYSTEM_WINDOWS_CUI 3u

#define WSR_CLIPBOARD_REPLY_DATA_SIZE 1024u
#define WSR_CURSOR_HISTORY_REPLY_SIZE WSR_REPLY_DATA_SIZE
#define WSR_CLIPBOARD_SET_DIRECT      0x00000001u  /* the server reads it from .address itself; WSR_STATUS_PENDING: it cannot, send pieces */
#define WSR_CLIPBOARD_GET_RENDER      0x00000001u  /* when it is only promised: who can make it?  (then once more without this) */
#define WSR_CLIPBOARD_GET_KNOWN       0x00000002u  /* the caller has it with number .seqno: no need to send that again */
#define WSR_CLIPBOARD_MAY_I           0x00000001u  /* EMPTY: would it work?  (its owner has to be told before) */
#define WSR_HOOK_REPLY_DATA_SIZE      WSR_CLIPBOARD_REPLY_DATA_SIZE
#define WSR_CURSOR_SET_POS            0x00000001u
#define WSR_CURSOR_SET_CLIP           0x00000002u
#define WSR_CURSOR_SET_NOCLIP         0x00000004u
#define WSR_CURSOR_SET_HANDLE         0x00000008u
#define WSR_CURSOR_SET_COUNT          0x00000010u

#define WSR_WH_KEYBOARD_LL            13
#define WSR_WH_MOUSE_LL               14
#define WSR_WH_WINEVENT               15

#define WSR_KEY_STATE_BYTES           256u
#define WSR_KEY_STATE_DESKTOP         1u
#define WSR_KEY_STATE_INPUT           2u

#define WSR_USER_ATOM_FIRST           0xe000u
#define WSR_USER_ATOM_NAME_BYTES      512u

#define WSR_WINOBJ_TYPE_WINSTATION    1u
#define WSR_WINOBJ_TYPE_DESKTOP       2u
#define WSR_WINOBJ_NAME_BYTES         128u
#define WSR_WINOBJ_HANDLE_FIRST       1u   /* first index n of a window-object number (below) */
/* A4 step 4: window-station / desktop numbers are aligned values of a range of their own, outside the
 * kernel range and ntdll's other ranges (wine/ntdll_myos/ntdll_myos_handles.h lists them all):
 * WSR_WINOBJ_HANDLE_BASE + (n << 2), n = WSR_WINOBJ_HANDLE_FIRST .. WSR_WINOBJ_HANDLE_SLOTS - 1, the
 * two tag bits ignored.  Until then they were 1, 2, 3, ... and NtClose of one hit a kernel handle. */
#define WSR_WINOBJ_HANDLE_BASE        0x00068000u
#define WSR_WINOBJ_HANDLE_SLOTS       0x4000u
#define WSR_WINOBJ_HANDLE_LIMIT       (WSR_WINOBJ_HANDLE_BASE + (WSR_WINOBJ_HANDLE_SLOTS << 2))
#define WSR_WINOBJ_HANDLE_IN_RANGE(h) ((uint32_t)(h) >= WSR_WINOBJ_HANDLE_BASE && \
                                       (uint32_t)(h) < WSR_WINOBJ_HANDLE_LIMIT)
#define WSR_WINOBJ_SET_FLAGS          0x00000001u
#define WSR_WINOBJ_GET_FULL_NAME      0x00000002u
#define WSR_WINOBJ_SECURITY_MAX       WSR_REPLY_DATA_SIZE
#define WSR_OWNER_SECURITY_INFORMATION 0x00000001u
#define WSR_GROUP_SECURITY_INFORMATION 0x00000002u
#define WSR_DACL_SECURITY_INFORMATION  0x00000004u
#define WSR_SACL_SECURITY_INFORMATION  0x00000008u
#define WSR_LABEL_SECURITY_INFORMATION 0x00000010u
#define WSR_BASIC_SECURITY_INFORMATION_MASK \
    (WSR_OWNER_SECURITY_INFORMATION | WSR_GROUP_SECURITY_INFORMATION | \
     WSR_DACL_SECURITY_INFORMATION | WSR_SACL_SECURITY_INFORMATION)
#define WSR_WINOBJ_READ_CONTROL       0x00020000u
#define WSR_WINOBJ_WRITE_DAC          0x00040000u
#define WSR_WINOBJ_WRITE_OWNER        0x00080000u
#define WSR_WINOBJ_ACCESS_SYSTEM_SECURITY 0x01000000u
#define WSR_WINOBJ_DEFAULT_SECURITY_ACCESS \
    (WSR_WINOBJ_READ_CONTROL | WSR_WINOBJ_WRITE_DAC | \
     WSR_WINOBJ_WRITE_OWNER | WSR_WINOBJ_ACCESS_SYSTEM_SECURITY)
#define WSR_WINSTA_ENUMDESKTOPS       0x00000001u
#define WSR_WINSTA_READATTRIBUTES     0x00000002u
#define WSR_WINSTA_ACCESSCLIPBOARD    0x00000004u
#define WSR_WINSTA_CREATEDESKTOP      0x00000008u
#define WSR_WINSTA_WRITEATTRIBUTES    0x00000010u
#define WSR_WINSTA_ACCESSGLOBALATOMS  0x00000020u
#define WSR_WINSTA_EXITWINDOWS        0x00000040u
#define WSR_WINSTA_READSCREEN         0x00000200u
#define WSR_WINSTA_ENUMERATE          0x00000100u
#define WSR_WINSTA_ALL_ACCESS         0x0000037fu
#define WSR_DESKTOP_READOBJECTS       0x00000001u
#define WSR_DESKTOP_CREATEWINDOW      0x00000002u
#define WSR_DESKTOP_CREATEMENU        0x00000004u
#define WSR_DESKTOP_HOOKCONTROL       0x00000008u
#define WSR_DESKTOP_JOURNALRECORD     0x00000010u
#define WSR_DESKTOP_JOURNALPLAYBACK   0x00000020u
#define WSR_DESKTOP_ENUMERATE         0x00000040u
#define WSR_DESKTOP_WRITEOBJECTS      0x00000080u
#define WSR_DESKTOP_SWITCHDESKTOP     0x00000100u
#define WSR_DESKTOP_ALL_ACCESS        0x000001ffu
#define WSR_WINOBJ_CONTEXT_PROCESS_WINSTATION 1u
#define WSR_WINOBJ_CONTEXT_PROCESS_DESKTOP    2u
#define WSR_WINOBJ_CONTEXT_INPUT_DESKTOP      3u
#define WSR_WINOBJ_CONTEXT_THREAD_DESKTOP     4u

#define WSR_SPECIAL_SHELL_WINDOWS     0x00000001u
#define WSR_SPECIAL_PROGMAN_WINDOW    0x00000002u
#define WSR_SPECIAL_TASKMAN_WINDOW    0x00000004u

#define WSR_CLASS_ATOM_FIRST          0xc000u
#define WSR_CLASS_NAME_BYTES          512u
#define WSR_CLASS_SHARED_EXTRA_OFFSET 544u
#define WSR_CLASS_EXTRA_BYTES \
    (WSR_SESSION_SHARED_OBJECT_SIZE - 16u - WSR_CLASS_SHARED_EXTRA_OFFSET)
#define WSR_CS_DBLCLKS                0x00000008u
#define WSR_WINDOW_PROPERTY_NAME_BYTES 512u
#define WSR_WINDOW_META_PARENT        0x00000001u
#define WSR_WINDOW_META_OWNER         0x00000002u
#define WSR_WINDOW_META_OWNER_TID     0x00000004u
#define WSR_WINDOW_META_LEAVES        0x00000008u   /* it handles WM_NCDESTROY: parent and brothers find it no more, it still knows its parent */
#define WSR_WINDOW_META_ALL \
    (WSR_WINDOW_META_PARENT | WSR_WINDOW_META_OWNER | \
     WSR_WINDOW_META_OWNER_TID)
#define WSR_WINDOW_INFO_STYLE        0x00000001u
#define WSR_WINDOW_INFO_EX_STYLE     0x00000002u
#define WSR_WINDOW_INFO_ID           0x00000004u
#define WSR_WINDOW_INFO_INSTANCE     0x00000008u
#define WSR_WINDOW_INFO_USERDATA     0x00000010u
#define WSR_WINDOW_INFO_LAST_ACTIVE  0x00000020u
#define WSR_WINDOW_INFO_UNICODE      0x00000040u
#define WSR_WINDOW_INFO_CLASS_ATOM   0x00000080u
#define WSR_WINDOW_INFO_HELP_CONTEXT 0x00000100u
#define WSR_WINDOW_INFO_PIXEL_FORMAT 0x00000200u
#define WSR_WINDOW_INFO_DISPLAY_AFFINITY 0x00000400u
#define WSR_WINDOW_INFO_ICON_BIG     0x00000800u
#define WSR_WINDOW_INFO_ICON_SMALL   0x00001000u
#define WSR_WINDOW_INFO_ICON_SMALL2  0x00002000u
#define WSR_WINDOW_INFO_INTERNAL_FLAGS 0x00004000u
#define WSR_WINDOW_INFO_SYS_MENU     0x00008000u
#define WSR_WINDOW_INFO_STYLE_BITS   0x40000000u
#define WSR_WINDOW_INFO_INTERNAL_FLAGS_BITS 0x80000000u
#define WSR_WINDOW_INFO_ALL \
    (WSR_WINDOW_INFO_STYLE | WSR_WINDOW_INFO_EX_STYLE | \
     WSR_WINDOW_INFO_ID | WSR_WINDOW_INFO_INSTANCE | \
     WSR_WINDOW_INFO_USERDATA | WSR_WINDOW_INFO_LAST_ACTIVE | \
     WSR_WINDOW_INFO_UNICODE | WSR_WINDOW_INFO_CLASS_ATOM | \
     WSR_WINDOW_INFO_HELP_CONTEXT | WSR_WINDOW_INFO_PIXEL_FORMAT | \
     WSR_WINDOW_INFO_DISPLAY_AFFINITY | WSR_WINDOW_INFO_ICON_BIG | \
     WSR_WINDOW_INFO_ICON_SMALL | WSR_WINDOW_INFO_ICON_SMALL2 | \
     WSR_WINDOW_INFO_SYS_MENU | \
     WSR_WINDOW_INFO_INTERNAL_FLAGS)

#define WSR_SCROLL_BAR_HORZ 0
#define WSR_SCROLL_BAR_VERT 1
#define WSR_SCROLL_SIF_RANGE           0x0001u
#define WSR_SCROLL_SIF_PAGE            0x0002u
#define WSR_SCROLL_SIF_POS             0x0004u
#define WSR_SCROLL_SIF_TRACKPOS        0x0010u
#define WSR_SCROLL_SIF_ALL \
    (WSR_SCROLL_SIF_RANGE | WSR_SCROLL_SIF_PAGE | \
     WSR_SCROLL_SIF_POS | WSR_SCROLL_SIF_TRACKPOS)
#define WSR_SCROLL_ESB_ENABLE_BOTH     0x0000u
#define WSR_WINDOW_CREATE_SHARED_OBJECT        0x00000001u
#define WSR_WINDOW_CREATE_ALLOC_SESSION_OBJECT 0x00000002u
#define WSR_WINDOW_CREATE_EXPLICIT_SESSION_PID 0x00000004u
#define WSR_HWND_BOTTOM       0x00000001u
#define WSR_HWND_TOPMOST      0xffffffffu
#define WSR_HWND_NOTOPMOST    0xfffffffeu
#define WSR_HWND_TOPMOST_16   0x0000ffffu
#define WSR_HWND_NOTOPMOST_16 0x0000fffeu
#define WSR_WS_VISIBLE        0x10000000u
#define WSR_WS_DISABLED       0x08000000u
#define WSR_WS_CLIPCHILDREN   0x02000000u
#define WSR_WS_CLIPSIBLINGS   0x04000000u
#define WSR_WS_CHILD          0x40000000u
#define WSR_WS_MINIMIZE       0x20000000u
#define WSR_WS_POPUP          0x80000000u
#define WSR_WS_EX_TOPMOST     0x00000008u
#define WSR_ZORDER_TOPMOST    1u        /* wsr_window_zorder_info_t.topmost: the window is topmost ... */
#define WSR_ZORDER_OTHERS_TOO 2u        /* ... and WS_EX_TOPMOST of others (owned ones, owners) has changed with it */
#define WSR_WS_EX_TRANSPARENT 0x00000020u
#define WSR_LWA_COLORKEY      0x00000001u
#define WSR_LWA_ALPHA         0x00000002u
#define WSR_WS_EX_LAYERED     0x00080000u
#define WSR_SWP_NOSIZE        0x0001u
#define WSR_SWP_NOMOVE        0x0002u
#define WSR_SWP_NOZORDER      0x0004u
#define WSR_SWP_NOREDRAW      0x0008u
#define WSR_SWP_SHOWWINDOW    0x0040u
#define WSR_SWP_HIDEWINDOW    0x0080u

#define WSR_UPDATE_NONCLIENT       0x001u
#define WSR_UPDATE_ERASE           0x002u
#define WSR_UPDATE_PAINT           0x004u
#define WSR_UPDATE_INTERNALPAINT   0x008u
#define WSR_UPDATE_ALLCHILDREN     0x010u
#define WSR_UPDATE_NOCHILDREN      0x020u
#define WSR_UPDATE_NOREGION        0x040u
#define WSR_UPDATE_DELAYED_ERASE   0x080u
#define WSR_UPDATE_CLIPCHILDREN    0x100u

#define WSR_DCX_WINDOW             0x00000001u
#define WSR_DCX_CLIPCHILDREN       0x00000008u
#define WSR_DCX_CLIPSIBLINGS       0x00000010u
#define WSR_DCX_THEIR_PICTURES     0x08000000u   /* MyOS: a program takes over a picture another one has drawn into its window (myos_driver.c) */
#define WSR_SET_WINPOS_PAINT_SURFACE 0x00000001u

#define WSR_WINDOW_DESTROY_SESSION_ENTRY 0x00000001u
#define WSR_WINDOW_DESTROY_DEFER_PARENT_PAINT 0x00000002u
#define WSR_WINDOW_DESTROY_NO_INPUT_RESTORE 0x00000004u

#define WSR_WINDOW_LIST_RECURSIVE    0x00000001u
#define WSR_WINDOW_LIST_SIBLINGS     0x00000002u
#define WSR_WINDOW_LIST_OWNED        0x00000004u
#define WSR_WINDOW_LIST_ENABLED_POPUP 0x00000008u
/* The top-level windows of all programs on the caller's desktop, the front one first (EnumWindows, FindWindow, GetWindow, messages to
 * everybody).  Without it a list holds the caller's own windows only: that is what win32u itself works with. */
#define WSR_WINDOW_LIST_EVERYBODY    0x00000010u
/* bits 8..10: only one window of the list */
#define WSR_WINDOW_LIST_ONE_SHIFT    8
#define WSR_WINDOW_LIST_ONE_FIRST    1u
#define WSR_WINDOW_LIST_ONE_LAST     2u
#define WSR_WINDOW_LIST_ONE_NEXT     3u      /* the one behind `window` */
#define WSR_WINDOW_LIST_ONE_PREV     4u
/* A list may be longer than a reply: flags >> 16 (class windows: atom >> 16) is the page wanted, a page holds WSR_WINDOW_LIST_PAGE
 * windows.  Until 2026-12-24 a reply held the first 512 and a program with more windows in one list asked for ever. */
#define WSR_WINDOW_LIST_PAGE_SHIFT   16
#define WSR_WINDOW_LIST_PAGE         (WSR_REPLY_DATA_SIZE / 4u)

#define WSR_QUEUE_MSG_ASCII           0u
#define WSR_QUEUE_MSG_UNICODE         1u
#define WSR_QUEUE_MSG_NOTIFY          2u
#define WSR_QUEUE_MSG_CALLBACK        3u
#define WSR_QUEUE_MSG_CALLBACK_RESULT 4u
#define WSR_QUEUE_MSG_OTHER_PROCESS   5u
#define WSR_QUEUE_MSG_POSTED          6u
#define WSR_QUEUE_MSG_HARDWARE        7u
#define WSR_QUEUE_MSG_WINEVENT        8u
#define WSR_QUIT_MARK                 0x54495551u   /* hw_id of a posted WM_QUIT: made by PostQuitMessage.  It comes when no other posted message is
                                                     * there, whatever window and numbers the program asks for, and there is one at most. */

#define WSR_QUEUE_REMOVE_ABORT_SEND   0xffffffffu

#define WSR_MK_LBUTTON        0x0001u
#define WSR_MK_RBUTTON        0x0002u
#define WSR_MK_SHIFT          0x0004u
#define WSR_MK_CONTROL        0x0008u
#define WSR_MK_MBUTTON        0x0010u
#define WSR_MK_XBUTTON1       0x0020u
#define WSR_MK_XBUTTON2       0x0040u
#define WSR_XBUTTON1          0x0001u
#define WSR_XBUTTON2          0x0002u

#define WSR_DOUBLE_CLICK_TIME   500u
#define WSR_DOUBLE_CLICK_WIDTH  4u
#define WSR_DOUBLE_CLICK_HEIGHT 4u
#define WSR_MOUSE_DBLCLK_ALLOW  0x00000001u
#define WSR_MOUSE_DBLCLK_COMMIT 0x00000002u
#define WSR_MOUSE_DBLCLK_CLEAR  0x00000004u
#define WSR_MOUSE_TRANSFORM_MENU_MODE 0x00000001u
#define WSR_MOUSE_ACTIVATE_SEND       0x00000001u
#define WSR_MOUSE_SETCURSOR_DROP      0x00000001u

#define WSR_WM_NCMOUSEMOVE     0x00a0u
#define WSR_WM_NCLBUTTONDOWN   0x00a1u
#define WSR_WM_NCLBUTTONUP     0x00a2u
#define WSR_WM_NCLBUTTONDBLCLK 0x00a3u
#define WSR_WM_NCRBUTTONDOWN   0x00a4u
#define WSR_WM_NCRBUTTONUP     0x00a5u
#define WSR_WM_NCRBUTTONDBLCLK 0x00a6u
#define WSR_WM_NCMBUTTONDOWN   0x00a7u
#define WSR_WM_NCMBUTTONUP     0x00a8u
#define WSR_WM_NCMBUTTONDBLCLK 0x00a9u
#define WSR_WM_NCXBUTTONDOWN   0x00abu
#define WSR_WM_NCXBUTTONUP     0x00acu
#define WSR_WM_NCXBUTTONDBLCLK 0x00adu
#define WSR_WM_INPUT_DEVICE_CHANGE 0x00feu
#define WSR_WM_INPUT           0x00ffu
#define WSR_WM_MOUSEMOVE       0x0200u
#define WSR_WM_LBUTTONDOWN     0x0201u
#define WSR_WM_LBUTTONUP       0x0202u
#define WSR_WM_LBUTTONDBLCLK   0x0203u
#define WSR_WM_RBUTTONDOWN     0x0204u
#define WSR_WM_RBUTTONUP       0x0205u
#define WSR_WM_RBUTTONDBLCLK   0x0206u
#define WSR_WM_MBUTTONDOWN     0x0207u
#define WSR_WM_MBUTTONUP       0x0208u
#define WSR_WM_MBUTTONDBLCLK   0x0209u
#define WSR_WM_XBUTTONDOWN     0x020bu
#define WSR_WM_XBUTTONUP       0x020cu
#define WSR_WM_XBUTTONDBLCLK   0x020du
#define WSR_WM_MOUSEWHEEL      0x020au
#define WSR_WM_MOUSEHWHEEL     0x020eu
#define WSR_WM_KEYDOWN         0x0100u
#define WSR_WM_KEYUP           0x0101u
#define WSR_WM_SYSKEYDOWN      0x0104u
#define WSR_WM_SYSKEYUP        0x0105u

#define WSR_RAWINPUT_HEADER_SIZE 24u
#define WSR_RAWINPUT_ALIGN      8u
#define WSR_RAWINPUT_USAGE_MOUSE    0x00010002u
#define WSR_RAWINPUT_USAGE_KEYBOARD 0x00010006u
#define WSR_RAWINPUT_MOUSE_DEVICE_HANDLE    1ull
#define WSR_RAWINPUT_KEYBOARD_DEVICE_HANDLE 2ull
#define WSR_RAWINPUT_DEVICE_HANDLE_BASE 0x5753524900000000ull
#define WSR_RIM_TYPEMOUSE      0u
#define WSR_RIM_TYPEKEYBOARD   1u
#define WSR_RIM_TYPEHID        2u
#define WSR_RIM_INPUT          0u
#define WSR_RI_KEY_BREAK       0x0001u
#define WSR_RI_KEY_E0          0x0002u
#define WSR_RI_MOUSE_LEFT_BUTTON_DOWN  0x0001u
#define WSR_RI_MOUSE_LEFT_BUTTON_UP    0x0002u
#define WSR_RI_MOUSE_RIGHT_BUTTON_DOWN 0x0004u
#define WSR_RI_MOUSE_RIGHT_BUTTON_UP   0x0008u
/* The lparam of a mouse message on its way to the server: the steps of the mouse itself, two signed 16-bit numbers (x low), and what they are.  The
 * server makes raw input of them (WM_INPUT) and passes the message on without. */
#define WSR_MOUSE_STEPS        0x100000000ull   /* there are steps */
#define WSR_MOUSE_STILL        0x200000000ull   /* the pointer could not follow: raw input only, no WM_MOUSEMOVE (as on Windows) */
#define WSR_HARDWARE_MSG_DATA_SIZE 48u          /* sizeof(struct hardware_msg_data) of the client */

/* Wine's __wine_session section is backed by one kernel named-shm region that
 * win32srv owns. These constants mirror Wine's user-handle protocol without
 * forcing win32srv.c to include Wine's generated headers. */
#define WSR_SESSION_SHM_NAME              "wine_session"
#define WSR_SESSION_FIRST_USER_HANDLE     0x0020u
#define WSR_SESSION_LAST_USER_HANDLE      0xffefu
#define WSR_SESSION_MAX_USER_HANDLES \
    ((WSR_SESSION_LAST_USER_HANDLE - WSR_SESSION_FIRST_USER_HANDLE + 1u) >> 1)
#define WSR_SESSION_USER_ENTRY_SIZE       32u

#define WSR_USER_HANDLE_WINDOW 1u
#define WSR_USER_HANDLE_MENU   2u
#define WSR_USER_HANDLE_ICON   3u
#define WSR_USER_HANDLE_DWP    4u
#define WSR_USER_HANDLE_ACCEL  8u
#define WSR_USER_HANDLE_HOOK   15u
#define WSR_USER_HANDLE_IMC    17u

#define WSR_USER_ACCESS_READ    0x00000001u
#define WSR_USER_ACCESS_WRITE   0x00000002u
#define WSR_USER_ACCESS_DESTROY 0x00000004u
#define WSR_USER_ACCESS_ALL \
    (WSR_USER_ACCESS_READ | WSR_USER_ACCESS_WRITE | WSR_USER_ACCESS_DESTROY)
#define WSR_USER_ACCESS_VALID_MASK WSR_USER_ACCESS_ALL

#define WSR_SESSION_HEADER_SIZE \
    (WSR_SESSION_MAX_USER_HANDLES * WSR_SESSION_USER_ENTRY_SIZE)
#define WSR_SESSION_SHARED_OBJECT_LIMIT   8192u         /* windows, window classes and message queues of all programs together */
#define WSR_SESSION_SHARED_OBJECT_SIZE    1024u
#define WSR_SESSION_MEM_SIZE \
    (WSR_SESSION_HEADER_SIZE + \
     WSR_SESSION_SHARED_OBJECT_LIMIT * WSR_SESSION_SHARED_OBJECT_SIZE)

/* The server allocates the desktop and input shared objects first, in this
 * fixed order (session_alloc_object_raw hands out index 0, then 1), so both
 * the server and the win32u client can locate them without an RPC. The input
 * object's payload (at obj+16) is laid out byte-compatible with Wine's
 * input_shm_t, so the client can seqlock-read foreground/active/focus/etc.
 * directly from shared memory instead of a synchronous win32srv RPC. */
#define WSR_SESSION_DESKTOP_OBJ_INDEX     0u
#define WSR_SESSION_INPUT_OBJ_INDEX       1u
/* What is new for a thread: WIN32SRV counts up here whenever something for its message queue arrives - a message of any kind, the answer to one it
 * sent, a timer that is due, a window to paint.  A program that asks in a loop (PeekMessage: games, players) compares the number instead of asking
 * the server; before, it trusted "nothing there" for 3 seconds and heard of another program's message only then (2026-12-24, apps/peekloop.c).
 * Every 4096th thread id shares a place; somebody else's news only cost a look. */
#define WSR_SESSION_NEWS_OBJ_INDEX        2u
#define WSR_SESSION_NEWS_OBJS             16u
#define WSR_SESSION_NEWS_COUNT            (WSR_SESSION_NEWS_OBJS * WSR_SESSION_SHARED_OBJECT_SIZE / 4u)
#define WSR_SESSION_NEWS_SLOT(tid)        (((uint32_t)(tid) ^ ((uint32_t)(tid) >> 12)) % WSR_SESSION_NEWS_COUNT)

/* What is new about a window: WIN32SRV counts up here when something it keeps about a window has changed and the program the window belongs to
 * cannot know it by itself.  As long as the number stands still the program goes by what it was told or has told the server last (server_shim.c,
 * "What the server knows").  A program with a thousand controls sent 160000 requests while it started, most of them to hear or to say
 * what both sides knew already.
 *   PROPS  a property of the window was set, changed or removed (by anybody), or the window is gone
 *   PAINT  what there is to paint in it: marked by the server itself, or set / taken away for somebody else than the window's thread
 *   PLACE  where it is, whose child it is, its style: changed for somebody else than the window's thread
 *   SHAPE  another thread has given it a shape or taken it away
 * Windows whose handles lie 8192 apart share their numbers; somebody else's news only cost a question.  The first object holds the numbers that
 * every reply carries, too - for programs that have no reason to ask. */
#define WSR_SESSION_WINDOW_NEWS_OBJ_INDEX (WSR_SESSION_NEWS_OBJ_INDEX + WSR_SESSION_NEWS_OBJS)
#define WSR_SESSION_WINDOW_NEWS_OBJS      (1u + 4096u * 4u / (WSR_SESSION_SHARED_OBJECT_SIZE / 4u))
#define WSR_WINDOW_NEWS_PROPS             0u
#define WSR_WINDOW_NEWS_PAINT             1u
#define WSR_WINDOW_NEWS_PLACE             2u
#define WSR_WINDOW_NEWS_SHAPE             3u
#define WSR_WINDOW_NEWS_SLOT(hwnd, kind)  (WSR_SESSION_SHARED_OBJECT_SIZE / 4u + ((((uint32_t)(hwnd) & 0xffffu) >> 1) & 4095u) * 4u + (kind))
typedef struct {
    uint32_t magic;             /* WSR_SESSION_COUNTS_MAGIC: this server counts */
    uint32_t tree;              /* wsr_reply_t.tree_gen */
    uint32_t hooks;             /* wsr_reply_t.hook_gen */
    uint32_t paints;            /* 1: takes WSR_OP_WINDOW_EXPOSE and WSR_OP_WINDOW_REDRAW */
    uint32_t sight;             /* counts whatever can change what is to be seen of any window: places, order, styles, shapes.  As long as it stands still
                                 * WSR_OP_WINDOW_VISIBLE_REGION has the same answer as before (0 = this server does not say) */
    /* the clipboard: what GetClipboardSequenceNumber & co. answer, as long as the kernel's clipboard (the MyOS programs') still has clip_native changes */
    uint32_t clip;              /* 1: the next ones are kept */
    uint32_t clip_seqno, clip_owner, clip_viewer, clip_window, clip_native;
} wsr_session_counts_t;
#define WSR_SESSION_COUNTS_MAGIC          0x4d57434eu

typedef struct {
    uint32_t foreground;
    uint32_t focus;
    uint32_t active;
    uint32_t capture;
    uint32_t caret;
    int32_t  caret_left;
    int32_t  caret_top;
    int32_t  caret_right;
    int32_t  caret_bottom;
    int32_t  caret_hide;
    int32_t  caret_state;
    uint32_t menu_owner;
    uint32_t move_size;
    uint32_t input_desktop;
    uint32_t last_input_time;
    /* the answer to WSR_INPUT_FOREGROUND: the window that was in front belongs to a thread with another input state, the new one does */
    uint32_t old_elsewhere;
    uint32_t new_elsewhere;
} wsr_input_state_t;

/* The active window, the focus, the capture and the caret belong to each thread (threads that are attached to each other share them), the foreground
 * window to all.  The server keeps them and shows a thread's in the shared object of its message queue, behind Wine's queue_shm_t; the ones of the
 * thread whose window is in front are in the session's input object. */
#define WSR_THREAD_INPUT_OFFSET   512u              /* from the object's start */
#define WSR_THREAD_INPUT_MAGIC    0x5475704eu
typedef struct {
    uint32_t magic;                 /* WSR_THREAD_INPUT_MAGIC + the thread's id */
    uint32_t active;
    uint32_t focus;
    uint32_t capture;
    uint32_t menu_owner;
    uint32_t move_size;
    uint32_t caret;
    int32_t  caret_left;
    int32_t  caret_top;
    int32_t  caret_right;
    int32_t  caret_bottom;
    int32_t  caret_hide;
    int32_t  caret_state;
} wsr_thread_input_view_t;

typedef struct {
    uint32_t tid_from;
    uint32_t tid_to;
    uint32_t attached;
    uint32_t changed;
    uint32_t count;
} wsr_thread_input_info_t;

typedef struct {
    uint32_t size;
    uint32_t object_count;
    uint32_t serial;
    uint32_t desktop_index;
    uint32_t input_index;
    uint32_t count;
    uint32_t access_mask;
    uint32_t index;
    uint32_t handle;
    uint32_t generation;
    uint64_t offset;
    uint64_t id;
} wsr_session_info_t;

typedef struct {
    uint32_t window;
    uint32_t owner;
    uint32_t viewer;
    uint32_t seqno;
    uint32_t format;
    uint32_t count;
    uint32_t total;
    uint32_t data_size;
    uint32_t from;              /* GET_DATA: there is no data yet; it can be made out of this format (0: only the owner can) */
    uint32_t copied;            /* GET_FORMATS: how many; GET_DATA: bytes the server has written into the program's memory itself */
} wsr_clipboard_info_t;

typedef struct {
    uint32_t window;
    uint32_t id;
    uint32_t flags;
    uint32_t vkey;
    uint32_t replaced;
} wsr_hotkey_info_t;

typedef struct {
    uint32_t usage;
    uint32_t flags;
    uint32_t target;
} wsr_rawinput_device_t;

typedef struct {
    uint32_t next_size;
    uint32_t time;
    uint32_t count;
    uint32_t device_count;
    uint32_t copied;
} wsr_rawinput_info_t;

typedef struct {
    uint32_t type;
    uint32_t size;
    uint64_t device;
    uint64_t wparam;
} wsr_rawinput_header_t;

typedef struct {
    uint16_t flags;
    uint16_t _pad;
    uint32_t buttons;
    uint32_t raw_buttons;
    int32_t  last_x;
    int32_t  last_y;
    uint32_t extra_information;
} wsr_rawmouse_t;

typedef struct {
    uint16_t make_code;
    uint16_t flags;
    uint16_t reserved;
    uint16_t vkey;
    uint32_t message;
    uint32_t extra_information;
} wsr_rawkeyboard_t;

typedef struct {
    uint32_t handle;
    int32_t  id;
    uint32_t pid;
    uint32_t tid;
    uint64_t proc;
    uint32_t unicode;
    uint32_t module_size;
    uint32_t flags;       /* WINEVENT_* flags given to SetWinEventHook (bit0 SKIPOWNTHREAD, bit1 SKIPOWNPROCESS) */
    uint32_t owner_tid;   /* thread that installed the hook */
    uint32_t target_tid;  /* hook only runs in this thread (0 = any) */
} wsr_hook_info_t;

typedef struct {
    int32_t enable;
    int32_t delay;
    int32_t period;
} wsr_keyboard_repeat_info_t;

typedef struct {
    int32_t x;
    int32_t y;
    uint32_t time;
    int32_t _pad;
    uint64_t info;
} wsr_cursor_pos_t;

typedef struct {
    uint32_t count;
    uint32_t copied;
    uint32_t handle;
    uint32_t prev_handle;
    int32_t prev_x;
    int32_t prev_y;
    int32_t x;
    int32_t y;
    int32_t show_count;
    int32_t prev_show_count;
    uint32_t time;
    uint32_t _pad;
    int32_t clip_left;
    int32_t clip_top;
    int32_t clip_right;
    int32_t clip_bottom;
} wsr_cursor_info_t;

typedef struct {
    uint32_t key;
    uint32_t state;
    uint32_t async;
    uint32_t input_lock;
    uint32_t copied;
    uint32_t target;
    uint64_t serial;
} wsr_key_state_info_t;

typedef struct {
    uint32_t msg;
    uint32_t _pad;
    uint64_t wparam;
    uint64_t lparam;
} wsr_mouse_transform_info_t;

typedef struct {
    uint32_t window;
    uint32_t top_window;
    uint32_t flags;
    uint32_t _pad;
    uint64_t lparam;
} wsr_mouse_activate_info_t;

typedef struct {
    uint32_t window;
    uint32_t flags;
    uint32_t _pad;
    uint64_t lparam;
} wsr_mouse_setcursor_info_t;

typedef struct {
    uint32_t atom;
    uint32_t total;
    uint32_t copied;
    uint32_t _pad;
} wsr_user_atom_info_t;

typedef struct {
    uint32_t handle;
    uint32_t type;
    uint32_t winstation;
    uint32_t flags;
    uint32_t obj_flags;
    uint32_t old_obj_flags;
    uint32_t access_mask;
    uint32_t _pad;
    uint32_t count;
    uint32_t total;
    uint32_t copied;
} wsr_winobj_info_t;

typedef struct {
    uint32_t shell_window;
    uint32_t shell_listview;
    uint32_t progman_window;
    uint32_t taskman_window;
    uint32_t old_shell_window;
    uint32_t old_shell_listview;
    uint32_t old_progman_window;
    uint32_t old_taskman_window;
} wsr_special_windows_info_t;

/* Request message (sent with msg_t.type = WSR_MSG_REQUEST). */
typedef struct {
    uint32_t op;            /* WSR_OP_* */
    uint32_t req_id;        /* echoed in reply */
    uint32_t client_pid;    /* server uses this to build "winclt:<pid>" */
    uint32_t _pad;

    union {
        struct {
            uint32_t manual_reset;
            uint32_t initial_state;
        } create_event;

        struct {
            uint32_t handle;
        } handle_arg;   /* set / reset / pulse / close */

        struct {
            uint32_t req_id;
        } cancel_wait;

        struct {
            uint32_t tid;
            uint32_t initial_signaled;
            uint32_t want_kernel_handle;
        } queue_get_event;

        struct {
            uint32_t tid;
            uint32_t wake_bits;
            uint32_t changed_bits;
            uint32_t wake_mask;
            uint32_t changed_mask;
            uint32_t event_action;  /* WSR_QUEUE_EVENT_* */
            uint32_t changed_clear_bits;
        } queue_update;

        struct {
            uint32_t tid;
            uint32_t clear_changed;     /* QUEUE_STATUS: of these kinds nothing is new any more after the answer */
        } queue_query_bits;

        struct {
            uint32_t tid;
            uint32_t sender_tid;
            uint32_t msg_id;       /* optional client-provided id for no-reply posts */
            uint32_t win;
            uint32_t msg;
            uint32_t type;
            uint32_t bits;
            uint32_t time;
            uint64_t wparam;
            uint64_t lparam;
            int32_t  x;
            int32_t  y;
            uint32_t hw_id;
            uint32_t hw_size;
            uint64_t hw_info;
            uint32_t hw_flags;
            uint32_t hw_source_device;
            uint32_t hw_source_origin;
            uint32_t rawinput_type;
            uint32_t rawinput_device;
            uint32_t rawinput_wparam;
            uint32_t rawinput_usage;
        } queue_post_message;

        struct {
            uint32_t tid;
            uint32_t msg_id;
            uint32_t hw_id;
            uint32_t _pad;
        } queue_remove_message;

        struct {
            uint32_t tid;          /* 0 = all queues */
            uint32_t win;
            uint32_t filter_bits;  /* 0 = any posted-message bits */
        } queue_clear_window;

        struct {
            uint32_t tid;          /* SET: WSR_ANSWER_HANDLED, or a thread that gets an answer of its own making */
            uint32_t bits;
            uint32_t remove;       /* GET: WSR_TAKE_*; SET: 0 = ReplyMessage, the message is still being handled */
            uint32_t payload_offset;
            uint64_t result;
            uint32_t payload_capacity;
            uint32_t _pad;
        } send_result;

        struct {
            uint32_t tid;
            uint32_t remove;
            uint32_t payload_capacity;
            uint32_t _pad;
        } sent_delivery;

        struct {
            uint32_t tid;
            uint32_t msg_id;       /* 0 = any matching posted message */
            uint32_t win;          /* 0 = any hwnd */
            uint32_t first;        /* message range start; 0 with last=0 means any */
            uint32_t last;         /* message range end */
            uint32_t filter_bits;  /* 0 = any queue bits */
            uint32_t remove;       /* 0 = peek, 1 = remove matching message */
            uint32_t skip_hw_id;   /* hardware id to ignore during peek */
            uint32_t payload_capacity; /* inline payload capacity in reply buffer */
            uint32_t clear_changed; /* these kinds have been looked at now (unless a sent message is the answer) */
        } queue_peek_message;

        struct {
            uint32_t tid;
            uint32_t msg_id;
            uint32_t offset;
            uint32_t capacity;
        } queue_payload;

        struct {
            uint32_t mask;          /* WSR_INPUT_* */
            wsr_input_state_t state;
            uint32_t tid;           /* whose (0 = the caller's); setting: only WSR_INPUT_SHOWN_IN, for another thread of the program */
            uint32_t object;        /* WSR_INPUT_SHOWN_IN: the shared object of that thread's message queue */
        } input_state;

        struct {
            uint32_t tid_from;
            uint32_t tid_to;
            uint32_t attach;
            uint32_t _pad;
        } thread_input;

        struct {
            uint32_t window;
            uint32_t msg;
            uint32_t flags;         /* WSR_MOUSE_DBLCLK_* */
            uint32_t time;
            uint64_t wparam;
            int32_t  x;
            int32_t  y;
        } mouse_dblclk;

        struct {
            uint32_t window;
            uint32_t msg;
            uint32_t flags;         /* WSR_MOUSE_TRANSFORM_* */
            uint32_t _pad;
            uint64_t wparam;
            int32_t  hittest;
            int32_t  x;
            int32_t  y;
        } mouse_transform;

        struct {
            uint32_t window;
            uint32_t msg;
            int32_t  hittest;
            uint32_t _pad;
        } mouse_activate;

        struct {
            uint32_t window;
            uint32_t msg;
            int32_t  hittest;
            uint32_t _pad;
        } mouse_setcursor;

        struct {
            uint32_t tid;
            uint32_t win;
            uint32_t msg;
            uint32_t rate_ms;
            uint32_t bits;
            uint32_t _pad;
            uint64_t id;
            uint64_t callback;
        } timer_set;

        struct {
            uint32_t tid;
            uint32_t win;
            uint32_t msg;
            uint32_t _pad;
            uint64_t id;
        } timer_kill;

        struct {
            uint32_t tid;
            uint32_t win;
        } timer_clear_window;

        struct {
            uint32_t tid;
            uint32_t bits;
        } timer_query;

        struct {
            uint32_t tid;
            uint32_t win;
            uint32_t first;
            uint32_t last;
            uint32_t remove;
            uint32_t clear_changed; /* as with queue_peek_message */
        } timer_peek;

        struct {
            uint32_t type;
            uint32_t tid;
            uint32_t pid;
            uint32_t count;
            uint32_t access_mask;
        } session_alloc_handle;

        struct {
            uint32_t count;
            uint32_t _pad;
        } session_alloc_object;

        struct {
            uint32_t index;
            uint32_t type;
            uint32_t generation;
            uint32_t tid;
            uint32_t pid;
            uint32_t _pad;
            uint64_t offset;
            uint64_t id;
        } session_set_entry;

        struct {
            uint32_t index;
            uint32_t generation;
            uint32_t type;
            uint32_t _pad;
        } session_invalidate;

        struct {
            uint32_t pid;
            uint32_t parent_pid;
            uint32_t main_tid;
            uint32_t image_subsystem;
        } process_register;

        struct {
            uint32_t pid;
        } process_arg;

        struct {
            uint32_t window;   /* 0 for CLASS_INFO_SET by atom (class defaults) */
            int32_t  offset;
            uint32_t size;
            uint32_t atom;     /* used when window == 0 */
            uint64_t new_info;
        } class_info;

        struct {
            uint32_t window;
            uint32_t owner;
            uint32_t viewer;
            uint32_t previous;
            uint32_t format;
            uint32_t lcid;
            uint32_t offset;
            uint32_t capacity;
            uint32_t flags;             /* WSR_CLIPBOARD_GET_*, _MAY_I */
            uint32_t seqno;             /* _GET_KNOWN: of what the caller has already */
            uint64_t address;           /* GET_DATA: the caller's buffer (capacity bytes): the server writes a big one there */
        } clipboard;

        struct {
            uint32_t window;
            uint32_t id;
            uint32_t flags;
            uint32_t vkey;
        } hotkey;

        struct {
            uint32_t header_size;
            uint32_t read_data;
            uint32_t count;       /* GET_BUFFER byte capacity / UPDATE count */
            uint32_t offset;      /* GET_BUFFER byte offset for oversized records */
        } rawinput;

        struct {
            uint32_t handle;
            int32_t  id;
            uint32_t pid;
            uint32_t tid;
            int32_t  event_min;
            int32_t  event_max;
            uint64_t proc;
            uint32_t flags;
            uint32_t unicode;
            uint32_t get_next;
            int32_t  event;
            uint32_t window;
            int32_t  object_id;
            int32_t  child_id;
            uint32_t module_capacity;
        } hook;

        struct {
            int32_t enable;
            int32_t delay;
            int32_t period;
        } keyboard_repeat;

        struct {
            uint32_t flags;
            uint32_t capacity;
            uint32_t handle;
            int32_t show_count;
            int32_t x;
            int32_t y;
            uint32_t time;
            uint64_t info;
            int32_t clip_left;
            int32_t clip_top;
            int32_t clip_right;
            int32_t clip_bottom;
        } cursor;

        struct {
            uint32_t async;
            int32_t key;
            uint32_t input_lock;
            uint32_t target;
            uint32_t msg;
            uint32_t _pad;
            uint64_t wparam;
        } key_state;

        struct {
            uint32_t atom;
            uint32_t capacity;
        } user_atom;

        struct {
            uint32_t handle;
            uint32_t winstation;
            uint32_t flags;
            uint32_t obj_flags;
            uint32_t capacity;
            uint32_t type;
            uint32_t process_id;
            uint32_t thread_id;
        } winobj;

        struct {
            uint32_t window;
            uint32_t color_key;
            uint32_t alpha;
            uint32_t flags;
        } window_layered;

        struct {
            uint32_t window;
            uint32_t parent;
            uint32_t owner;
            uint32_t owner_tid;
            uint32_t mask;
            uint32_t _pad;
        } window_meta;

        struct {
            uint32_t window;
            uint32_t mask;
            uint32_t style;
            uint32_t ex_style;
            uint32_t id;
            uint32_t is_unicode;
            uint32_t class_atom;
            uint32_t help_context;
            int32_t  pixel_format;
            uint32_t display_affinity;
            uint64_t icon_big;
            uint64_t icon_small;
            uint64_t icon_small2;
            uint64_t sys_menu;
            uint64_t instance;
            uint64_t userdata;
            uint64_t last_active;
        } window_info;

        struct {
            uint32_t window;
            int32_t  offset;
            uint32_t size;
            uint32_t _pad;
            uint64_t new_value;
        } window_extra;

        struct {
            uint32_t window;
            uint32_t _pad;
            int32_t window_left;
            int32_t window_top;
            int32_t window_right;
            int32_t window_bottom;
            int32_t client_left;
            int32_t client_top;
            int32_t client_right;
            int32_t client_bottom;
            int32_t visible_left;
            int32_t visible_top;
            int32_t visible_right;
            int32_t visible_bottom;
            int32_t surface_left;
            int32_t surface_top;
            int32_t surface_right;
            int32_t surface_bottom;
        } window_rects;

        struct {
            uint32_t window;
            uint32_t previous;
            uint32_t swp_flags;
            uint32_t paint_flags;
            uint32_t desktop;
            uint32_t capacity;
            int32_t window_left;
            int32_t window_top;
            int32_t window_right;
            int32_t window_bottom;
            int32_t client_left;
            int32_t client_top;
            int32_t client_right;
            int32_t client_bottom;
            int32_t visible_left;
            int32_t visible_top;
            int32_t visible_right;
            int32_t visible_bottom;
            int32_t surface_left;
            int32_t surface_top;
            int32_t surface_right;
            int32_t surface_bottom;
        } window_pos;

        struct {
            uint32_t window;
            uint32_t flags;
            uint32_t show_cmd;
            uint32_t _pad;
            int32_t min_x;
            int32_t min_y;
            int32_t max_x;
            int32_t max_y;
            int32_t normal_left;
            int32_t normal_top;
            int32_t normal_right;
            int32_t normal_bottom;
        } window_placement;

        struct {
            uint32_t window;
            uint32_t parent;
            uint32_t previous;
            uint32_t capacity;
        } window_zorder;

        struct {
            uint32_t window;
            uint32_t capacity;
            int32_t  rect_left;
            int32_t  rect_top;
            int32_t  rect_right;
            int32_t  rect_bottom;
        } window_zorder_update;

        struct {
            uint32_t window;
            uint32_t owner_tid;
            uint32_t needs_update;
            uint32_t needs_erase;
            uint32_t needs_ncpaint;
            uint32_t paint_flags;
            uint32_t rect_capacity;
            uint32_t rect_count;
        } window_paint;

        struct {
            uint32_t window;
            uint32_t parent;
            uint32_t owner;
            uint32_t owner_tid;
            uint32_t previous;
            uint32_t capacity;
            uint32_t session_index;
            uint32_t session_type;
            uint32_t session_generation;
            uint32_t session_tid;
            uint32_t session_pid;
            uint32_t _pad;
            uint64_t session_offset;
            uint64_t session_id;
            uint32_t create_flags;
            uint32_t dpi_context;
            uint64_t class_offset;
            uint64_t class_id;
            uint32_t style;
            uint32_t ex_style;
            uint32_t id;
            uint32_t is_unicode;
            uint32_t class_atom;
            uint32_t help_context;
            int32_t  pixel_format;
            uint32_t display_affinity;
            uint64_t icon_big;
            uint64_t icon_small;
            uint64_t icon_small2;
            uint64_t sys_menu;
            uint32_t info_mask;
            uint32_t needs_update;
            uint32_t needs_erase;
            uint32_t needs_ncpaint;
            uint32_t paint_flags;
            uint64_t instance;
            uint64_t userdata;
            uint64_t last_active;
            int32_t window_left;
            int32_t window_top;
            int32_t window_right;
            int32_t window_bottom;
            int32_t client_left;
            int32_t client_top;
            int32_t client_right;
            int32_t client_bottom;
            int32_t visible_left;
            int32_t visible_top;
            int32_t visible_right;
            int32_t visible_bottom;
            int32_t surface_left;
            int32_t surface_top;
            int32_t surface_right;
            int32_t surface_bottom;
        } window_create;

        struct {
            uint32_t parent;
            uint32_t desktop;
            int32_t  x;
            int32_t  y;
            uint32_t capacity;
            uint32_t _pad;
        } window_children;

        struct {
            uint32_t parent;
            uint32_t child;
            uint32_t atom;
            uint32_t capacity;
        } window_class_windows;

        struct {
            uint32_t parent;
            uint32_t window;
            uint32_t flags;
            uint32_t owner_tid;
            uint32_t capacity;
        } window_list;

        struct {
            uint32_t owner;
            uint32_t show;
            uint32_t _pad[2];
        } window_show_owned_popups;

        struct {
            uint32_t window;
            int32_t  bar;
            int32_t  min_pos;
            int32_t  max_pos;
            int32_t  page;
            int32_t  pos;
            uint32_t flags;
            uint32_t painted;
        } window_scroll;

        struct {
            uint32_t window;
            uint32_t from_child;
            uint32_t flags;
            uint32_t rect_capacity;
        } window_update_region;

        struct {
            uint32_t window;
            uint32_t flags;
            uint32_t rect_capacity;
            uint32_t rect_start;     /* first rectangle to copy: a region of more rectangles than one
                                      * reply holds is fetched in pieces (was padding, always 0) */
        } window_visible_region;

        struct {
            uint32_t window;
            uint32_t _pad;
        } window_query;

        struct {
            uint32_t window;
            uint32_t capacity;
        } window_parents;

        struct {
            uint32_t from;
            uint32_t to;
        } window_offset;

        struct {
            uint32_t flags;
            uint32_t shell_window;
            uint32_t shell_listview;
            uint32_t progman_window;
            uint32_t taskman_window;
            uint32_t clear_window;
        } special_windows;

        struct {
            uint32_t increment;
            uint32_t count;
        } winstation_monitors;

        struct {
            uint32_t count;
            uint32_t wait_all;     /* 0=WaitAny, 1=WaitAll */
            int32_t  timeout_ms;   /* -1 = INFINITE */
            uint32_t _pad;
            uint32_t handles[WSR_WAIT_INLINE_HANDLES];
        } wait;
    };
} wsr_request_t;

typedef struct {
    uint32_t msg_id;
    uint32_t win;
    uint32_t msg;
    uint32_t type;
    uint32_t bits;
    uint32_t time;
    uint32_t sender_tid;
    uint32_t _pad;
    uint64_t wparam;
    uint64_t lparam;
    int32_t  x;
    int32_t  y;
    uint32_t hw_id;
    uint32_t hw_size;
    uint64_t hw_info;
    uint32_t hw_flags;
    uint32_t hw_source_device;
    uint32_t hw_source_origin;
    uint32_t rawinput_type;
    uint32_t rawinput_device;
    uint32_t rawinput_wparam;
    uint32_t rawinput_usage;
    uint32_t payload_size;
    uint32_t payload_copied;
} wsr_queue_message_info_t;

typedef struct {
    uint32_t bits;
    uint32_t payload_size;
    uint64_t result;
    uint32_t payload_copied;
    uint32_t _pad;
} wsr_send_result_info_t;

typedef struct {
    uint32_t atom;
    uint32_t style;
    int32_t  cls_extra;
    int32_t  win_extra;
    uint32_t name_offset;
    uint32_t name_size;
    uint32_t name_copied;
    uint32_t shared_index;
    uint64_t instance;
    uint64_t client_ptr;
    uint64_t hbr_background;
    uint64_t hcursor;
    uint64_t hicon;
    uint64_t hicon_sm;
    uint64_t locator_id;
    uint64_t locator_offset;
    uint64_t info_value;
} wsr_class_info_t;

typedef struct {
    uint32_t atom;
    uint32_t string;
    uint64_t data;
} wsr_property_data_t;

typedef struct {
    uint32_t total;
    uint32_t copied;
    uint64_t data;
} wsr_window_property_info_t;

typedef struct {
    uint32_t length;
    uint32_t copied;
} wsr_window_text_info_t;

typedef struct {
    uint32_t color_key;
    uint32_t alpha;
    uint32_t flags;
    uint32_t present;           /* 1 = the program said so, 2 = of itself: a window that was there already became a layered one */
} wsr_window_layered_info_t;

typedef struct {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
} wsr_rect_t;

typedef struct {
    wsr_rect_t raw;
    wsr_rect_t virt;
    uint32_t flags;
    uint32_t dpi;
} wsr_monitor_info_t;

typedef struct {
    uint64_t serial;
    uint32_t count;
    uint32_t incremented;
} wsr_winstation_monitors_info_t;

typedef struct {
    uint32_t total;
    uint32_t copied;
    uint32_t present;
    uint32_t _pad;
} wsr_window_region_info_t;

typedef struct {
    uint32_t window;
    uint32_t parent;
    uint32_t owner;
    uint32_t owner_tid;
    uint32_t old_parent;
    uint32_t old_owner;
    uint32_t old_owner_tid;
    uint32_t present;
} wsr_window_meta_info_t;

typedef struct {
    uint32_t window;
    uint32_t style;
    uint32_t ex_style;
    uint32_t id;
    uint32_t is_unicode;
    uint32_t present;
    uint32_t class_atom;
    uint32_t help_context;
    int32_t  pixel_format;
    uint32_t display_affinity;
    uint32_t internal_flags;
    uint32_t _pad;
    uint64_t icon_big;
    uint64_t icon_small;
    uint64_t icon_small2;
    uint64_t sys_menu;
    uint64_t instance;
    uint64_t userdata;
    uint64_t last_active;
    uint64_t old_value;
} wsr_window_info_t;

typedef struct {
    uint32_t window;
    int32_t  offset;
    uint32_t size;
    uint32_t present;
    uint64_t value;
    uint64_t old_value;
} wsr_window_extra_info_t;

typedef struct {
    uint32_t window;
    uint32_t present;
    wsr_rect_t window_rect;
    wsr_rect_t client_rect;
    wsr_rect_t visible_rect;
    wsr_rect_t surface_rect;
} wsr_window_rects_info_t;

typedef struct {
    uint32_t window;
    uint32_t present;
    uint32_t flags;
    uint32_t show_cmd;
    int32_t min_x;
    int32_t min_y;
    int32_t max_x;
    int32_t max_y;
    wsr_rect_t normal_rect;
} wsr_window_placement_info_t;

typedef struct {
    uint32_t window;
    int32_t  bar;
    uint32_t present;
    uint32_t flags;
    int32_t  min_pos;
    int32_t  max_pos;
    int32_t  page;
    int32_t  pos;
    uint32_t painted;
    uint32_t _pad;
} wsr_window_scroll_info_t;

typedef struct {
    uint32_t window;
    uint32_t z_order;
} wsr_window_zorder_entry_t;

typedef struct {
    uint32_t window;
    uint32_t parent;
    uint32_t previous;
    uint32_t total;
    uint32_t copied;
    uint32_t z_order;
    uint32_t topmost;       /* the window is topmost now */
} wsr_window_zorder_info_t;

typedef struct {
    uint32_t window;
    uint32_t owner_tid;
    uint32_t needs_update;
    uint32_t needs_erase;
    uint32_t needs_ncpaint;
    uint32_t paint_flags;
    uint32_t present;
    uint32_t total;
    uint32_t update_rect_total;
    uint32_t update_rect_copied;
    uint32_t owner_tid_total;
    uint32_t owner_tid_copied;
} wsr_window_paint_info_t;

typedef struct {
    uint32_t parent;
    uint32_t desktop;
    int32_t  x;
    int32_t  y;
    uint32_t count;
    uint32_t copied;
} wsr_window_children_info_t;
/* WSR_OP_WINDOW_CHILDREN_FROM_POINT, in window_children.capacity: at the desktop the windows of all programs count (WindowFromPoint), else only the
 * caller's own (where a message of the mouse goes that the window manager has given to this program) */
#define WSR_POINT_OF_EVERYBODY 0x80000000u

typedef struct {
    uint32_t window;
    uint32_t parent;
    uint32_t owner;
    uint32_t owner_tid;
    uint32_t first_child;
    uint32_t last_child;
    uint32_t first_sibling;
    uint32_t last_sibling;
    uint32_t prev_sibling;
    uint32_t next_sibling;
    uint32_t present;
    uint32_t _pad;
} wsr_window_tree_info_t;

typedef struct {
    uint32_t window;
    uint32_t count;
    uint32_t copied;
    uint32_t present;
} wsr_window_parents_info_t;

typedef struct {
    uint32_t from;
    uint32_t to;
    int32_t x;
    int32_t y;
    wsr_window_rects_info_t from_rects;
    wsr_window_rects_info_t to_rects;
} wsr_window_offset_info_t;

typedef struct {
    uint32_t child;
    uint32_t flags;
    uint32_t total_size;
    uint32_t rect_count;
    uint32_t rect_copied;
    uint32_t present;
    uint32_t marked_others;     /* painting it paints over other windows: they are marked now (their threads are to be told) */
} wsr_window_update_region_info_t;

typedef struct {
    uint32_t top_win;
    uint32_t paint_flags;
    uint32_t total_size;
    uint32_t rect_count;
    uint32_t rect_copied;
    uint32_t present;
    wsr_rect_t win_rect;
    wsr_rect_t top_rect;
} wsr_window_visible_region_info_t;

typedef struct {
    uint32_t win;
    uint32_t msg;
    uint32_t bits;
    uint32_t time;
    uint32_t next_timeout_ms;
    uint32_t _pad;
    uint64_t id;
    uint64_t callback;
} wsr_timer_info_t;

/* Variable-size WAIT request. The first four fields intentionally match
 * wsr_request_t so the server can inspect op/req_id/client_pid uniformly. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t count;
    uint32_t wait_all;
    int32_t  timeout_ms;
    uint32_t _pad2;
    uint32_t handles[1];
} wsr_wait_request_t;

#define WSR_WAIT_REQUEST_HEADER_SIZE ((uint32_t)offsetof(wsr_wait_request_t, handles))
#define WSR_WAIT_MAX_HANDLES \
    ((uint32_t)((WSR_MSG_MAX_PAYLOAD - WSR_WAIT_REQUEST_HEADER_SIZE) / sizeof(uint32_t)))

/* Variable-size CLIPBOARD_SET_DATA request. The first four fields
 * intentionally match wsr_request_t. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t format;
    uint32_t lcid;
    uint32_t total_size;
    uint32_t offset;
    uint32_t chunk_size;
    uint32_t flags;
    uint64_t address;           /* WSR_CLIPBOARD_SET_DIRECT: where the data lies in the caller's memory */
    uint8_t data[1];
} wsr_clipboard_data_request_t;

#define WSR_CLIPBOARD_DATA_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_clipboard_data_request_t, data))
#define WSR_CLIPBOARD_MAX_SET_CHUNK \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_CLIPBOARD_DATA_REQUEST_HEADER_SIZE))

/* Variable-size QUEUE_POST_MESSAGE_PAYLOAD request. The first four fields
 * intentionally match wsr_request_t; the queue-message fields intentionally
 * match wsr_request_t.queue_post_message. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t tid;
    uint32_t sender_tid;
    uint32_t msg_id;
    uint32_t win;
    uint32_t msg;
    uint32_t type;
    uint32_t bits;
    uint32_t time;
    uint64_t wparam;
    uint64_t lparam;
    int32_t  x;
    int32_t  y;
    uint32_t hw_id;
    uint32_t hw_size;
    uint64_t hw_info;
    uint32_t hw_flags;
    uint32_t hw_source_device;
    uint32_t hw_source_origin;
    uint32_t rawinput_type;
    uint32_t rawinput_device;
    uint32_t rawinput_wparam;
    uint32_t rawinput_usage;
    uint32_t payload_size;
    uint32_t _pad2;
    uint8_t data[1];
} wsr_queue_message_payload_request_t;

#define WSR_QUEUE_MESSAGE_PAYLOAD_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_queue_message_payload_request_t, data))
#define WSR_QUEUE_MESSAGE_MAX_PAYLOAD \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_QUEUE_MESSAGE_PAYLOAD_REQUEST_HEADER_SIZE))

typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t tid;
    uint32_t sender_tid;
    uint32_t msg_id;
    uint32_t win;
    uint32_t msg;
    uint32_t type;
    uint32_t bits;
    uint32_t time;
    uint64_t wparam;
    uint64_t lparam;
    int32_t  x;
    int32_t  y;
    uint32_t hw_id;
    uint32_t hw_size;
    uint64_t hw_info;
    uint32_t hw_flags;
    uint32_t hw_source_device;
    uint32_t hw_source_origin;
    uint32_t rawinput_type;
    uint32_t rawinput_device;
    uint32_t rawinput_wparam;
    uint32_t rawinput_usage;
    uint32_t total_size;
    uint32_t offset;
    uint32_t chunk_size;
    uint32_t commit;
    uint8_t data[1];
} wsr_queue_message_payload_chunk_request_t;

#define WSR_QUEUE_MESSAGE_PAYLOAD_CHUNK_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_queue_message_payload_chunk_request_t, data))
#define WSR_QUEUE_MESSAGE_MAX_PAYLOAD_CHUNK \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_QUEUE_MESSAGE_PAYLOAD_CHUNK_REQUEST_HEADER_SIZE))

/* SEND_RESULT_SET*, tid: the answer to the message this thread is handling, the newest that it has taken.  The server knows who has sent it. */
#define WSR_ANSWER_HANDLED 0xffffffffu
/* SEND_RESULT_GET, remove: what happens to the answer to the newest message this thread has sent */
#define WSR_TAKE 1u                 /* it is taken */
#define WSR_TAKE_WHOLE 2u           /* ... when all of it goes with this reply */
#define WSR_TAKE_OR_DROP 4u         /* there is none yet: nobody waits for it any more, and nobody gets the message who has not taken it */

/* Variable-size SEND_RESULT_SET_PAYLOAD request. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t tid;
    uint32_t bits;
    uint64_t result;
    uint32_t payload_size;
    uint32_t remove;
    uint8_t data[1];
} wsr_send_result_payload_request_t;

#define WSR_SEND_RESULT_PAYLOAD_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_send_result_payload_request_t, data))
#define WSR_SEND_RESULT_MAX_PAYLOAD \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_SEND_RESULT_PAYLOAD_REQUEST_HEADER_SIZE))

typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t tid;
    uint32_t bits;
    uint64_t result;
    uint32_t total_size;
    uint32_t offset;
    uint32_t chunk_size;
    uint32_t commit;
    uint32_t remove;
    uint32_t _pad2;
    uint8_t data[1];
} wsr_send_result_payload_chunk_request_t;

#define WSR_SEND_RESULT_PAYLOAD_CHUNK_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_send_result_payload_chunk_request_t, data))
#define WSR_SEND_RESULT_MAX_PAYLOAD_CHUNK \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_SEND_RESULT_PAYLOAD_CHUNK_REQUEST_HEADER_SIZE))

/* Variable-size RAWINPUT_UPDATE_DEVICES request. The first four fields
 * intentionally match wsr_request_t. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t count;
    uint32_t _pad2;
    wsr_rawinput_device_t devices[1];
} wsr_rawinput_devices_request_t;

#define WSR_RAWINPUT_DEVICES_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_rawinput_devices_request_t, devices))
#define WSR_RAWINPUT_MAX_DEVICES \
    ((uint32_t)((WSR_MSG_MAX_PAYLOAD - WSR_RAWINPUT_DEVICES_REQUEST_HEADER_SIZE) / \
                sizeof(wsr_rawinput_device_t)))

/* Variable-size HOOK_SET request. The first four fields intentionally match
 * wsr_request_t. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t handle;
    int32_t  id;
    uint32_t pid;
    uint32_t tid;
    int32_t  event_min;
    int32_t  event_max;
    uint64_t proc;
    uint32_t flags;
    uint32_t unicode;
    uint32_t module_size;
    uint32_t owner_tid;
    uint8_t data[1];
} wsr_hook_set_request_t;

#define WSR_HOOK_SET_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_hook_set_request_t, data))
#define WSR_HOOK_MAX_MODULE_BYTES \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_HOOK_SET_REQUEST_HEADER_SIZE))

/* Variable-size KEY_STATE_SET request. The first four fields intentionally
 * match wsr_request_t. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t async;
    uint32_t input_lock;
    uint32_t data_size;
    uint32_t _pad2;
    uint8_t data[1];
} wsr_key_state_set_request_t;

#define WSR_KEY_STATE_SET_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_key_state_set_request_t, data))
#define WSR_KEY_STATE_MAX_SET_BYTES \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_KEY_STATE_SET_REQUEST_HEADER_SIZE))

/* Variable-size USER_ATOM_ADD request. The first four fields intentionally
 * match wsr_request_t. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t name_size;
    uint32_t _pad2;
    uint8_t name[1];
} wsr_user_atom_add_request_t;

#define WSR_USER_ATOM_ADD_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_user_atom_add_request_t, name))
#define WSR_USER_ATOM_MAX_NAME_BYTES \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_USER_ATOM_ADD_REQUEST_HEADER_SIZE))

/* Variable-size WINSTATION/DESKTOP create/open request. The first four fields
 * intentionally match wsr_request_t. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t winstation;
    uint32_t flags;
    uint32_t obj_flags;
    uint32_t access_mask;
    uint32_t name_size;
    uint8_t name[1];
} wsr_winobj_name_request_t;

#define WSR_WINOBJ_NAME_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_winobj_name_request_t, name))
#define WSR_WINOBJ_MAX_NAME_BYTES \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_WINOBJ_NAME_REQUEST_HEADER_SIZE))

/* Variable-size WINSTATION/DESKTOP security descriptor request. The first four
 * fields intentionally match wsr_request_t. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t handle;
    uint32_t security_info;
    uint32_t security_size;
    uint32_t _pad2;
    uint8_t data[1];
} wsr_winobj_security_request_t;

#define WSR_WINOBJ_SECURITY_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_winobj_security_request_t, data))

/* Variable-size CLASS create/destroy request. The first four fields
 * intentionally match wsr_request_t. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t local;
    uint32_t atom;
    uint32_t style;
    uint32_t name_offset;
    uint64_t instance;
    uint64_t client_ptr;
    uint64_t hbr_background;
    uint64_t hcursor;
    uint64_t hicon;
    uint64_t hicon_sm;
    int32_t  cls_extra;
    int32_t  win_extra;
    uint32_t name_size;
    uint32_t _pad2;
    uint8_t name[1];
} wsr_class_create_request_t;

#define WSR_CLASS_CREATE_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_class_create_request_t, name))
#define WSR_CLASS_MAX_NAME_BYTES \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_CLASS_CREATE_REQUEST_HEADER_SIZE))

typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t atom;
    uint32_t name_size;
    uint64_t instance;
    uint8_t name[1];
} wsr_class_destroy_request_t;

#define WSR_CLASS_DESTROY_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_class_destroy_request_t, name))

typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t atom;
    uint32_t name_size;
    uint32_t name_capacity;
    uint32_t _pad2;
    uint64_t instance;
    uint8_t name[1];
} wsr_class_query_request_t;

#define WSR_CLASS_QUERY_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_class_query_request_t, name))
/* class query by name over every process (instance field): FindWindow */
#define WSR_CLASS_QUERY_ANY_PROCESS 0xFFFFFFFFFFFFFFFFull
#define WSR_CLASS_QUERY_MAX_NAME_BYTES \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_CLASS_QUERY_REQUEST_HEADER_SIZE))

/* Variable-size window property request. The first four fields intentionally
 * match wsr_request_t. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t window;
    uint32_t atom;
    uint32_t name_size;
    uint32_t capacity;
    uint64_t data;
    uint8_t name[1];
} wsr_window_property_request_t;

#define WSR_WINDOW_PROPERTY_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_window_property_request_t, name))
#define WSR_WINDOW_PROPERTY_MAX_NAME_BYTES \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_WINDOW_PROPERTY_REQUEST_HEADER_SIZE))

/* Variable-size window text request. The first four fields intentionally
 * match wsr_request_t. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t window;
    uint32_t capacity;
    uint32_t text_size;
    uint32_t _pad2;
    uint8_t text[1];
} wsr_window_text_request_t;

#define WSR_WINDOW_TEXT_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_window_text_request_t, text))
#define WSR_WINDOW_TEXT_MAX_BYTES \
    ((uint32_t)(WSR_MSG_MAX_PAYLOAD - WSR_WINDOW_TEXT_REQUEST_HEADER_SIZE))

/* Variable-size window region request. The first four fields intentionally
 * match wsr_request_t. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t window;
    uint32_t capacity;          /* SET: WSR_REGION_... */
    uint32_t rect_count;
    uint32_t start;             /* GET: from this rectangle on, SET: these belong behind the first `start` ones; a round window has more than one message holds */
    wsr_rect_t rects[1];
} wsr_window_region_request_t;

#define WSR_REGION_REDRAW 1u    /* what comes out from under the window, and what is new of it, is to be painted */
#define WSR_REGION_MORE   2u    /* this is not all of it yet */

#define WSR_WINDOW_REGION_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_window_region_request_t, rects))
#define WSR_WINDOW_REGION_MAX_RECTS \
    ((uint32_t)((WSR_MSG_MAX_PAYLOAD - WSR_WINDOW_REGION_REQUEST_HEADER_SIZE) / sizeof(wsr_rect_t)))

/* Variable-size WINDOW_PAINT_SET/GET request. The first four fields
 * intentionally match wsr_request_t. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t window;
    uint32_t owner_tid;
    uint32_t needs_update;
    uint32_t needs_erase;
    uint32_t needs_ncpaint;
    uint32_t paint_flags;
    uint32_t rect_capacity;
    uint32_t rect_count;
    wsr_rect_t rects[1];
} wsr_window_paint_request_t;

#define WSR_WINDOW_PAINT_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_window_paint_request_t, rects))
#define WSR_RDW_FRAME_PAINTED 0x80000000u     /* WSR_OP_WINDOW_REDRAW, paint_flags: the frame is painted, nothing else changes */

#define WSR_WINDOW_PAINT_MAX_RECTS \
    ((uint32_t)((WSR_MSG_MAX_PAYLOAD - WSR_WINDOW_PAINT_REQUEST_HEADER_SIZE) / sizeof(wsr_rect_t)))

/* Variable-size WINSTATION_MONITORS_SET request. */
typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid;
    uint32_t _pad;
    uint32_t increment;
    uint32_t count;
    wsr_monitor_info_t monitors[1];
} wsr_winstation_monitors_request_t;

#define WSR_WINSTATION_MONITORS_REQUEST_HEADER_SIZE \
    ((uint32_t)offsetof(wsr_winstation_monitors_request_t, monitors))
#define WSR_WINSTATION_MAX_MONITORS \
    ((uint32_t)((WSR_MSG_MAX_PAYLOAD - WSR_WINSTATION_MONITORS_REQUEST_HEADER_SIZE) / sizeof(wsr_monitor_info_t)))

/* How a thread's queue looks after the request: with the answers to QUEUE_STATUS, QUEUE_PEEK_MESSAGE and TIMER_PEEK.  The program keeps it and asks
 * again only when its count of news has moved (WSR_SESSION_NEWS), a timer has become due or it has asked for something itself that can change it. */
typedef struct {
    uint32_t valid;
    uint32_t news;           /* the thread's count of news it belongs to */
    uint32_t bits;           /* QS_*: what is there - messages, an answer to a message the thread has sent, a due timer, something to paint */
    uint32_t fresh;          /* ... that has come since a get_message looked at its kind last */
    uint32_t timer_next_ms;  /* until the next timer becomes due, 0xffffffff: there is none */
    uint32_t paint;          /* how many windows have something to paint */
} wsr_queue_look_t;

/* Reply message (sent with msg_t.type = WSR_MSG_REPLY). */
typedef struct {
    uint32_t op;       /* echoed */
    uint32_t req_id;   /* echoed */
    uint32_t status;   /* WSR_STATUS_* (for WAIT: signaled index, TIMEOUT, or FAILED) */
    uint32_t value;    /* op-specific: CREATE_EVENT→handle */
    uint32_t tree_gen; /* window-tree generation (create/destroy/parent/owner/z-order) for client tree caches */
    uint32_t hook_gen; /* server hook-table generation (bumped on every set/remove); lets clients cache hook chains */
    uint32_t kernel_handle; /* QUEUE_GET_EVENT: the event in the asker's own handle table; 0 = wait here, with "value" */
    uint32_t _pad;
    wsr_queue_look_t look;
    wsr_queue_message_info_t queue_message; /* QUEUE_PEEK_MESSAGE payload */
    wsr_send_result_info_t send_result;      /* SEND_RESULT_* payload */
    wsr_input_state_t input_state;           /* INPUT_* state payload */
    wsr_thread_input_info_t thread_input;     /* THREAD_INPUT_ATTACH payload */
    wsr_timer_info_t timer;                  /* TIMER_* payload */
    wsr_session_info_t session;              /* SESSION_* payload */
    wsr_clipboard_info_t clipboard;          /* CLIPBOARD_* metadata */
    wsr_hotkey_info_t hotkey;                /* HOTKEY_* metadata */
    wsr_rawinput_info_t rawinput;            /* RAWINPUT_* metadata */
    wsr_hook_info_t hook;                    /* HOOK_* metadata */
    wsr_keyboard_repeat_info_t keyboard_repeat; /* KEYBOARD_REPEAT metadata */
    wsr_cursor_info_t cursor;                /* CURSOR_* metadata */
    wsr_key_state_info_t key_state;          /* KEY_STATE_* metadata */
    wsr_mouse_transform_info_t mouse_transform; /* MOUSE_MESSAGE_TRANSFORM metadata */
    wsr_mouse_activate_info_t mouse_activate; /* MOUSE_ACTIVATE_PREPARE metadata */
    wsr_mouse_setcursor_info_t mouse_setcursor; /* MOUSE_SETCURSOR_PREPARE metadata */
    wsr_user_atom_info_t user_atom;          /* USER_ATOM_* metadata */
    wsr_class_info_t class_info;             /* CLASS_* metadata */
    wsr_window_property_info_t window_property; /* WINDOW_PROP_* metadata */
    wsr_window_text_info_t window_text;      /* WINDOW_TEXT_* metadata */
    wsr_window_layered_info_t window_layered; /* WINDOW_LAYERED_* metadata */
    wsr_window_region_info_t window_region;  /* WINDOW_REGION_* metadata */
    wsr_window_meta_info_t window_meta;      /* WINDOW_META_* metadata */
    wsr_window_info_t window_info;           /* WINDOW_INFO_* metadata */
    wsr_window_extra_info_t window_extra;     /* WINDOW_EXTRA_* metadata */
    wsr_window_rects_info_t window_rects;    /* WINDOW_RECTS_* metadata */
    wsr_window_placement_info_t window_placement; /* WINDOW_PLACEMENT_* metadata */
    wsr_window_scroll_info_t window_scroll;  /* WINDOW_SCROLL_* metadata */
    wsr_window_zorder_info_t window_zorder;  /* WINDOW_ZORDER_* metadata */
    wsr_window_paint_info_t window_paint;    /* WINDOW_PAINT_* metadata */
    wsr_window_children_info_t window_children; /* WINDOW_CHILDREN_FROM_POINT metadata */
    wsr_window_tree_info_t window_tree;       /* WINDOW_TREE_GET metadata */
    wsr_window_parents_info_t window_parents; /* WINDOW_PARENTS_GET metadata */
    wsr_window_offset_info_t window_offset;   /* WINDOW_OFFSET_GET metadata */
    wsr_window_update_region_info_t window_update_region; /* WINDOW_UPDATE_REGION metadata */
    wsr_window_visible_region_info_t window_visible_region; /* WINDOW_VISIBLE_REGION metadata */
    wsr_winobj_info_t winobj;                /* WINOBJ_* metadata */
    wsr_special_windows_info_t special_windows; /* SPECIAL_WINDOWS_* metadata */
    wsr_winstation_monitors_info_t winstation_monitors; /* WINSTATION_MONITORS_SET metadata */
    uint8_t clipboard_data[WSR_REPLY_DATA_SIZE];
} wsr_reply_t;

#endif /* WIN32SRV_PROTO_H */
