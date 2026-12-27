/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#ifndef NTDLL_MYOS_WINESERVER_H
#define NTDLL_MYOS_WINESERVER_H

#ifndef __cdecl
#define __cdecl __attribute__((cdecl))
#endif

int __cdecl myos_wineserver_transport_connect(void);
void __cdecl myos_wineserver_transport_disconnect(void);
unsigned int __cdecl myos_wineserver_transport_call(void *req_ptr);
int __cdecl myos_wineserver_transport_send_fd(unsigned int server_tid, int fd);
unsigned int __cdecl myos_wineserver_transport_fd_to_handle(int fd, unsigned int access,
                                                            unsigned int attributes,
                                                            void **handle);
unsigned int __cdecl myos_wineserver_transport_handle_to_fd(void *handle, unsigned int access,
                                                            int *fd, unsigned int *options);
unsigned int __cdecl myos_wineserver_transport_open_mapping(const unsigned short *name,
                                                            unsigned int name_bytes,
                                                            unsigned int access,
                                                            void **handle,
                                                            int *fd,
                                                            unsigned long long *size);
int __cdecl myos_wineserver_transport_backend_enabled(void);
unsigned int __cdecl myos_wineserver_transport_wait(const unsigned int *handles,
                                                    unsigned int count,
                                                    int wait_all,
                                                    int alertable,
                                                    int timeout_ms,
                                                    int *out_signaled);

#endif
