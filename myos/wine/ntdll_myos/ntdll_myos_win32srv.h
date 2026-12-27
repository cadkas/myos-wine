/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * ntdll_myos_win32srv.h — Client-side shim for talking to WIN32SRV.EXE.
 */
#ifndef NTDLL_MYOS_WIN32SRV_H
#define NTDLL_MYOS_WIN32SRV_H

#include <stdint.h>
#include "../../userland/win32srv_proto.h"

/* Top bit of Wine's 32-bit obj_handle_t tags server-managed handles.
 * Return them in sign-extended form so wine_server_obj_handle() accepts
 * them when win32u passes handles through server request structs. */
#define WSR_CLIENT_HANDLE_BIT  ((uintptr_t)1 << 31)

static inline int wsr_is_client_handle(HANDLE handle)
{
    return (((uintptr_t)handle & WSR_CLIENT_HANDLE_BIT) != 0);
}

static inline uint32_t wsr_srv_from_handle(HANDLE handle)
{
    return ((uint32_t)(uintptr_t)handle) & ~(uint32_t)WSR_CLIENT_HANDLE_BIT & ~3u;   /* tag bits (A4 step 3) */
}

static inline HANDLE wsr_handle_from_srv(uint32_t handle)
{
    return (HANDLE)(intptr_t)(int32_t)(handle | (uint32_t)WSR_CLIENT_HANDLE_BIT);
}

/* Returns 1 if the server is reachable, 0 if not. */
int  win32srv_client_ready(void);

/* Force a re-probe of the server (re-open queues). */
void win32srv_client_reset(void);

int  ntdll_win32srv_handle_track_raw(uint32_t handle, int inherit);
int  ntdll_win32srv_raw_handle_get_inherit(uint32_t handle, int *inherit_out);
int  ntdll_win32srv_raw_handle_release(uint32_t handle);
int  ntdll_win32srv_raw_handle_set_inherit(uint32_t handle, int inherit);

int  win32srv_create_event(int manual_reset, int initial_state,
                           uint32_t *out_handle);
int  win32srv_set_event   (uint32_t handle);
int  win32srv_reset_event (uint32_t handle);
int  win32srv_pulse_event (uint32_t handle);
int  win32srv_close_handle(uint32_t handle);
int  win32srv_addref_handle(uint32_t handle);
int  win32srv_process_register(uint32_t pid, uint32_t parent_pid,
                               uint32_t main_tid, uint32_t image_subsystem);
int  win32srv_process_init_done(uint32_t pid);
int  win32srv_process_get_idle_event(uint32_t pid, HANDLE *out_handle);
int  win32srv_process_exit(uint32_t pid);
/* the clipboard: 0 = the server has answered, -1 = there is none; *out_status = its answer */
int  win32srv_clipboard_open(uint32_t window, uint32_t lcid, wsr_clipboard_info_t *out_info, uint32_t *out_status);
int  win32srv_clipboard_close(wsr_clipboard_info_t *out_info, uint32_t *out_status);
int  win32srv_clipboard_empty(int ask, wsr_clipboard_info_t *out_info, uint32_t *out_status);
int  win32srv_clipboard_set_data(uint32_t format, uint32_t lcid, const void *data, uint32_t size,
                                 wsr_clipboard_info_t *out_info, uint32_t *out_status);
int  win32srv_clipboard_get_data(uint32_t format, uint32_t flags, uint32_t known, void *buffer, uint32_t capacity,
                                 wsr_clipboard_info_t *out_info, uint32_t *out_status);
int  win32srv_clipboard_get_formats(uint32_t format, uint32_t *formats, uint32_t capacity,
                                    wsr_clipboard_info_t *out_info, uint32_t *out_status);
int  win32srv_clipboard_enum_formats(uint32_t previous, wsr_clipboard_info_t *out_info, uint32_t *out_status);
int  win32srv_clipboard_release(uint32_t owner, wsr_clipboard_info_t *out_info, uint32_t *out_status);
int  win32srv_clipboard_get_info(wsr_clipboard_info_t *out_info, uint32_t *out_status);
int  win32srv_clipboard_set_viewer(uint32_t viewer, uint32_t previous, wsr_clipboard_info_t *out_info, uint32_t *out_status);
int  win32srv_clipboard_add_listener(uint32_t window, wsr_clipboard_info_t *out_info, uint32_t *out_status);
int  win32srv_clipboard_remove_listener(uint32_t window, wsr_clipboard_info_t *out_info, uint32_t *out_status);
int  win32srv_hotkey_register(uint32_t window, uint32_t id,
                              uint32_t flags, uint32_t vkey,
                              wsr_hotkey_info_t *out_info,
                              uint32_t *out_status);
