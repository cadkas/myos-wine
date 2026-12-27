/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#ifndef NTDLL_MYOS_DEBUG_H
#define NTDLL_MYOS_DEBUG_H

#include "ntdll_myos_helpers.h"

typedef struct ntdll_myos_debug_thread_info
{
    int tid;
    void *start_address;
    uint64_t create_time_100ns;
} ntdll_myos_debug_thread_info_t;

int ntdll_debug_handle_in_range(HANDLE handle);
int ntdll_debug_is_handle(HANDLE handle);
int ntdll_debug_process_has_debug_port(int pid);
NTSTATUS ntdll_debug_close_handle(HANDLE handle);
NTSTATUS ntdll_debug_duplicate_handle(HANDLE source, HANDLE *dest);
int ntdll_debug_get_handle_inherit(HANDLE handle, int *inherit_out);
NTSTATUS ntdll_debug_set_handle_inherit(HANDLE handle, int inherit);
int ntdll_debug_get_nt_name(HANDLE handle, WCHAR *buffer, ULONG buffer_chars);
ULONG ntdll_debug_get_handle_count(HANDLE handle);
ACCESS_MASK ntdll_debug_get_granted_access(HANDLE handle);
NTSTATUS ntdll_debug_make_temporary(HANDLE handle);
NTSTATUS ntdll_debug_query_process_object(int pid, HANDLE *handle_out);
NTSTATUS ntdll_debug_issue_remote_breakin(HANDLE debug_handle, HANDLE process_handle);
NTSTATUS ntdll_debug_attach_process(HANDLE debug_handle, int pid, int tid);
NTSTATUS ntdll_debug_inherit_child_process(int parent_pid, int child_pid, int child_tid);
int ntdll_myos_collect_debug_threads(int pid, ntdll_myos_debug_thread_info_t *infos, int max_infos);
void ntdll_myos_set_thread_suspend_count(int tid, ULONG suspend_count);
ULONG ntdll_myos_get_thread_suspend_count(int tid);
void ntdll_debug_resume_delayed_thread_events(int tid);
NTSTATUS ntdll_debug_wait_for_exception(int pid, int tid, NTSTATUS code, ULONG flags,
                                        void *record, void *address, ULONG parameter_count,
                                        const uintptr_t *parameters, ULONG first_chance);
NTSTATUS ntdll_debug_notify_thread_create(int pid, int tid, HANDLE thread_handle, void *start_address);
NTSTATUS ntdll_debug_notify_thread_exit(int pid, int tid, NTSTATUS exit_status);
NTSTATUS ntdll_debug_notify_exception(int pid, int tid, NTSTATUS code, ULONG flags,
                                      void *record, void *address, ULONG parameter_count,
                                      const uintptr_t *parameters, ULONG first_chance);
NTSTATUS ntdll_debug_notify_load_dll(int pid, int tid, HANDLE file_handle, void *base_address,
                                     ULONG debug_info_offset, ULONG debug_info_size, void *name_pointer);
NTSTATUS ntdll_debug_notify_unload_dll(int pid, int tid, void *base_address);

#endif
