/*
 * Copyright 2022 Nikolay Sivov for CodeWeavers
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

#include <stdarg.h>
#include <assert.h>

#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "winstring.h"
#include "wine/debug.h"
#include "objbase.h"

#include "initguid.h"
#include "activation.h"
#include "weakreference.h"

#define WIDL_using_Windows_Foundation
#define WIDL_using_Windows_Foundation_Collections
#include "windows.foundation.h"
#define WIDL_using_Windows_System_Threading
#include "windows.system.threading.h"

WINE_DEFAULT_DEBUG_CHANNEL(threadpool);

struct threadpool_factory
{
    IActivationFactory IActivationFactory_iface;
    IThreadPoolStatics IThreadPoolStatics_iface;
    LONG refcount;
};

/* MyOS (0337): the references of an action are counted here, so that a weak one can still ask when it is gone */
struct weak_reference
{
    IWeakReference IWeakReference_iface;
    IAsyncAction *object;                   /* there as long as strong is not 0 */
    LONG strong;
    LONG refcount;                          /* of this block; one of them is the action's */
};

struct async_action
{
    IAsyncAction IAsyncAction_iface;
    IAsyncInfo IAsyncInfo_iface;
    IWeakReferenceSource IWeakReferenceSource_iface;
    struct weak_reference *weak;
    IUnknown *marshal;
    UINT32 id;

    SRWLOCK lock;                           /* for the following */
    AsyncStatus status;
    HRESULT error;
    BOOL begun, over, closed, assigned;     /* over: the work has returned, or will never be called */
    IAsyncActionCompletedHandler *handler;  /* until it is told */
};

static const AsyncStatus AsyncStatus_Closed = 4;    /* what Windows gives together with the error */

static inline struct threadpool_factory *impl_from_IActivationFactory(IActivationFactory *iface)
{
    return CONTAINING_RECORD(iface, struct threadpool_factory, IActivationFactory_iface);
}

static inline struct threadpool_factory *impl_from_IThreadPoolStatics(IThreadPoolStatics *iface)
{
    return CONTAINING_RECORD(iface, struct threadpool_factory, IThreadPoolStatics_iface);
}

static inline struct async_action *impl_from_IAsyncAction(IAsyncAction *iface)
{
    return CONTAINING_RECORD(iface, struct async_action, IAsyncAction_iface);
}

static inline struct async_action *impl_from_IAsyncInfo(IAsyncInfo *iface)
{
    return CONTAINING_RECORD(iface, struct async_action, IAsyncInfo_iface);
}

static inline struct async_action *impl_from_IWeakReferenceSource(IWeakReferenceSource *iface)
{
    return CONTAINING_RECORD(iface, struct async_action, IWeakReferenceSource_iface);
}

static inline struct weak_reference *impl_from_IWeakReference(IWeakReference *iface)
{
    return CONTAINING_RECORD(iface, struct weak_reference, IWeakReference_iface);
}