int  win32srv_hotkey_find(uint32_t mods, uint32_t vkey, wsr_hotkey_info_t *out_info, uint32_t *out_status);
int  win32srv_hotkey_unregister(uint32_t window, uint32_t id,
                                wsr_hotkey_info_t *out_info,
                                uint32_t *out_status);
int  win32srv_rawinput_get_buffer(uint32_t header_size, uint32_t read_data,
                                  wsr_rawinput_info_t *out_info,
                                  uint32_t *out_status);
int  win32srv_rawinput_get_buffer_data(uint32_t header_size,
                                       uint32_t read_data,
                                       void *buffer,
                                       uint32_t capacity,
                                       wsr_rawinput_info_t *out_info,
                                       uint32_t *out_status);
int  win32srv_rawinput_update_devices(const wsr_rawinput_device_t *devices,
                                      uint32_t count,
                                      wsr_rawinput_info_t *out_info,
                                      uint32_t *out_status);
int  win32srv_hook_set(uint32_t handle, int32_t id, uint32_t pid,
                       uint32_t tid, int32_t event_min, int32_t event_max,
                       uint64_t proc, uint32_t flags, uint32_t unicode,
                       uint32_t owner_tid,
                       const void *module, uint32_t module_size,
                       wsr_hook_info_t *out_info, uint32_t *out_status);
int  win32srv_hook_remove(uint32_t handle, int32_t id, uint64_t proc,
                          wsr_hook_info_t *out_info,
                          uint32_t *out_status);
int  win32srv_hook_start_chain(int32_t id, int32_t event, uint32_t window,
                               int32_t object_id, int32_t child_id,
                               void *module, uint32_t module_capacity,
                               wsr_hook_info_t *out_info,
                               uint32_t *out_status);
int  win32srv_hook_get_info(uint32_t handle, uint32_t get_next,
                            int32_t event, uint32_t window,
                            int32_t object_id, int32_t child_id,
                            void *module, uint32_t module_capacity,
                            wsr_hook_info_t *out_info,
                            uint32_t *out_status);
int  win32srv_hook_finish_chain(int32_t id, uint32_t *out_status);
uint32_t win32srv_hook_generation(void);   /* 0 until the first reply arrived */
uint32_t win32srv_tree_generation(void);   /* window-tree generation, same rules */
int  win32srv_window_meta_set_noreply(uint32_t window, uint32_t parent, uint32_t owner,
                                      uint32_t owner_tid, uint32_t mask);
int  win32srv_window_info_set_noreply(const wsr_window_info_t *info, uint32_t mask);
int  win32srv_keyboard_repeat(int32_t enable, int32_t delay, int32_t period,
                              wsr_keyboard_repeat_info_t *out_info,
                              uint32_t *out_status);
int  win32srv_cursor_record(int32_t x, int32_t y, uint32_t time,
                            uint64_t info, wsr_cursor_info_t *out_info,
                            uint32_t *out_status);
int  win32srv_cursor_set(uint32_t flags, uint32_t handle, int32_t show_count,
                         int32_t x, int32_t y,
                         const wsr_rect_t *clip,
                         wsr_cursor_info_t *out_info,
                         uint32_t *out_status);
int  win32srv_cursor_get_history(wsr_cursor_pos_t *history,
                                 uint32_t capacity_bytes,
                                 wsr_cursor_info_t *out_info,
                                 uint32_t *out_status);
int  win32srv_key_state_get(uint32_t async, int32_t key,
                            uint32_t input_lock, uint8_t *state,
                            uint32_t state_capacity,
                            wsr_key_state_info_t *out_info,
                            uint32_t *out_status);
int  win32srv_key_state_set(uint32_t async, uint32_t input_lock,
                            const uint8_t *state, uint32_t state_size,
                            wsr_key_state_info_t *out_info,
                            uint32_t *out_status);
int  win32srv_key_state_apply_message(uint32_t target, uint32_t input_lock,
                                      uint32_t msg, uint64_t wparam,
                                      uint8_t *state, uint32_t state_capacity,
                                      wsr_key_state_info_t *out_info,
                                      uint32_t *out_status);
int  win32srv_user_atom_add(const void *name, uint32_t name_size,
                            wsr_user_atom_info_t *out_info,
                            uint32_t *out_status);
int  win32srv_user_atom_get_name(uint32_t atom, void *name,
                                 uint32_t name_capacity,
                                 wsr_user_atom_info_t *out_info,
                                 uint32_t *out_status);
