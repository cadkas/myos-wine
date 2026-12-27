/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#include "ntdll_myos_gfxsrv.h"
#include "gfxsrv_proto.h"

static int gfxsrv_send_no_reply(gfxsrv_request_t *req)
{
    int qid;

    if (!req)
        return -1;
    qid = myos_msgq_open(GFXSRV_SERVER_QNAME);
    if (qid < 0)
        return -1;

    if (!req->client_pid)
        req->client_pid = (uint32_t)myos_get_pid();
    if (!req->owner_pid)
        req->owner_pid = (uint32_t)myos_get_pid();

    if (myos_msgq_try_send(qid, GFXSRV_MSG_REQUEST, req, sizeof(*req)) < 0) {
        myos_msgq_close(qid);
        return -1;
    }
    myos_msgq_close(qid);
    return 0;
}

int ntdll_gfxsrv_d3dkmt_shared_handle_in_range(HANDLE handle)
{
    uintptr_t value = (uintptr_t)handle;

    return (value > GFXSRV_D3DKMT_SHARED_HANDLE_BASE &&
            value < GFXSRV_D3DKMT_SHARED_HANDLE_LIMIT) ||
           (value > 0x25000u && value < 0x26000u);   /* an old GFXSRV.EXE's numbers (A4 step 1 only) */
}

NTSTATUS ntdll_gfxsrv_d3dkmt_release_handle(HANDLE handle)
{
    gfxsrv_request_t req;

    memset(&req, 0, sizeof(req));
    req.op = GFXSRV_OP_D3DKMT_OBJECT_RELEASE;
    req.u.object_release.handle = (uint32_t)(uintptr_t)handle;
    return (gfxsrv_send_no_reply(&req) == 0) ? STATUS_SUCCESS
                                             : STATUS_INVALID_HANDLE;
}

void ntdll_gfxsrv_process_exit(uint32_t pid)
{
    gfxsrv_request_t req;

    if (!pid)
        return;
    memset(&req, 0, sizeof(req));
    req.op = GFXSRV_OP_PROCESS_EXIT;
    req.u.process_exit.pid = pid;
    (void)gfxsrv_send_no_reply(&req);
}