static HRESULT STDMETHODCALLTYPE weak_reference_QueryInterface(IWeakReference *iface, REFIID iid, void **out)
{
    if (IsEqualIID(iid, &IID_IWeakReference) || IsEqualIID(iid, &IID_IAgileObject) || IsEqualIID(iid, &IID_IUnknown))
    {
        IWeakReference_AddRef((*out = iface));
        return S_OK;
    }

    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE weak_reference_AddRef(IWeakReference *iface)
{
    return InterlockedIncrement(&impl_from_IWeakReference(iface)->refcount);
}

static ULONG STDMETHODCALLTYPE weak_reference_Release(IWeakReference *iface)
{
    struct weak_reference *weak = impl_from_IWeakReference(iface);
    ULONG refcount = InterlockedDecrement(&weak->refcount);

    if (!refcount) free(weak);
    return refcount;
}

static HRESULT STDMETHODCALLTYPE weak_reference_Resolve(IWeakReference *iface, REFIID iid, IInspectable **out)
{
    struct weak_reference *weak = impl_from_IWeakReference(iface);
    LONG count = ReadNoFence(&weak->strong), seen;
    HRESULT hr;

    TRACE("iface %p, iid %s, out %p.\n", iface, debugstr_guid(iid), out);

    *out = NULL;
    for (;;)
    {
        if (!count) return S_OK;
        if ((seen = InterlockedCompareExchange(&weak->strong, count + 1, count)) == count) break;
        count = seen;
    }

    hr = IAsyncAction_QueryInterface(weak->object, iid, (void **)out);
    IAsyncAction_Release(weak->object);
    return hr;
}

static const IWeakReferenceVtbl weak_reference_vtbl =
{
    weak_reference_QueryInterface,
    weak_reference_AddRef,
    weak_reference_Release,
    weak_reference_Resolve,
};

static HRESULT STDMETHODCALLTYPE async_action_QueryInterface(IAsyncAction *iface, REFIID iid, void **out)
{
    struct async_action *action = impl_from_IAsyncAction(iface);

    TRACE("iface %p, iid %s, out %p.\n", iface, debugstr_guid(iid), out);

    if (IsEqualIID(iid, &IID_IAsyncAction)
            || IsEqualIID(iid, &IID_IInspectable)
            || IsEqualIID(iid, &IID_IAgileObject)
            || IsEqualIID(iid, &IID_IUnknown))
    {
        *out = iface;
    }
    else if (IsEqualIID(iid, &IID_IAsyncInfo))
    {
        *out = &action->IAsyncInfo_iface;
    }
    else if (IsEqualIID(iid, &IID_IWeakReferenceSource))
    {
        *out = &action->IWeakReferenceSource_iface;
    }
    else if (IsEqualIID(iid, &IID_IMarshal))
    {
        IUnknown *marshal = NULL;
        HRESULT hr;

        if (!action->marshal)
        {
            if (FAILED(hr = CoCreateFreeThreadedMarshaler((IUnknown *)iface, &marshal)))
            {
                *out = NULL;
                return hr;
            }
            if (InterlockedCompareExchangePointer((void **)&action->marshal, marshal, NULL))
                IUnknown_Release(marshal);
        }
        return IUnknown_QueryInterface(action->marshal, iid, out);
    }
    else
    {
        *out = NULL;
        WARN("Unsupported interface %s.\n", debugstr_guid(iid));
        return E_NOINTERFACE;
    }

    IUnknown_AddRef((IUnknown *)*out);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE async_action_AddRef(IAsyncAction *iface)
{
    struct async_action *action = impl_from_IAsyncAction(iface);
    ULONG refcount = InterlockedIncrement(&action->weak->strong);

    TRACE("iface %p, refcount %lu.\n", iface, refcount);

    return refcount;
}

static ULONG STDMETHODCALLTYPE async_action_Release(IAsyncAction *iface)
{
    struct async_action *action = impl_from_IAsyncAction(iface);
    ULONG refcount = InterlockedDecrement(&action->weak->strong);

    TRACE("iface %p, refcount %lu.\n", iface, refcount);

    if (!refcount)
    {
        if (action->handler) IAsyncActionCompletedHandler_Release(action->handler);
        if (action->marshal) IUnknown_Release(action->marshal);
        IWeakReference_Release(&action->weak->IWeakReference_iface);
        free(action);
    }

    return refcount;
}

/* The end is told once, by whoever finds the work over and somebody waiting for it. */
static void async_action_tell(struct async_action *action)
{
    IAsyncActionCompletedHandler *handler = NULL;
    AsyncStatus status;

    AcquireSRWLockExclusive(&action->lock);
    if (action->over)
    {
        handler = action->handler;
        action->handler = NULL;
    }
    status = action->closed ? AsyncStatus_Closed : action->status;
    ReleaseSRWLockExclusive(&action->lock);

    if (!handler) return;
    IAsyncActionCompletedHandler_Invoke(handler, &action->IAsyncAction_iface, status);
    IAsyncActionCompletedHandler_Release(handler);
}

/* FALSE: broken off before it began, the work is not called any more */
static BOOL async_action_begin(struct async_action *action)
{
    BOOL ret;

    AcquireSRWLockExclusive(&action->lock);
    if ((ret = !action->over)) action->begun = TRUE;
    ReleaseSRWLockExclusive(&action->lock);
    return ret;
}

static void async_action_end(struct async_action *action, HRESULT hr)
{
    AcquireSRWLockExclusive(&action->lock);
    if (action->status == Started)
    {
        action->status = FAILED(hr) ? Error : Completed;
        action->error = FAILED(hr) ? hr : S_OK;
    }
    action->over = TRUE;
    ReleaseSRWLockExclusive(&action->lock);

    async_action_tell(action);
}

static HRESULT STDMETHODCALLTYPE async_action_GetIids(
        IAsyncAction *iface, ULONG *iid_count, IID **iids)
{
    TRACE("iface %p, iid_count %p, iids %p.\n", iface, iid_count, iids);

    *iid_count = 0;
    if (!(*iids = CoTaskMemAlloc(3 * sizeof(**iids)))) return E_OUTOFMEMORY;
    (*iids)[0] = IID_IAsyncAction;
    (*iids)[1] = IID_IWeakReferenceSource;
    (*iids)[2] = IID_IAsyncInfo;
    *iid_count = 3;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE async_action_GetRuntimeClassName(
        IAsyncAction *iface, HSTRING *class_name)
{
    static const WCHAR nameW[] = L"Windows.Foundation.IAsyncAction";

    TRACE("iface %p, class_name %p.\n", iface, class_name);

    return WindowsCreateString(nameW, ARRAY_SIZE(nameW) - 1, class_name);
}

static HRESULT STDMETHODCALLTYPE async_action_GetTrustLevel(
        IAsyncAction *iface, TrustLevel *trust_level)
{
    TRACE("iface %p, trust_level %p.\n", iface, trust_level);

    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE async_action_put_Completed(IAsyncAction *iface, IAsyncActionCompletedHandler *handler)
{
    struct async_action *action = impl_from_IAsyncAction(iface);
    HRESULT hr = S_OK;

    TRACE("iface %p, handler %p.\n", iface, handler);

    if (!handler) return E_POINTER;

    AcquireSRWLockExclusive(&action->lock);
    if (action->closed) hr = E_ILLEGAL_METHOD_CALL;
    else if (action->assigned) hr = E_ILLEGAL_DELEGATE_ASSIGNMENT;
    else
    {
        action->assigned = TRUE;
        IAsyncActionCompletedHandler_AddRef((action->handler = handler));
    }
    ReleaseSRWLockExclusive(&action->lock);

    if (SUCCEEDED(hr)) async_action_tell(action);
    return hr;
}

static HRESULT STDMETHODCALLTYPE async_action_get_Completed(IAsyncAction *iface, IAsyncActionCompletedHandler **handler)
{
    struct async_action *action = impl_from_IAsyncAction(iface);
    HRESULT hr;

    TRACE("iface %p, handler %p.\n", iface, handler);

    AcquireSRWLockShared(&action->lock);
    hr = action->closed ? E_ILLEGAL_METHOD_CALL : S_OK;
    if ((*handler = action->closed ? NULL : action->handler)) IAsyncActionCompletedHandler_AddRef(*handler);
    ReleaseSRWLockShared(&action->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE async_action_GetResults(IAsyncAction *iface)
{
    struct async_action *action = impl_from_IAsyncAction(iface);
    HRESULT hr;

    TRACE("iface %p.\n", iface);

    AcquireSRWLockShared(&action->lock);
    if (action->closed) hr = E_ILLEGAL_METHOD_CALL;
    else if (action->status == Completed) hr = S_OK;
    else if (action->status == Error) hr = action->error;
    else hr = E_ILLEGAL_METHOD_CALL;
    ReleaseSRWLockShared(&action->lock);
    return hr;
}

static const IAsyncActionVtbl async_action_vtbl =
{
    async_action_QueryInterface,
    async_action_AddRef,
    async_action_Release,
    async_action_GetIids,
    async_action_GetRuntimeClassName,
    async_action_GetTrustLevel,
    async_action_put_Completed,
    async_action_get_Completed,
    async_action_GetResults,
};

static HRESULT STDMETHODCALLTYPE async_info_QueryInterface(IAsyncInfo *iface, REFIID iid, void **out)
{
    struct async_action *action = impl_from_IAsyncInfo(iface);
    return IAsyncAction_QueryInterface(&action->IAsyncAction_iface, iid, out);
}

static ULONG STDMETHODCALLTYPE async_info_AddRef(IAsyncInfo *iface)
{
    struct async_action *action = impl_from_IAsyncInfo(iface);
    return IAsyncAction_AddRef(&action->IAsyncAction_iface);
}

static ULONG STDMETHODCALLTYPE async_info_Release(IAsyncInfo *iface)
{
    struct async_action *action = impl_from_IAsyncInfo(iface);
    return IAsyncAction_Release(&action->IAsyncAction_iface);
}

static HRESULT STDMETHODCALLTYPE async_info_GetIids(IAsyncInfo *iface, ULONG *iid_count, IID **iids)
{
    struct async_action *action = impl_from_IAsyncInfo(iface);
    return IAsyncAction_GetIids(&action->IAsyncAction_iface, iid_count, iids);
}

static HRESULT STDMETHODCALLTYPE async_info_GetRuntimeClassName(IAsyncInfo *iface, HSTRING *class_name)
{
    struct async_action *action = impl_from_IAsyncInfo(iface);
    return IAsyncAction_GetRuntimeClassName(&action->IAsyncAction_iface, class_name);
}

static HRESULT STDMETHODCALLTYPE async_info_GetTrustLevel(IAsyncInfo *iface, TrustLevel *trust_level)
{
    struct async_action *action = impl_from_IAsyncInfo(iface);
    return IAsyncAction_GetTrustLevel(&action->IAsyncAction_iface, trust_level);
}

/* (a closed one gives its values and says that nobody may ask any more) */
static HRESULT STDMETHODCALLTYPE async_info_get_Id(IAsyncInfo *iface, UINT32 *id)
{
    struct async_action *action = impl_from_IAsyncInfo(iface);

    TRACE("iface %p, id %p.\n", iface, id);

    *id = action->id;
    return ReadNoFence((LONG *)&action->closed) ? E_ILLEGAL_METHOD_CALL : S_OK;
}

static HRESULT STDMETHODCALLTYPE async_info_get_Status(IAsyncInfo *iface, AsyncStatus *status)
{
    struct async_action *action = impl_from_IAsyncInfo(iface);
    HRESULT hr;

    TRACE("iface %p, status %p.\n", iface, status);

    AcquireSRWLockShared(&action->lock);
    hr = action->closed ? E_ILLEGAL_METHOD_CALL : S_OK;
    *status = action->closed ? AsyncStatus_Closed : action->status;
    ReleaseSRWLockShared(&action->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE async_info_get_ErrorCode(IAsyncInfo *iface, HRESULT *error_code)
{
    struct async_action *action = impl_from_IAsyncInfo(iface);
    HRESULT hr;

    TRACE("iface %p, error_code %p.\n", iface, error_code);

    AcquireSRWLockShared(&action->lock);
    hr = action->closed ? E_ILLEGAL_METHOD_CALL : S_OK;
    *error_code = action->closed ? E_ILLEGAL_METHOD_CALL : action->error;
    ReleaseSRWLockShared(&action->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE async_info_Cancel(IAsyncInfo *iface)
{
    struct async_action *action = impl_from_IAsyncInfo(iface);

    TRACE("iface %p.\n", iface);

    AcquireSRWLockExclusive(&action->lock);
    if (action->status == Started)
    {
        action->status = Canceled;
        if (!action->begun) action->over = TRUE;    /* it never will: the end is told at once */
    }
    ReleaseSRWLockExclusive(&action->lock);

    async_action_tell(action);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE async_info_Close(IAsyncInfo *iface)
{
    struct async_action *action = impl_from_IAsyncInfo(iface);
    HRESULT hr = S_OK;

    TRACE("iface %p.\n", iface);

    AcquireSRWLockExclusive(&action->lock);
    if (action->status == Started) hr = E_ILLEGAL_STATE_CHANGE;
    else action->closed = TRUE;
    ReleaseSRWLockExclusive(&action->lock);
    return hr;
}

static const IAsyncInfoVtbl async_info_vtbl =
{
    async_info_QueryInterface,
    async_info_AddRef,
    async_info_Release,
    async_info_GetIids,
    async_info_GetRuntimeClassName,
    async_info_GetTrustLevel,
    async_info_get_Id,
    async_info_get_Status,
    async_info_get_ErrorCode,
    async_info_Cancel,
    async_info_Close,
};

static HRESULT STDMETHODCALLTYPE weak_source_QueryInterface(IWeakReferenceSource *iface, REFIID iid, void **out)
{
    return IAsyncAction_QueryInterface(&impl_from_IWeakReferenceSource(iface)->IAsyncAction_iface, iid, out);
}

static ULONG STDMETHODCALLTYPE weak_source_AddRef(IWeakReferenceSource *iface)
{
    return IAsyncAction_AddRef(&impl_from_IWeakReferenceSource(iface)->IAsyncAction_iface);
}

static ULONG STDMETHODCALLTYPE weak_source_Release(IWeakReferenceSource *iface)
{
    return IAsyncAction_Release(&impl_from_IWeakReferenceSource(iface)->IAsyncAction_iface);
}

static HRESULT STDMETHODCALLTYPE weak_source_GetWeakReference(IWeakReferenceSource *iface, IWeakReference **out)
{
    struct async_action *action = impl_from_IWeakReferenceSource(iface);

    TRACE("iface %p, out %p.\n", iface, out);

    IWeakReference_AddRef((*out = &action->weak->IWeakReference_iface));
    return S_OK;
}

static const IWeakReferenceSourceVtbl weak_source_vtbl =
{
    weak_source_QueryInterface,
    weak_source_AddRef,
    weak_source_Release,
    weak_source_GetWeakReference,
};

static HRESULT async_action_create(IAsyncAction **ret)
{
    static LONG last_id;
    struct async_action *object;

    *ret = NULL;

    if (!(object = calloc(1, sizeof(*object))))
        return E_OUTOFMEMORY;
    if (!(object->weak = calloc(1, sizeof(*object->weak))))
    {
        free(object);
        return E_OUTOFMEMORY;
    }

    object->IAsyncAction_iface.lpVtbl = &async_action_vtbl;
    object->IAsyncInfo_iface.lpVtbl = &async_info_vtbl;
    object->IWeakReferenceSource_iface.lpVtbl = &weak_source_vtbl;
    object->weak->IWeakReference_iface.lpVtbl = &weak_reference_vtbl;
    object->weak->object = &object->IAsyncAction_iface;
    object->weak->strong = object->weak->refcount = 1;
    object->status = Started;
    while (!(object->id = InterlockedIncrement(&last_id))) ;

    *ret = &object->IAsyncAction_iface;

    return S_OK;
}

struct work_item
{
    IWorkItemHandler *handler;
    IAsyncAction *action;
};

static void release_work_item(struct work_item *item)
{
    IWorkItemHandler_Release(item->handler);
    IAsyncAction_Release(item->action);
    free(item);
}

static HRESULT alloc_work_item(IWorkItemHandler *handler, struct work_item **ret)
{
    struct work_item *object;
    HRESULT hr;

    *ret = NULL;

    if (!(object = calloc(1, sizeof(*object))))
        return E_OUTOFMEMORY;

    if (FAILED(hr = async_action_create(&object->action)))
    {
        free(object);
        return hr;
    }

    IWorkItemHandler_AddRef((object->handler = handler));

    *ret = object;

    return S_OK;
}

static void work_item_invoke_release(struct work_item *item)
{
    struct async_action *action = impl_from_IAsyncAction(item->action);

    if (async_action_begin(action))
        async_action_end(action, IWorkItemHandler_Invoke(item->handler, item->action));
    release_work_item(item);
}

/* The work runs in the multithreaded apartment.  A thread of the pool stays in it (ended with the thread), so that the apartment does not come and go with every work. */
static void enter_mta(void)
{
    APTTYPEQUALIFIER qualifier;
    APTTYPE type;

    if (FAILED(CoGetApartmentType(&type, &qualifier)) || qualifier == APTTYPEQUALIFIER_IMPLICIT_MTA)
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
}

static DWORD WINAPI sliced_thread_proc(void *arg)
{
    struct work_item *item = arg;
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);

    work_item_invoke_release(item);
    if (SUCCEEDED(hr)) CoUninitialize();
    return 0;
}

struct thread_pool
{
    INIT_ONCE init_once;
    TP_CALLBACK_ENVIRON environment;
};

static struct thread_pool pools[3];

static BOOL CALLBACK pool_init_once(INIT_ONCE *init_once, void *param, void **context)
{
    struct thread_pool *pool = param;

    memset(&pool->environment, 0, sizeof(pool->environment));
    pool->environment.Version = 1;

    if (!(pool->environment.Pool = CreateThreadpool(NULL))) return FALSE;

    SetThreadpoolThreadMaximum(pool->environment.Pool, 512);     /* works may wait for one another */

    return TRUE;
}

static void CALLBACK pool_work_callback(TP_CALLBACK_INSTANCE *instance, void *context, TP_WORK *work)
{
    struct work_item *item = context;

    enter_mta();
    work_item_invoke_release(item);
    CloseThreadpoolWork(work);
}

static HRESULT submit_threadpool_work(struct work_item *item, WorkItemPriority priority, IAsyncAction **action)
{
    struct thread_pool *pool;
    TP_WORK *work;

    assert(priority == WorkItemPriority_Low
            || priority == WorkItemPriority_Normal
            || priority == WorkItemPriority_High);

    pool = &pools[priority + 1];

    if (!InitOnceExecuteOnce(&pool->init_once, pool_init_once, pool, NULL))
        return E_FAIL;

    if (!(work = CreateThreadpoolWork(pool_work_callback, item, &pool->environment)))
        return E_FAIL;

    IAsyncAction_AddRef((*action = item->action));
    SubmitThreadpoolWork(work);

    return S_OK;
}

static HRESULT submit_standalone_thread_work(struct work_item *item, WorkItemPriority priority, IAsyncAction **action)
{
    HANDLE thread;

    IAsyncAction_AddRef((*action = item->action));

    if (!(thread = CreateThread(NULL, 0, sliced_thread_proc, item, priority == WorkItemPriority_Normal ?
            0 : CREATE_SUSPENDED, NULL)))
    {
        HRESULT hr = HRESULT_FROM_WIN32(GetLastError());

        WARN("Failed to create a thread, hr %#lx.\n", hr);
        IAsyncAction_Release(*action);
        *action = NULL;
        return hr;
    }

    if (priority != WorkItemPriority_Normal)
    {
        SetThreadPriority(thread, priority == WorkItemPriority_High ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_LOWEST);
        ResumeThread(thread);
    }
    CloseHandle(thread);

    return S_OK;
}

static HRESULT run_async(IWorkItemHandler *handler, WorkItemPriority priority, WorkItemOptions options,
        IAsyncAction **action)
{
    struct work_item *item;
    HRESULT hr;

    if (!handler)
        return E_INVALIDARG;

    if (priority < WorkItemPriority_Low || priority > WorkItemPriority_High)
        return E_INVALIDARG;

    *action = NULL;

    if (FAILED(hr = alloc_work_item(handler, &item)))
        return hr;

    if (options & WorkItemOptions_TimeSliced)
        hr = submit_standalone_thread_work(item, priority, action);
    else
        hr = submit_threadpool_work(item, priority, action);

    if (FAILED(hr))
        release_work_item(item);

    return hr;
}

static HRESULT STDMETHODCALLTYPE threadpool_factory_QueryInterface(
        IActivationFactory *iface, REFIID iid, void **out)
{
    struct threadpool_factory *factory = impl_from_IActivationFactory(iface);

    TRACE("iface %p, iid %s, out %p.\n", iface, debugstr_guid(iid), out);

    if (IsEqualGUID(iid, &IID_IUnknown) ||
        IsEqualGUID(iid, &IID_IInspectable) ||
        IsEqualGUID(iid, &IID_IAgileObject) ||
        IsEqualGUID(iid, &IID_IActivationFactory))
    {
        IUnknown_AddRef(iface);
        *out = &factory->IActivationFactory_iface;
        return S_OK;
    }

    if (IsEqualGUID(iid, &IID_IThreadPoolStatics))
    {
        IUnknown_AddRef(iface);
        *out = &factory->IThreadPoolStatics_iface;
        return S_OK;
    }

    FIXME("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE threadpool_factory_AddRef(IActivationFactory *iface)
{
    struct threadpool_factory *factory = impl_from_IActivationFactory(iface);
    ULONG refcount = InterlockedIncrement(&factory->refcount);

    TRACE("iface %p, refcount %lu.\n", iface, refcount);

    return refcount;
}

static ULONG STDMETHODCALLTYPE threadpool_factory_Release(IActivationFactory *iface)
{
    struct threadpool_factory *factory = impl_from_IActivationFactory(iface);
    ULONG refcount = InterlockedDecrement(&factory->refcount);

    TRACE("iface %p, refcount %lu.\n", iface, refcount);

    return refcount;
}

static HRESULT STDMETHODCALLTYPE threadpool_factory_GetIids(
        IActivationFactory *iface, ULONG *iid_count, IID **iids)
{
    FIXME("iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE threadpool_factory_GetRuntimeClassName(
        IActivationFactory *iface, HSTRING *class_name)
{
    FIXME("iface %p, class_name %p stub!\n", iface, class_name);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE threadpool_factory_GetTrustLevel(
        IActivationFactory *iface, TrustLevel *trust_level)
{
    FIXME("iface %p, trust_level %p stub!\n", iface, trust_level);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE threadpool_factory_ActivateInstance(
        IActivationFactory *iface, IInspectable **instance)
{
    FIXME("iface %p, instance %p stub!\n", iface, instance);
    return E_NOTIMPL;
}

static const struct IActivationFactoryVtbl threadpool_factory_vtbl =
{
    threadpool_factory_QueryInterface,
    threadpool_factory_AddRef,
    threadpool_factory_Release,
    /* IInspectable methods */
    threadpool_factory_GetIids,
    threadpool_factory_GetRuntimeClassName,
    threadpool_factory_GetTrustLevel,
    /* IActivationFactory methods */
    threadpool_factory_ActivateInstance,
};

static HRESULT STDMETHODCALLTYPE threadpool_statics_QueryInterface(
        IThreadPoolStatics *iface, REFIID iid, void **object)
{
    struct threadpool_factory *factory = impl_from_IThreadPoolStatics(iface);
    return IActivationFactory_QueryInterface(&factory->IActivationFactory_iface, iid, object);
}

static ULONG STDMETHODCALLTYPE threadpool_statics_AddRef(IThreadPoolStatics *iface)
{
    struct threadpool_factory *factory = impl_from_IThreadPoolStatics(iface);
    return IActivationFactory_AddRef(&factory->IActivationFactory_iface);
}

static ULONG STDMETHODCALLTYPE threadpool_statics_Release(IThreadPoolStatics *iface)
{
    struct threadpool_factory *factory = impl_from_IThreadPoolStatics(iface);
    return IActivationFactory_Release(&factory->IActivationFactory_iface);
}

static HRESULT STDMETHODCALLTYPE threadpool_statics_GetIids(
        IThreadPoolStatics *iface, ULONG *iid_count, IID **iids)
{
    FIXME("iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE threadpool_statics_GetRuntimeClassName(
        IThreadPoolStatics *iface, HSTRING *class_name)
{
    FIXME("iface %p, class_name %p stub!\n", iface, class_name);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE threadpool_statics_GetTrustLevel(
        IThreadPoolStatics *iface, TrustLevel *trust_level)
{
    FIXME("iface %p, trust_level %p stub!\n", iface, trust_level);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE threadpool_statics_RunAsync(
        IThreadPoolStatics *iface, IWorkItemHandler *handler, IAsyncAction **operation)
{
    TRACE("iface %p, handler %p, operation %p.\n", iface, handler, operation);

    return run_async(handler, WorkItemPriority_Normal, WorkItemOptions_None, operation);
}

static HRESULT STDMETHODCALLTYPE threadpool_statics_RunWithPriorityAsync(
        IThreadPoolStatics *iface, IWorkItemHandler *handler, WorkItemPriority priority, IAsyncAction **operation)
{
    TRACE("iface %p, handler %p, priority %d, operation %p.\n", iface, handler, priority, operation);

    return run_async(handler, priority, WorkItemOptions_None, operation);
}

static HRESULT STDMETHODCALLTYPE threadpool_statics_RunWithPriorityAndOptionsAsync(
        IThreadPoolStatics *iface, IWorkItemHandler *handler, WorkItemPriority priority,
        WorkItemOptions options, IAsyncAction **operation)
{
    TRACE("iface %p, handler %p, priority %d, options %d, operation %p.\n", iface, handler, priority, options, operation);

    return run_async(handler, priority, options, operation);
}

static const struct IThreadPoolStaticsVtbl threadpool_statics_vtbl =
{
    threadpool_statics_QueryInterface,
    threadpool_statics_AddRef,
    threadpool_statics_Release,
    /* IInspectable methods */
    threadpool_statics_GetIids,
    threadpool_statics_GetRuntimeClassName,
    threadpool_statics_GetTrustLevel,
    /* IThreadPoolStatics methods */
    threadpool_statics_RunAsync,
    threadpool_statics_RunWithPriorityAsync,
    threadpool_statics_RunWithPriorityAndOptionsAsync,
};

static struct threadpool_factory threadpool_factory =
{
    .IActivationFactory_iface.lpVtbl = &threadpool_factory_vtbl,
    .IThreadPoolStatics_iface.lpVtbl = &threadpool_statics_vtbl,
    .refcount = 1,
};

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **out)
{
    FIXME("clsid %s, riid %s, out %p stub!\n", debugstr_guid(clsid), debugstr_guid(riid), out);
    return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllGetActivationFactory(HSTRING classid, IActivationFactory **factory)
{
    const WCHAR *name = WindowsGetStringRawBuffer(classid, NULL);

    TRACE("classid %s, factory %p.\n", debugstr_hstring(classid), factory);

    *factory = NULL;

    if (!wcscmp(name, RuntimeClass_Windows_System_Threading_ThreadPool))
    {
        *factory = &threadpool_factory.IActivationFactory_iface;
        IUnknown_AddRef(*factory);
    }

    if (*factory) return S_OK;
    return CLASS_E_CLASSNOTAVAILABLE;
}