int  win32srv_class_create(uint32_t local, uint32_t atom, uint32_t style,
                           uint64_t instance, uint64_t client_ptr,
                           uint64_t hbr_background, uint64_t hcursor,
                           uint64_t hicon, uint64_t hicon_sm,
                           int32_t cls_extra, int32_t win_extra,
                           uint32_t name_offset, const void *name,
                           uint32_t name_size,
                           wsr_class_info_t *out_info,
                           uint32_t *out_status);
int  win32srv_class_destroy(uint32_t atom, uint64_t instance,
                            const void *name, uint32_t name_size,
                            wsr_class_info_t *out_info,
                            uint32_t *out_status);
int  win32srv_class_query(uint32_t atom, uint64_t instance,
                          const void *name, uint32_t name_size,
                          void *out_name, uint32_t name_capacity,
                          wsr_class_info_t *out_info,
                          uint32_t *out_status);
int  win32srv_class_info_get(uint32_t window, int32_t offset,
                             uint32_t size, uint64_t *value_out,
                             uint32_t *out_status);
int  win32srv_class_info_set(uint32_t window, int32_t offset,
                             uint32_t size, uint64_t new_value,
                             uint64_t *old_value_out,
                             uint32_t *out_status);
/* Set a class default (icon/cursor/brush/...) by atom for a class owned by
 * the calling process; used right after registration when no window exists. */
int  win32srv_class_defaults_set(uint32_t atom, int32_t offset, uint32_t size,
                                 uint64_t new_value, uint32_t *out_status);
/* Server status of the most recent queue peek reply on this client. */
uint32_t win32srv_queue_peek_last_status(void);
int  win32srv_window_property_set(uint32_t window, uint32_t atom,
                                  uint64_t data, const void *name,
                                  uint32_t name_size,
                                  wsr_window_property_info_t *out_info,
                                  uint32_t *out_status);
int  win32srv_window_property_get(uint32_t window, uint32_t atom,
                                  const void *name, uint32_t name_size,
                                  wsr_window_property_info_t *out_info,
                                  uint32_t *out_status);
int  win32srv_window_property_remove(uint32_t window, uint32_t atom,
                                     const void *name, uint32_t name_size,
                                     wsr_window_property_info_t *out_info,
                                     uint32_t *out_status);
int  win32srv_window_property_list(uint32_t window,
                                   wsr_property_data_t *props,
                                   uint32_t prop_capacity,
                                   wsr_window_property_info_t *out_info,
                                   uint32_t *out_status);
int  win32srv_window_property_clear(uint32_t window,
                                    wsr_window_property_info_t *out_info,
                                    uint32_t *out_status);
int  win32srv_window_text_set(uint32_t window, const void *text,
                              uint32_t text_size,
                              wsr_window_text_info_t *out_info,
                              uint32_t *out_status);
int  win32srv_window_text_get(uint32_t window, void *text,
                              uint32_t text_capacity,
                              wsr_window_text_info_t *out_info,
                              uint32_t *out_status);
int  win32srv_window_text_clear(uint32_t window,
                                wsr_window_text_info_t *out_info,
                                uint32_t *out_status);
int  win32srv_window_layered_set(uint32_t window, uint32_t color_key,
                                 uint32_t alpha, uint32_t flags,
                                 wsr_window_layered_info_t *out_info,
                                 uint32_t *out_status);
int  win32srv_window_layered_get(uint32_t window,
                                 wsr_window_layered_info_t *out_info,
                                 uint32_t *out_status);
int  win32srv_window_layered_clear(uint32_t window,
                                   wsr_window_layered_info_t *out_info,
                                   uint32_t *out_status);
/* redraw: what comes out from under the window, and what is new of it, is to be painted */
int  win32srv_window_region_set(uint32_t window, int redraw, const wsr_rect_t *rects,
                                uint32_t rect_count,
                                wsr_window_region_info_t *out_info,
                                uint32_t *out_status);
int  win32srv_window_region_get(uint32_t window, wsr_rect_t *rects,
                                uint32_t rect_capacity,
                                wsr_window_region_info_t *out_info,
                                uint32_t *out_status);
int  win32srv_window_region_clear(uint32_t window,
                                  wsr_window_region_info_t *out_info,
                                  uint32_t *out_status);
int  win32srv_window_create(const wsr_window_meta_info_t *meta,
                            const wsr_window_info_t *info,
                            uint32_t info_mask,
                            const wsr_window_rects_info_t *rects,
                            const wsr_window_paint_info_t *paint,
                            uint32_t previous,
                            const wsr_session_info_t *session_entry,
                            uint32_t session_type,
                            uint32_t session_tid,
                            uint32_t session_pid,
                            uint32_t create_flags,
                            uint32_t dpi_context,
                            uint64_t class_offset,
                            uint64_t class_id,
                            wsr_window_meta_info_t *out_meta,
                            wsr_window_info_t *out_info,
                            wsr_window_rects_info_t *out_rects,
                            wsr_window_zorder_info_t *out_zorder,
                            wsr_window_zorder_entry_t *entries,
                            uint32_t entry_capacity,
                            wsr_window_paint_info_t *out_paint,
                            wsr_session_info_t *out_session,
                            uint32_t *out_status);
int  win32srv_window_meta_set(uint32_t window, uint32_t parent,
                              uint32_t owner, uint32_t owner_tid,
                              uint32_t mask,
                              wsr_window_meta_info_t *out_info,
                              uint32_t *out_status);
int  win32srv_window_meta_get(uint32_t window,
                              wsr_window_meta_info_t *out_info,
                              uint32_t *out_status);
int  win32srv_window_meta_clear(uint32_t window,
                                wsr_window_meta_info_t *out_info,
                                uint32_t *out_status);
int  win32srv_window_info_set(const wsr_window_info_t *info, uint32_t mask,
                              wsr_window_info_t *out_info,
                              uint32_t *out_status);
int  win32srv_window_style_bits_set(uint32_t window, uint32_t set_bits,
                                    uint32_t clear_bits,
                                    wsr_window_info_t *out_info,
                                    uint32_t *out_status);
int  win32srv_window_info_get(uint32_t window,
                              wsr_window_info_t *out_info,
                              uint32_t *out_status);
int  win32srv_window_extra_get(uint32_t window, int32_t offset,
                               uint32_t size, uint64_t *value_out,
                               uint32_t *out_status);
int  win32srv_window_extra_set(uint32_t window, int32_t offset,
                               uint32_t size, uint64_t new_value,
                               uint64_t *old_value_out,
                               uint32_t *out_status);
int  win32srv_window_rects_set_noreply(const wsr_window_rects_info_t *info);
int  win32srv_window_rects_set(const wsr_window_rects_info_t *info,
                               wsr_window_rects_info_t *out_info,
                               uint32_t *out_status);
int  win32srv_window_rects_get(uint32_t window,
                               wsr_window_rects_info_t *out_info,
                               uint32_t *out_status);
int  win32srv_window_rects_clear(uint32_t window,
                                 wsr_window_rects_info_t *out_info,
                                 uint32_t *out_status);
int  win32srv_window_rects_offset_descendants_noreply(uint32_t parent, int32_t dx, int32_t dy);
int  win32srv_window_rects_offset_descendants(uint32_t parent,
                                              int32_t dx, int32_t dy,
                                              uint32_t *out_status);
int  win32srv_window_pos_set(uint32_t window, uint32_t previous,
                             uint32_t swp_flags, uint32_t paint_flags,
                             uint32_t desktop,
                             const wsr_window_rects_info_t *rects,
                             wsr_window_info_t *out_info,
                             wsr_window_rects_info_t *out_rects,
                             wsr_window_zorder_info_t *out_zorder,
                             wsr_window_zorder_entry_t *entries,
                             uint32_t entry_capacity,
                             wsr_window_paint_info_t *out_paint,
                             uint32_t *out_status);
int  win32srv_window_placement_set(const wsr_window_placement_info_t *info,
                                   wsr_window_placement_info_t *out_info,
                                   uint32_t *out_status);
int  win32srv_window_placement_get(uint32_t window,
                                   wsr_window_placement_info_t *out_info,
                                   uint32_t *out_status);
int  win32srv_window_scroll_set(const wsr_window_scroll_info_t *info,
                                wsr_window_scroll_info_t *out_info,
                                uint32_t *out_status);
int  win32srv_window_scroll_get(uint32_t window, int32_t bar,
                                wsr_window_scroll_info_t *out_info,
                                uint32_t *out_status);
int  win32srv_window_is_hung(uint32_t window, uint32_t *out_is_hung,
                             uint32_t *out_status);
int  win32srv_window_zorder_set(uint32_t window, uint32_t parent,
                                uint32_t previous,
                                wsr_window_zorder_info_t *out_info,
                                wsr_window_zorder_entry_t *entries,
                                uint32_t entry_capacity,
                                uint32_t *out_status);
int  win32srv_window_zorder_get(uint32_t parent,
                                wsr_window_zorder_info_t *out_info,
                                wsr_window_zorder_entry_t *entries,
                                uint32_t entry_capacity,
                                uint32_t *out_status);
int  win32srv_window_zorder_update(uint32_t window,
                                   const wsr_rect_t *rect,
                                   wsr_window_zorder_info_t *out_info,
                                   wsr_window_zorder_entry_t *entries,
                                   uint32_t entry_capacity,
                                   uint32_t *out_status);
int  win32srv_window_paint_set(const wsr_window_paint_info_t *info,
                               wsr_window_paint_info_t *out_info,
                               uint32_t *out_status);
int  win32srv_window_paint_set_rects(const wsr_window_paint_info_t *info,
                                     const wsr_rect_t *rects,
                                     uint32_t rect_count,
                                     wsr_window_paint_info_t *out_info,
                                     uint32_t *out_status);
int  win32srv_window_paint_get(uint32_t window,
                               wsr_window_paint_info_t *out_info,
                               uint32_t *out_status);
int  win32srv_window_paint_get_rects(uint32_t window,
                                     wsr_rect_t *rects,
                                     uint32_t rect_capacity,
                                     wsr_window_paint_info_t *out_info,
                                     uint32_t *out_status);
int  win32srv_window_paint_clear(uint32_t window,
                                 wsr_window_paint_info_t *out_info,
                                 uint32_t *out_status);
int  win32srv_window_paint_query(uint32_t owner_tid,
                                 uint32_t window,
                                 wsr_window_paint_info_t *out_info,
                                 uint32_t *out_status);
int  win32srv_window_paint_query_tid(uint32_t owner_tid,
                                     wsr_window_paint_info_t *out_info,
                                     uint32_t *out_status);
int  win32srv_window_paint_query_owner_tids(uint32_t *owner_tids,
                                            uint32_t capacity,
                                            wsr_window_paint_info_t *out_info,
                                            uint32_t *out_status);
int  win32srv_window_paint_tell(uint32_t op, const wsr_window_paint_info_t *info, const wsr_rect_t *rects, uint32_t rect_count);
int  win32srv_window_redraw_below(uint32_t window, uint32_t rdw_flags, uint32_t *owner_tids, uint32_t capacity,
                                  wsr_window_paint_info_t *out_info, uint32_t *out_status);
int  win32srv_window_parent_paint_set(uint32_t window,
                                      uint32_t ncpaint,
                                      uint32_t *owner_tids,
                                      uint32_t capacity,
                                      wsr_window_paint_info_t *out_info,
                                      uint32_t *out_status);
int  win32srv_window_children_from_point(uint32_t parent, uint32_t desktop,
                                         int32_t x, int32_t y,
                                         uint32_t *children,
                                         uint32_t capacity,
                                         wsr_window_children_info_t *out_info,
                                         uint32_t *out_status);
int  win32srv_window_class_windows(uint32_t parent, uint32_t child,
                                   uint32_t atom, uint32_t *windows,
                                   uint32_t capacity,
                                   wsr_window_children_info_t *out_info,
                                   uint32_t *out_status);
int  win32srv_window_list(uint32_t parent, uint32_t window,
                          uint32_t flags, uint32_t owner_tid,
                          uint32_t *windows,
                          uint32_t capacity,
                          wsr_window_children_info_t *out_info,
                          uint32_t *out_status);
int  win32srv_window_tree_get(uint32_t window,
                              wsr_window_tree_info_t *out_info,
                              uint32_t *out_status);
int  win32srv_window_parents_get(uint32_t window,
                                 uint32_t *parents,
                                 uint32_t capacity,
                                 wsr_window_parents_info_t *out_info,
                                 uint32_t *out_status);
int  win32srv_window_offset_get(uint32_t from,
                                uint32_t to,
                                wsr_window_offset_info_t *out_info,
                                uint32_t *out_status);
int  win32srv_window_show_owned_popups(uint32_t owner, uint32_t show,
                                       uint32_t *out_matched,
                                       uint32_t *out_paint_owner_tid,
                                       uint32_t *out_status);
int  win32srv_window_update_region(uint32_t window,
                                   uint32_t from_child,
                                   uint32_t flags,
                                   wsr_rect_t *rects,
                                   uint32_t rect_capacity,
                                   wsr_window_update_region_info_t *out_info,
                                   uint32_t *out_status);
/* rect_start: the first rectangle to copy (a region of more rectangles than one reply holds
 * is fetched in pieces; status BUFFER_OVERFLOW while more follow) */
int  win32srv_window_visible_region(uint32_t window,
                                    uint32_t flags,
                                    uint32_t rect_start,
                                    wsr_rect_t *rects,
                                    uint32_t rect_capacity,
                                    wsr_window_visible_region_info_t *out_info,
                                    uint32_t *out_status);
int  win32srv_window_destroy(uint32_t window, uint32_t flags,
                             uint32_t *out_removed, uint32_t *out_status);
int  win32srv_window_destroy_thread(uint32_t owner_tid, uint32_t flags,
                                    uint32_t skip1, uint32_t skip2,
                                    uint32_t *out_removed,
                                    uint32_t *out_status);
int win32srv_winobj_create_secure(uint32_t op, uint32_t station, const void *name, uint32_t name_size,
                                 uint32_t flags, uint32_t access, const void *sd, uint32_t sd_size,
                                 wsr_winobj_info_t *out_info, uint32_t *out_status);
int  win32srv_winstation_create(const void *name, uint32_t name_size,
                                uint32_t flags,
                                uint32_t access_mask,
                                wsr_winobj_info_t *out_info,
                                uint32_t *out_status);
int  win32srv_winstation_open(const void *name, uint32_t name_size,
                              uint32_t access_mask,
                              wsr_winobj_info_t *out_info,
                              uint32_t *out_status);
int  win32srv_winstation_validate(uint32_t handle,
                                  wsr_winobj_info_t *out_info,
                                  uint32_t *out_status);
int  win32srv_winstation_monitors_set(uint32_t increment,
                                      const wsr_monitor_info_t *monitors,
                                      uint32_t count,
                                      wsr_winstation_monitors_info_t *out_info,
                                      uint32_t *out_status);
int  win32srv_desktop_create(uint32_t winstation, const void *name,
                             uint32_t name_size, uint32_t flags,
                             uint32_t access_mask,
                             wsr_winobj_info_t *out_info,
                             uint32_t *out_status);
int  win32srv_desktop_open(uint32_t winstation, const void *name,
                           uint32_t name_size, uint32_t flags,
                           uint32_t access_mask,
                           wsr_winobj_info_t *out_info,
                           uint32_t *out_status);
int  win32srv_desktop_validate(uint32_t handle,
                               wsr_winobj_info_t *out_info,
                               uint32_t *out_status);
int  win32srv_winobj_enum(uint32_t handle, void *buffer,
                          uint32_t buffer_capacity,
                          wsr_winobj_info_t *out_info,
                          uint32_t *out_status);
int  win32srv_winobj_set_info(uint32_t handle, uint32_t flags,
                              uint32_t obj_flags, void *name,
                              uint32_t name_capacity,
                              wsr_winobj_info_t *out_info,
                              uint32_t *out_status);
int  win32srv_winobj_security_get(uint32_t handle, uint32_t security_info,
                                  void *buffer, uint32_t buffer_capacity,
                                  uint32_t *needed_out,
                                  uint32_t *copied_out,
                                  uint32_t *out_status);
int  win32srv_winobj_security_set(uint32_t handle, uint32_t security_info,
                                  const void *security_descriptor,
                                  uint32_t security_size,
                                  uint32_t *out_status);
int  win32srv_winobj_dup(uint32_t handle, uint32_t target_pid, uint32_t *out_handle, uint32_t *out_status);
int  win32srv_winobj_close(uint32_t handle,
                           wsr_winobj_info_t *out_info,
                           uint32_t *out_status);
int  win32srv_winobj_context_get(uint32_t context_type, uint32_t thread_id,
                                 wsr_winobj_info_t *out_info,
                                 uint32_t *out_status);
int  win32srv_winobj_context_set(uint32_t context_type, uint32_t thread_id,
                                 uint32_t handle,
                                 wsr_winobj_info_t *out_info,
                                 uint32_t *out_status);
int  win32srv_special_windows_get(wsr_special_windows_info_t *out_info,
                                  uint32_t *out_status);
int  win32srv_special_windows_set(uint32_t flags, uint32_t shell_window,
                                  uint32_t shell_listview,
                                  uint32_t progman_window,
                                  uint32_t taskman_window,
                                  wsr_special_windows_info_t *out_info,
                                  uint32_t *out_status);
int  win32srv_special_windows_clear(uint32_t window,
                                    wsr_special_windows_info_t *out_info,
                                    uint32_t *out_status);

#define WSR_WAIT_TIMEOUT_RC   (-1)
#define WSR_WAIT_FAILED_RC    (-2)

int  win32srv_wait(int count, const uint32_t *handles,
                   int wait_all, int32_t timeout_ms);
int  win32srv_get_reply_wait_handle(void);
int  win32srv_wait_async_begin(int count, const uint32_t *handles,
                               int wait_all, int32_t timeout_ms,
                               uint32_t *out_req_id);
int  win32srv_wait_async_poll(uint32_t req_id, int *out_status);
void win32srv_wait_async_cancel(uint32_t req_id);

int  win32srv_queue_get_event(uint32_t tid, uint32_t initial_signaled,
                              HANDLE *out_handle);
int  win32srv_queue_update(uint32_t tid, uint32_t wake_bits,
                           uint32_t changed_bits, uint32_t wake_mask,
                           uint32_t changed_mask, uint32_t event_action,
                           uint32_t changed_clear_bits);
int  win32srv_queue_status(uint32_t tid, uint32_t clear_changed, wsr_queue_look_t *look);
int  win32srv_queue_look(wsr_queue_look_t *look, uint32_t *asked);
const uint32_t *win32srv_queue_asked(void);
int  win32srv_queue_fetch(uint32_t tid, uint32_t msg_id, uint32_t win, uint32_t first, uint32_t last, uint32_t filter_bits, int remove,
                          uint32_t skip_hw_id, uint32_t clear_changed, wsr_queue_message_info_t *out_msg, void *payload, uint32_t payload_capacity);
int  win32srv_queue_query_message_bits(uint32_t tid, uint32_t *out_bits,
                                       uint32_t *out_changed_bits);
int  win32srv_queue_query_message_bits_ex(uint32_t tid, uint32_t *out_bits,
                                          uint32_t *out_changed_bits,
                                          uint32_t *out_winevent_bits);
int  win32srv_queue_alloc_message_id(uint32_t *out_msg_id);
int  win32srv_queue_alloc_hardware_id(uint32_t *out_hw_id);
int  win32srv_queue_post_message(uint32_t tid, uint32_t win, uint32_t msg,
                                 uint64_t wparam, uint64_t lparam,
                                 uint32_t type, uint32_t time, uint32_t bits,
                                 uint32_t *out_msg_id);
int  win32srv_queue_post_message_async(uint32_t tid, uint32_t msg_id,
                                       uint32_t win, uint32_t msg,
                                       uint64_t wparam, uint64_t lparam,
                                       uint32_t type, uint32_t time,
                                       uint32_t bits);
int  win32srv_queue_post_message_info_async(uint32_t tid,       /* status: wait for the answer, 0 = do not */
                                            const wsr_queue_message_info_t *msg, uint32_t *status);
int  win32srv_queue_post_message_payload_async(uint32_t tid,
                                               const wsr_queue_message_info_t *msg,
                                               const void *payload,
                                               uint32_t payload_size);
int  win32srv_queue_post_message_payload_bulk_async(uint32_t tid,
                                                    const wsr_queue_message_info_t *msg,
                                                    const void *payload,
                                                    uint32_t payload_size);
int  win32srv_queue_remove_message(uint32_t tid, uint32_t msg_id);
int  win32srv_queue_remove_message_async(uint32_t tid, uint32_t msg_id);
int  win32srv_queue_discard_message_async(uint32_t tid, uint32_t msg_id);
int  win32srv_queue_remove_hardware_message(uint32_t tid, uint32_t hw_id);
int  win32srv_queue_clear_window(uint32_t tid, uint32_t win,
                                 uint32_t filter_bits,
                                 uint32_t *out_removed);
int  win32srv_send_result_set(uint32_t tid, uint32_t bits, uint64_t result);
int  win32srv_send_result_set_payload(uint32_t tid, uint32_t bits,
                                      uint64_t result, const void *payload,
                                      uint32_t payload_size);
int  win32srv_send_result_set_payload_bulk(uint32_t tid, uint32_t bits,
                                           uint64_t result,
                                           const void *payload,
                                           uint32_t payload_size);
int  win32srv_send_result_get(uint32_t tid, int remove, uint32_t *out_bits,
                              uint64_t *out_result);
int  win32srv_send_result_get_payload(uint32_t tid, int remove,
                                      uint32_t *out_bits,
                                      uint64_t *out_result,
                                      void *payload,
                                      uint32_t payload_capacity,
                                      uint32_t *out_payload_size,
                                      uint32_t *out_payload_copied);
int  win32srv_send_result_get_payload_chunk(uint32_t tid, int remove,
                                            uint32_t payload_offset,
                                            uint32_t *out_bits,
                                            uint64_t *out_result,
                                            void *payload,
                                            uint32_t payload_capacity,
                                            uint32_t *out_payload_size,
                                            uint32_t *out_payload_copied);
int  win32srv_answer(uint64_t result, const void *payload, uint32_t payload_size, int remove, int sure);
int  win32srv_queue_peek_message(uint32_t tid, uint32_t msg_id, uint32_t win,
                                 uint32_t first, uint32_t last,
                                 uint32_t filter_bits, int remove,
                                 uint32_t *out_msg_id);
int  win32srv_queue_peek_message_data(uint32_t tid, uint32_t msg_id,
                                      uint32_t win,
                                      uint32_t first, uint32_t last,
                                      uint32_t filter_bits, int remove,
                                      wsr_queue_message_info_t *out_msg);
int  win32srv_queue_peek_message_data_ex(uint32_t tid, uint32_t msg_id,
                                         uint32_t win,
                                         uint32_t first, uint32_t last,
                                         uint32_t filter_bits, int remove,
                                         uint32_t skip_hw_id,
                                         wsr_queue_message_info_t *out_msg);
int  win32srv_queue_peek_message_payload_ex(uint32_t tid, uint32_t msg_id,
                                            uint32_t win,
                                            uint32_t first, uint32_t last,
                                            uint32_t filter_bits, int remove,
                                            uint32_t skip_hw_id,
                                            wsr_queue_message_info_t *out_msg,
                                            void *payload,
                                            uint32_t payload_capacity);
int  win32srv_queue_message_get_payload(uint32_t tid, uint32_t msg_id,
                                        uint32_t offset, void *payload,
                                        uint32_t payload_capacity,
                                        uint32_t *out_payload_size,
                                        uint32_t *out_payload_copied);
int  win32srv_input_get_state(uint32_t tid, wsr_input_state_t *out_state);
int  win32srv_input_set_state(uint32_t mask, const wsr_input_state_t *state,
                              wsr_input_state_t *previous_state, uint32_t *status);
int  win32srv_input_show_in(uint32_t tid, uint32_t object);
int  win32srv_thread_input_attach(uint32_t tid_from, uint32_t tid_to,
                                  uint32_t attach,
                                  wsr_thread_input_info_t *out_info,
                                  uint32_t *out_status);
int  win32srv_mouse_dblclk_classify(uint32_t window, uint32_t msg,
                                    uint64_t wparam, uint32_t time,
                                    int32_t x, int32_t y, uint32_t flags,
                                    uint32_t *out_msg);
int  win32srv_mouse_message_transform(uint32_t window, uint32_t msg,
                                      uint64_t wparam, int32_t hittest,
                                      int32_t x, int32_t y, uint32_t flags,
                                      uint32_t *out_msg,
                                      uint64_t *out_wparam,
                                      uint64_t *out_lparam);
int  win32srv_mouse_activate_prepare(uint32_t window, uint32_t msg,
                                     int32_t hittest,
                                     wsr_mouse_activate_info_t *out_info);
int  win32srv_mouse_setcursor_prepare(uint32_t window, uint32_t msg,
                                      int32_t hittest,
                                      wsr_mouse_setcursor_info_t *out_info);
int  win32srv_timer_set(uint32_t tid, uint32_t win, uint32_t msg,
                        uint64_t id, uint32_t rate_ms, uint64_t callback,
                        uint32_t bits, uint64_t *out_id);
int  win32srv_timer_kill(uint32_t tid, uint32_t win, uint32_t msg,
                         uint64_t id);
int  win32srv_timer_clear_window(uint32_t tid, uint32_t win,
                                 uint32_t *out_removed);
int  win32srv_timer_query(uint32_t tid, uint32_t bits,
                          uint32_t *out_bits, uint32_t *out_next_timeout_ms);
int  win32srv_timer_peek(uint32_t tid, uint32_t win, uint32_t first,
                         uint32_t last, int remove, uint32_t clear_changed,
                         wsr_timer_info_t *out_timer,
                         uint32_t *out_status);
int  win32srv_session_open(wsr_session_info_t *out_info);
int  win32srv_session_alloc_handle(uint32_t type, uint32_t tid, uint32_t pid,
                                   wsr_session_info_t *out_info);
int  win32srv_session_alloc_handle_access(uint32_t type, uint32_t tid,
                                          uint32_t pid, uint32_t access_mask,
                                          wsr_session_info_t *out_info);
int  win32srv_session_alloc_handle_range(uint32_t type, uint32_t tid,
                                         uint32_t pid, uint32_t count,
                                         wsr_session_info_t *out_info);
int  win32srv_session_alloc_object(wsr_session_info_t *out_info);
int  win32srv_session_alloc_object_range(uint32_t count,
                                         wsr_session_info_t *out_info);
int  win32srv_session_set_entry(uint32_t index, uint32_t type,
                                uint32_t generation, uint32_t tid,
                                uint32_t pid, uint64_t offset, uint64_t id,
                                wsr_session_info_t *out_info);
int  win32srv_session_invalidate(uint32_t index, uint32_t generation);
int  win32srv_session_invalidate_typed(uint32_t index, uint32_t generation,
                                       uint32_t type);
int  win32srv_session_invalidate_typed_status(uint32_t index,
                                              uint32_t generation,
                                              uint32_t type,
                                              uint32_t *out_status);

#endif /* NTDLL_MYOS_WIN32SRV_H */
