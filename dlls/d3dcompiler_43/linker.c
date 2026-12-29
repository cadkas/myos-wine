/*
 * Copyright 2016 Andrey Gusev
 * Copyright 2016 André Hentschel
 * Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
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

/* A shader library (lib_4_0 ..) is a DXBC container with one container for each function (LIBF) and a table of
 * their names (LIBH).  A function's code is ordinary shader model 4 code that reads its parameters from v#,
 * writes its results to o# and ends with "ret".  A linking graph says which function's result goes into which
 * parameter; linking puts the functions one behind the other, each with temporary registers of its own. */

#include "d3dcompiler_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(d3dcompiler);

#define TAG_LIBF MAKE_TAG('L','I','B','F')
#define TAG_LIBH MAKE_TAG('L','I','B','H')
#define TAG_LFS0 MAKE_TAG('L','F','S','0')

#define OP_RET                  62
#define OP_CUSTOMDATA           53
#define OP_DCL_RESOURCE         88
#define OP_DCL_CONSTANT_BUFFER  89
#define OP_DCL_SAMPLER          90
#define OP_DCL_INPUT            95
#define OP_DCL_INPUT_PS         98
#define OP_DCL_INPUT_PS_SGV     99
#define OP_DCL_INPUT_PS_SIV     100
#define OP_DCL_OUTPUT           101
#define OP_DCL_OUTPUT_SIV       103
#define OP_DCL_TEMPS            104
#define OP_DCL_GLOBAL_FLAGS     106
#define OP_MOV                  54

#define OPERAND_TEMP            0
#define OPERAND_INPUT           1
#define OPERAND_OUTPUT          2
#define OPERAND_IMMCONST        4
#define OPERAND_IMMCONST64      5
#define OPERAND_SAMPLER         6
#define OPERAND_RESOURCE        7
#define OPERAND_CONSTBUFFER     8

#define MAX_REGISTERS           32
#define MAX_SLOTS               128

struct library_function
{
    const char *name;
    const uint32_t *code;               /* behind the version and the length */
    unsigned int code_size;             /* in tokens */
    unsigned int parameter_count;       /* with the return value, which comes first */
    D3D11_PARAMETER_DESC *parameters;
};

struct d3d11_module
{
    ID3D11Module ID3D11Module_iface;
    LONG refcount;
    char *data;
    unsigned int function_count;
    struct library_function *functions;
};

struct slot_map
{
    BYTE used;
    unsigned int slot, offset;
};

struct function_linking_graph_data;

struct d3d11_module_instance
{
    ID3D11ModuleInstance ID3D11ModuleInstance_iface;
    LONG refcount;
    struct d3d11_module *module;                        /* an instance of a library .. */
    char *namespace;
    struct function_linking_graph_data *graph;          /* .. or of a graph */
    struct slot_map buffers[MAX_SLOTS], resources[MAX_SLOTS], samplers[MAX_SLOTS];
};

enum node_type
{
    NODE_INPUT,
    NODE_OUTPUT,
    NODE_CALL,
};

struct node_source                      /* where one component of a parameter comes from */
{
    int node, parameter;                /* node -1: nowhere yet */
    unsigned int component;
};

struct graph_node
{
    enum node_type type;
    char *namespace, *function;
    unsigned int parameter_count;       /* for a call with the return value, which comes first */
    D3D11_PARAMETER_DESC *parameters;
    struct node_source *sources;        /* four for each parameter */
};

struct function_linking_graph_data
{
    LONG refcount;
    unsigned int node_count, node_capacity;
    struct graph_node *nodes;
};

struct d3d11_linking_node
{
    ID3D11LinkingNode ID3D11LinkingNode_iface;
    LONG refcount;
    struct function_linking_graph_data *graph;
    unsigned int index;
};

struct d3d11_function_linking_graph
{
    ID3D11FunctionLinkingGraph ID3D11FunctionLinkingGraph_iface;
    LONG refcount;
    struct function_linking_graph_data *data;
    char *last_error;
};

struct d3d11_linker
{
    ID3D11Linker ID3D11Linker_iface;
    LONG refcount;
    unsigned int library_count, library_capacity;
    struct d3d11_module_instance **libraries;
};

static ULONG WINAPI d3d11_module_AddRef(ID3D11Module *iface);
static ULONG WINAPI d3d11_module_Release(ID3D11Module *iface);

static HRESULT blob_from_string(const char *text, ID3DBlob **blob)
{
    size_t size = strlen(text) + 1;
    HRESULT hr;

    if (SUCCEEDED(hr = D3DCreateBlob(size, blob)))
        memcpy(ID3D10Blob_GetBufferPointer(*blob), text, size);
    return hr;
}

/* The descriptions with their names in one block. */
static D3D11_PARAMETER_DESC *copy_parameters(const D3D11_PARAMETER_DESC *src, unsigned int count)
{
    size_t size = count * sizeof(*src) + 1;
    D3D11_PARAMETER_DESC *dst;
    unsigned int i;
    char *names;

    for (i = 0; i < count; ++i)
    {
        if (src[i].Name)
            size += strlen(src[i].Name) + 1;
        if (src[i].SemanticName)
            size += strlen(src[i].SemanticName) + 1;
    }
    if (!(dst = malloc(size)))
        return NULL;
    names = (char *)(dst + count);
    for (i = 0; i < count; ++i)
    {
        dst[i] = src[i];
        if (src[i].Name)
        {
            dst[i].Name = strcpy(names, src[i].Name);
            names += strlen(names) + 1;
        }
        if (src[i].SemanticName)
        {
            dst[i].SemanticName = strcpy(names, src[i].SemanticName);
            names += strlen(names) + 1;
        }
    }
    return dst;
}

/* ---- the data of a graph: shared by the graph, its nodes and its module instances ---- */

static void graph_data_release(struct function_linking_graph_data *data)
{
    unsigned int i;

    if (!data || InterlockedDecrement(&data->refcount))
        return;
    for (i = 0; i < data->node_count; ++i)
    {
        free(data->nodes[i].namespace);
        free(data->nodes[i].function);
        free(data->nodes[i].parameters);
        free(data->nodes[i].sources);
    }
    free(data->nodes);
    free(data);
}

static HRESULT graph_node_copy(struct graph_node *dst, const struct graph_node *src)
{
    memset(dst, 0, sizeof(*dst));
    dst->type = src->type;
    dst->parameter_count = src->parameter_count;
    if (src->namespace && !(dst->namespace = strdup(src->namespace)))
        return E_OUTOFMEMORY;
    if (src->function && !(dst->function = strdup(src->function)))
        return E_OUTOFMEMORY;
    if (!(dst->parameters = copy_parameters(src->parameters, src->parameter_count)))
        return E_OUTOFMEMORY;
    if (!(dst->sources = malloc((4 * src->parameter_count + 1) * sizeof(*dst->sources))))
        return E_OUTOFMEMORY;
    memcpy(dst->sources, src->sources, 4 * src->parameter_count * sizeof(*dst->sources));
    return S_OK;
}

/* A module instance keeps the graph as it is now. */
static HRESULT graph_data_copy(const struct function_linking_graph_data *src, struct function_linking_graph_data **out)
{
    struct function_linking_graph_data *dst;
    HRESULT hr = S_OK;
    unsigned int i;

    if (!(dst = calloc(1, sizeof(*dst))))
        return E_OUTOFMEMORY;
    dst->refcount = 1;
    if (!(dst->nodes = calloc(src->node_count + 1, sizeof(*dst->nodes))))
        hr = E_OUTOFMEMORY;
    for (i = 0; SUCCEEDED(hr) && i < src->node_count; ++i)
    {
        hr = graph_node_copy(&dst->nodes[i], &src->nodes[i]);
        dst->node_count = i + 1;
    }
    if (FAILED(hr))
    {
        graph_data_release(dst);
        return hr;
    }
    *out = dst;
    return S_OK;
}

/* ---- ID3D11LinkingNode ---- */

static inline struct d3d11_linking_node *impl_from_ID3D11LinkingNode(ID3D11LinkingNode *iface)
{
    return CONTAINING_RECORD(iface, struct d3d11_linking_node, ID3D11LinkingNode_iface);
}

static HRESULT WINAPI d3d11_linking_node_QueryInterface(ID3D11LinkingNode *iface, REFIID riid, void **object)
{
    TRACE("iface %p, riid %s, object %p.\n", iface, debugstr_guid(riid), object);

    if (IsEqualGUID(riid, &IID_ID3D11LinkingNode)
            || IsEqualGUID(riid, &IID_IUnknown))
    {
        IUnknown_AddRef(iface);
        *object = iface;
        return S_OK;
    }

    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(riid));
    *object = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI d3d11_linking_node_AddRef(ID3D11LinkingNode *iface)
{
    struct d3d11_linking_node *node = impl_from_ID3D11LinkingNode(iface);

    return InterlockedIncrement(&node->refcount);
}

static ULONG WINAPI d3d11_linking_node_Release(ID3D11LinkingNode *iface)
{
    struct d3d11_linking_node *node = impl_from_ID3D11LinkingNode(iface);
    ULONG refcount = InterlockedDecrement(&node->refcount);

    if (!refcount)
    {
        graph_data_release(node->graph);
        free(node);
    }
    return refcount;
}

static const struct ID3D11LinkingNodeVtbl d3d11_linking_node_vtbl =
{
    d3d11_linking_node_QueryInterface,
    d3d11_linking_node_AddRef,
    d3d11_linking_node_Release,
};

/* ---- ID3D11ModuleInstance ---- */

static inline struct d3d11_module_instance *impl_from_ID3D11ModuleInstance(ID3D11ModuleInstance *iface)
{
    return CONTAINING_RECORD(iface, struct d3d11_module_instance, ID3D11ModuleInstance_iface);
}

static HRESULT WINAPI d3d11_module_instance_QueryInterface(ID3D11ModuleInstance *iface, REFIID riid, void **object)
{
    TRACE("iface %p, riid %s, object %p.\n", iface, debugstr_guid(riid), object);

    if (IsEqualGUID(riid, &IID_ID3D11ModuleInstance)
            || IsEqualGUID(riid, &IID_IUnknown))
    {
        IUnknown_AddRef(iface);
        *object = iface;
        return S_OK;
    }

    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(riid));
    *object = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI d3d11_module_instance_AddRef(ID3D11ModuleInstance *iface)
{
    struct d3d11_module_instance *instance = impl_from_ID3D11ModuleInstance(iface);

    return InterlockedIncrement(&instance->refcount);
}

static ULONG WINAPI d3d11_module_instance_Release(ID3D11ModuleInstance *iface)
{
    struct d3d11_module_instance *instance = impl_from_ID3D11ModuleInstance(iface);
    ULONG refcount = InterlockedDecrement(&instance->refcount);

    if (!refcount)
    {
        if (instance->module)
            d3d11_module_Release(&instance->module->ID3D11Module_iface);
        graph_data_release(instance->graph);
        free(instance->namespace);
        free(instance);
    }
    return refcount;
}

static HRESULT bind_slots(struct slot_map *map, UINT src_slot, UINT dst_slot, UINT count, UINT offset)
{
    unsigned int i;

    if (!count || src_slot >= MAX_SLOTS || dst_slot >= MAX_SLOTS || count > MAX_SLOTS - src_slot || count > MAX_SLOTS - dst_slot)
        return E_INVALIDARG;
    for (i = 0; i < count; ++i)
    {
        map[src_slot + i].used = 1;
        map[src_slot + i].slot = dst_slot + i;
        map[src_slot + i].offset = offset;
    }
    return S_OK;
}

static HRESULT WINAPI d3d11_module_instance_BindConstantBuffer(ID3D11ModuleInstance *iface, UINT src_slot,
        UINT dst_slot, UINT dst_offset)
{
    struct d3d11_module_instance *instance = impl_from_ID3D11ModuleInstance(iface);

    TRACE("iface %p, src_slot %u, dst_slot %u, dst_offset %u.\n", iface, src_slot, dst_slot, dst_offset);

    if (dst_offset % 16)
        return E_INVALIDARG;
    return bind_slots(instance->buffers, src_slot, dst_slot, 1, dst_offset);
}

static HRESULT WINAPI d3d11_module_instance_BindConstantBufferByName(ID3D11ModuleInstance *iface, const char *name,
        UINT dst_slot, UINT dst_offset)
{
    FIXME("iface %p, name %s, dst_slot %u, dst_offset %u stub!\n", iface, debugstr_a(name), dst_slot, dst_offset);
    return E_NOTIMPL;
}

static HRESULT WINAPI d3d11_module_instance_BindResource(ID3D11ModuleInstance *iface, UINT src_slot,
        UINT dst_slot, UINT count)
{
    struct d3d11_module_instance *instance = impl_from_ID3D11ModuleInstance(iface);

    TRACE("iface %p, src_slot %u, dst_slot %u, count %u.\n", iface, src_slot, dst_slot, count);

    return bind_slots(instance->resources, src_slot, dst_slot, count, 0);
}

static HRESULT WINAPI d3d11_module_instance_BindResourceByName(ID3D11ModuleInstance *iface, const char *name,
        UINT dst_slot, UINT count)
{
    FIXME("iface %p, name %s, dst_slot %u, count %u stub!\n", iface, debugstr_a(name), dst_slot, count);
    return E_NOTIMPL;
}

static HRESULT WINAPI d3d11_module_instance_BindSampler(ID3D11ModuleInstance *iface, UINT src_slot,
        UINT dst_slot, UINT count)
{
    struct d3d11_module_instance *instance = impl_from_ID3D11ModuleInstance(iface);

    TRACE("iface %p, src_slot %u, dst_slot %u, count %u.\n", iface, src_slot, dst_slot, count);

    return bind_slots(instance->samplers, src_slot, dst_slot, count, 0);
}

static HRESULT WINAPI d3d11_module_instance_BindSamplerByName(ID3D11ModuleInstance *iface, const char *name,
        UINT dst_slot, UINT count)
{
    FIXME("iface %p, name %s, dst_slot %u, count %u stub!\n", iface, debugstr_a(name), dst_slot, count);
    return E_NOTIMPL;
}

static HRESULT WINAPI d3d11_module_instance_BindUnorderedAccessView(ID3D11ModuleInstance *iface, UINT src_slot,
        UINT dst_slot, UINT count)
{
    FIXME("iface %p, src_slot %u, dst_slot %u, count %u stub!\n", iface, src_slot, dst_slot, count);
    return E_NOTIMPL;
}

static HRESULT WINAPI d3d11_module_instance_BindUnorderedAccessViewByName(ID3D11ModuleInstance *iface,
        const char *name, UINT dst_slot, UINT count)
{
    FIXME("iface %p, name %s, dst_slot %u, count %u stub!\n", iface, debugstr_a(name), dst_slot, count);
    return E_NOTIMPL;
}

static HRESULT WINAPI d3d11_module_instance_BindResourceAsUnorderedAccessView(ID3D11ModuleInstance *iface,
        UINT src_slot, UINT dst_slot, UINT count)
{
    FIXME("iface %p, src_slot %u, dst_slot %u, count %u stub!\n", iface, src_slot, dst_slot, count);
    return E_NOTIMPL;
}

static HRESULT WINAPI d3d11_module_instance_BindResourceAsUnorderedAccessViewByName(ID3D11ModuleInstance *iface,
        const char *name, UINT dst_slot, UINT count)
{
    FIXME("iface %p, name %s, dst_slot %u, count %u stub!\n", iface, debugstr_a(name), dst_slot, count);
    return E_NOTIMPL;
}

static const struct ID3D11ModuleInstanceVtbl d3d11_module_instance_vtbl =
{
    d3d11_module_instance_QueryInterface,
    d3d11_module_instance_AddRef,
    d3d11_module_instance_Release,
    d3d11_module_instance_BindConstantBuffer,
    d3d11_module_instance_BindConstantBufferByName,
    d3d11_module_instance_BindResource,
    d3d11_module_instance_BindResourceByName,
    d3d11_module_instance_BindSampler,
    d3d11_module_instance_BindSamplerByName,
    d3d11_module_instance_BindUnorderedAccessView,
    d3d11_module_instance_BindUnorderedAccessViewByName,
    d3d11_module_instance_BindResourceAsUnorderedAccessView,
    d3d11_module_instance_BindResourceAsUnorderedAccessViewByName,
};

static HRESULT module_instance_create(struct d3d11_module *module, const char *namespace,
        struct function_linking_graph_data *graph, ID3D11ModuleInstance **out)
{
    struct d3d11_module_instance *object;

    if (!(object = calloc(1, sizeof(*object))))
        return E_OUTOFMEMORY;
    if (!(object->namespace = strdup(namespace ? namespace : "")))
    {
        free(object);
        return E_OUTOFMEMORY;
    }
    object->ID3D11ModuleInstance_iface.lpVtbl = &d3d11_module_instance_vtbl;
    object->refcount = 1;
    if ((object->module = module))
        d3d11_module_AddRef(&module->ID3D11Module_iface);
    object->graph = graph;

    TRACE("Created module instance %p.\n", object);
    *out = &object->ID3D11ModuleInstance_iface;
    return S_OK;
}

/* ---- ID3D11Module ---- */

static inline struct d3d11_module *impl_from_ID3D11Module(ID3D11Module *iface)
{
    return CONTAINING_RECORD(iface, struct d3d11_module, ID3D11Module_iface);
}

static HRESULT WINAPI d3d11_module_QueryInterface(ID3D11Module *iface, REFIID riid, void **object)
{
    TRACE("iface %p, riid %s, object %p.\n", iface, debugstr_guid(riid), object);

    if (IsEqualGUID(riid, &IID_ID3D11Module)
            || IsEqualGUID(riid, &IID_IUnknown))
    {
        IUnknown_AddRef(iface);
        *object = iface;
        return S_OK;
    }

    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(riid));
    *object = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI d3d11_module_AddRef(ID3D11Module *iface)
{
    struct d3d11_module *module = impl_from_ID3D11Module(iface);

    return InterlockedIncrement(&module->refcount);
}

static ULONG WINAPI d3d11_module_Release(ID3D11Module *iface)
{
    struct d3d11_module *module = impl_from_ID3D11Module(iface);
    ULONG refcount = InterlockedDecrement(&module->refcount);
    unsigned int i;

    if (!refcount)
    {
        for (i = 0; i < module->function_count; ++i)
            free(module->functions[i].parameters);
        free(module->functions);
        free(module->data);
        free(module);
    }
    return refcount;
}

static HRESULT WINAPI d3d11_module_CreateInstance(ID3D11Module *iface, const char *namespace,
        ID3D11ModuleInstance **instance)
{
    struct d3d11_module *module = impl_from_ID3D11Module(iface);

    TRACE("iface %p, namespace %s, instance %p.\n", iface, debugstr_a(namespace), instance);

    if (!instance)
        return E_INVALIDARG;
    return module_instance_create(module, namespace, NULL, instance);
}

static const struct ID3D11ModuleVtbl d3d11_module_vtbl =
{
    d3d11_module_QueryInterface,
    d3d11_module_AddRef,
    d3d11_module_Release,
    d3d11_module_CreateInstance,
};

/* A name inside a section, NULL when it does not end there. */
static const char *section_string(const char *data, size_t size, uint32_t offset)
{
    if (offset >= size || !memchr(data + offset, 0, size - offset))
        return NULL;
    return data + offset;
}

static HRESULT parse_function_signature(struct library_function *function, const char *data, size_t size)
{
    const uint32_t *u = (const uint32_t *)data;
    unsigned int i;

    if (size < 8 || !u[0] || u[0] > 1024 || u[1] > size || u[1] % 4 || u[0] > (size - u[1]) / 48)
        return E_INVALIDARG;
    if (!(function->parameters = calloc(u[0], sizeof(*function->parameters))))
        return E_OUTOFMEMORY;
    function->parameter_count = u[0];
    u += u[1] / 4;
    for (i = 0; i < function->parameter_count; ++i, u += 12)
    {
        D3D11_PARAMETER_DESC *p = &function->parameters[i];

        if (u[0] && !(p->Name = section_string(data, size, u[0])))
            return E_INVALIDARG;
        if (u[1] && !(p->SemanticName = section_string(data, size, u[1])))
            return E_INVALIDARG;
        p->Type = u[2];
        p->Class = u[3];
        p->Rows = u[4];
        p->Columns = u[5];
        p->InterpolationMode = u[6];
        p->Flags = u[7];
        p->FirstInRegister = u[8];
        p->FirstInComponent = u[9];
        p->FirstOutRegister = u[10];
        p->FirstOutComponent = u[11];
        if (p->Rows != 1 || !p->Columns || p->Columns > 4)
        {
            FIXME("Parameter %s has %u rows and %u columns.\n", debugstr_a(p->Name), p->Rows, p->Columns);
            return E_NOTIMPL;
        }
        if (((p->Flags & D3D_PF_IN) && (p->FirstInRegister >= MAX_REGISTERS || p->FirstInComponent + p->Columns > 4))
                || ((p->Flags & D3D_PF_OUT) && (p->FirstOutRegister >= MAX_REGISTERS || p->FirstOutComponent + p->Columns > 4)))
            return E_INVALIDARG;
    }
    return S_OK;
}

static HRESULT parse_library_function(struct library_function *function, const struct vkd3d_shader_code *section)
{
    struct vkd3d_shader_dxbc_desc desc;
    HRESULT hr = S_OK;
    unsigned int i;
    int ret;

    if ((ret = vkd3d_shader_parse_dxbc(section, VKD3D_SHADER_PARSE_DXBC_IGNORE_CHECKSUM, &desc, NULL)) < 0)
        return hresult_from_vkd3d_result(ret);
    for (i = 0; SUCCEEDED(hr) && i < desc.section_count; ++i)
    {
        const struct vkd3d_shader_dxbc_section_desc *s = &desc.sections[i];
        const uint32_t *u = s->data.code;

        if (s->tag == TAG_LFS0)
        {
            hr = parse_function_signature(function, s->data.code, s->data.size);
        }
        else if (s->tag == TAG_SHDR || s->tag == TAG_SHEX)
        {
            if (s->data.size < 8 || u[1] < 2 || u[1] > s->data.size / 4)
                hr = E_INVALIDARG;
            else
            {
                function->code = u + 2;
                function->code_size = u[1] - 2;
            }
        }
    }
    vkd3d_shader_free_dxbc(&desc);
    if (SUCCEEDED(hr) && (!function->code || !function->parameters))
        hr = E_INVALIDARG;
    return hr;
}

static HRESULT parse_library(struct d3d11_module *module, size_t size)
{
    struct vkd3d_shader_code code = {.code = module->data, .size = size};
    const struct vkd3d_shader_dxbc_section_desc *header = NULL;
    struct vkd3d_shader_dxbc_desc desc;
    unsigned int i, count = 0;
    HRESULT hr = S_OK;
    int ret;

    if ((ret = vkd3d_shader_parse_dxbc(&code, 0, &desc, NULL)) < 0)
        return hresult_from_vkd3d_result(ret);
    for (i = 0; i < desc.section_count; ++i)
    {
        if (desc.sections[i].tag == TAG_LIBF)
            ++count;
        else if (desc.sections[i].tag == TAG_LIBH)
            header = &desc.sections[i];
    }
    if (!count || !header || !(module->functions = calloc(count, sizeof(*module->functions))))
        hr = count && header ? E_OUTOFMEMORY : E_INVALIDARG;
    for (i = 0; SUCCEEDED(hr) && i < desc.section_count; ++i)
    {
        if (desc.sections[i].tag == TAG_LIBF)
            hr = parse_library_function(&module->functions[module->function_count++], &desc.sections[i].data);
    }
    if (SUCCEEDED(hr))
    {
        const char *data = header->data.code;
        const uint32_t *u = header->data.code;
        size_t length = header->data.size;

        if (length < 24 || u[3] != count || u[4] > length || u[4] % 4 || count > (length - u[4]) / 8)
            hr = E_INVALIDARG;
        for (i = 0; SUCCEEDED(hr) && i < count; ++i)
        {
            if (!(module->functions[i].name = section_string(data, length, u[u[4] / 4 + 2 * i + 1])))
                hr = E_INVALIDARG;
        }
    }
    vkd3d_shader_free_dxbc(&desc);
    return hr;
}

HRESULT WINAPI D3DLoadModule(const void *data, SIZE_T size, ID3D11Module **module)
{
    struct d3d11_module *object;
    HRESULT hr;

    TRACE("data %p, size %Iu, module %p.\n", data, size, module);

    if (!data || !size || !module)
        return E_INVALIDARG;
    *module = NULL;
    if (!(object = calloc(1, sizeof(*object))))
        return E_OUTOFMEMORY;
    object->ID3D11Module_iface.lpVtbl = &d3d11_module_vtbl;
    object->refcount = 1;
    if (!(object->data = malloc(size)))
        hr = E_OUTOFMEMORY;
    else
    {
        memcpy(object->data, data, size);
        hr = parse_library(object, size);
    }
    if (FAILED(hr))
    {
        WARN("Not a library that can be used, hr %#lx.\n", hr);
        d3d11_module_Release(&object->ID3D11Module_iface);
        return hr;
    }

    TRACE("Created module %p with %u functions.\n", object, object->function_count);
    *module = &object->ID3D11Module_iface;
    return S_OK;
}

static const struct library_function *module_find_function(const struct d3d11_module *module, const char *name)
{
    unsigned int i;

    for (i = 0; i < module->function_count; ++i)
    {
        if (!strcmp(module->functions[i].name, name))
            return &module->functions[i];
    }
    return NULL;
}

/* ---- ID3D11FunctionLinkingGraph ---- */

static inline struct d3d11_function_linking_graph *impl_from_ID3D11FunctionLinkingGraph(ID3D11FunctionLinkingGraph *iface)
{
    return CONTAINING_RECORD(iface, struct d3d11_function_linking_graph, ID3D11FunctionLinkingGraph_iface);
}

static HRESULT WINAPI d3d11_function_linking_graph_QueryInterface(ID3D11FunctionLinkingGraph *iface, REFIID riid, void **object)
{
    struct d3d11_function_linking_graph *graph = impl_from_ID3D11FunctionLinkingGraph(iface);

    TRACE("graph %p, riid %s, object %p.\n", graph, debugstr_guid(riid), object);

    if (IsEqualGUID(riid, &IID_ID3D11FunctionLinkingGraph)
            || IsEqualGUID(riid, &IID_IUnknown))
    {
        IUnknown_AddRef(iface);
        *object = iface;
        return S_OK;
    }

    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(riid));
    *object = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI d3d11_function_linking_graph_AddRef(ID3D11FunctionLinkingGraph *iface)
{
    struct d3d11_function_linking_graph *graph = impl_from_ID3D11FunctionLinkingGraph(iface);
    ULONG refcount = InterlockedIncrement(&graph->refcount);

    TRACE("%p increasing refcount to %lu.\n", iface, refcount);

    return refcount;
}

static ULONG WINAPI d3d11_function_linking_graph_Release(ID3D11FunctionLinkingGraph *iface)
{
    struct d3d11_function_linking_graph *graph = impl_from_ID3D11FunctionLinkingGraph(iface);
    ULONG refcount = InterlockedDecrement(&graph->refcount);

    TRACE("%p decreasing refcount to %lu.\n", iface, refcount);

    if (!refcount)
    {
        graph_data_release(graph->data);
        free(graph->last_error);
        free(graph);
    }

    return refcount;
}

static HRESULT graph_error(struct d3d11_function_linking_graph *graph, HRESULT hr, const char *format, ...)
{
    char text[512];
    va_list args;

    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    WARN("%s\n", debugstr_a(text));
    free(graph->last_error);
    graph->last_error = strdup(text);
    return hr;
}

static HRESULT graph_add_node(struct d3d11_function_linking_graph *graph, enum node_type type, const char *namespace,
        const char *function, const D3D11_PARAMETER_DESC *parameters, unsigned int count, ID3D11LinkingNode **out)
{
    struct function_linking_graph_data *data = graph->data;
    struct d3d11_linking_node *object;
    struct graph_node *node;
    unsigned int i;

    if (data->node_count == data->node_capacity)
    {
        unsigned int capacity = data->node_capacity ? 2 * data->node_capacity : 16;

        if (!(node = realloc(data->nodes, capacity * sizeof(*node))))
            return E_OUTOFMEMORY;
        data->nodes = node;
        data->node_capacity = capacity;
    }
    if (!(object = calloc(1, sizeof(*object))))
        return E_OUTOFMEMORY;
    node = &data->nodes[data->node_count];
    memset(node, 0, sizeof(*node));
    node->type = type;
    node->parameter_count = count;
    node->namespace = strdup(namespace ? namespace : "");
    node->function = strdup(function ? function : "");
    node->parameters = copy_parameters(parameters, count);
    node->sources = malloc((4 * count + 1) * sizeof(*node->sources));
    if (!node->namespace || !node->function || !node->parameters || !node->sources)
    {
        free(node->namespace);
        free(node->function);
        free(node->parameters);
        free(node->sources);
        free(object);
        return E_OUTOFMEMORY;
    }
    for (i = 0; i < 4 * count; ++i)
        node->sources[i].node = -1;

    object->ID3D11LinkingNode_iface.lpVtbl = &d3d11_linking_node_vtbl;
    object->refcount = 1;
    object->graph = data;
    InterlockedIncrement(&data->refcount);
    object->index = data->node_count++;
    *out = &object->ID3D11LinkingNode_iface;
    return S_OK;
}

static HRESULT WINAPI d3d11_function_linking_graph_CreateModuleInstance(ID3D11FunctionLinkingGraph *iface,
        ID3D11ModuleInstance **instance, ID3DBlob **error)
{
    struct d3d11_function_linking_graph *graph = impl_from_ID3D11FunctionLinkingGraph(iface);
    struct function_linking_graph_data *data;
    HRESULT hr;

    TRACE("iface %p, instance %p, error %p.\n", iface, instance, error);

    if (error)
        *error = NULL;
    if (!instance)
        return E_INVALIDARG;
    if (FAILED(hr = graph_data_copy(graph->data, &data)))
        return hr;
    if (FAILED(hr = module_instance_create(NULL, NULL, data, instance)))
        graph_data_release(data);
    return hr;
}

static HRESULT graph_set_signature(struct d3d11_function_linking_graph *graph, enum node_type type,
        const D3D11_PARAMETER_DESC *parameters, UINT count, ID3D11LinkingNode **node)
{
    unsigned int i;

    if (!parameters || !count || !node)
        return E_INVALIDARG;
    for (i = 0; i < graph->data->node_count; ++i)
    {
        if (graph->data->nodes[i].type == type)
            return graph_error(graph, E_INVALIDARG, "The %s signature is set already.", type == NODE_INPUT ? "input" : "output");
    }
    for (i = 0; i < count; ++i)
    {
        if (!parameters[i].SemanticName)
            return graph_error(graph, E_INVALIDARG, "Parameter %u has no semantic.", i);
        if (parameters[i].Rows != 1 || !parameters[i].Columns || parameters[i].Columns > 4)
        {
            FIXME("Parameter %s has %u rows and %u columns.\n", debugstr_a(parameters[i].SemanticName), parameters[i].Rows, parameters[i].Columns);
            return graph_error(graph, E_INVALIDARG, "Parameter %u is no scalar and no vector.", i);
        }
    }
    return graph_add_node(graph, type, NULL, NULL, parameters, count, node);
}

static HRESULT WINAPI d3d11_function_linking_graph_SetInputSignature(ID3D11FunctionLinkingGraph *iface,
        const D3D11_PARAMETER_DESC *parameter_desc, UINT parameter_count, ID3D11LinkingNode **input_node)
{
    TRACE("iface %p, parameter_desc %p, parameter_count %u, input_node %p.\n", iface, parameter_desc, parameter_count, input_node);

    return graph_set_signature(impl_from_ID3D11FunctionLinkingGraph(iface), NODE_INPUT, parameter_desc, parameter_count, input_node);
}

static HRESULT WINAPI d3d11_function_linking_graph_SetOutputSignature(ID3D11FunctionLinkingGraph *iface,
        const D3D11_PARAMETER_DESC *parameter_desc, UINT parameter_count, ID3D11LinkingNode **output_node)
{
    TRACE("iface %p, parameter_desc %p, parameter_count %u, output_node %p.\n", iface, parameter_desc, parameter_count, output_node);

    return graph_set_signature(impl_from_ID3D11FunctionLinkingGraph(iface), NODE_OUTPUT, parameter_desc, parameter_count, output_node);
}

static HRESULT WINAPI d3d11_function_linking_graph_CallFunction(ID3D11FunctionLinkingGraph *iface,
        LPCSTR namespace, ID3D11Module *module, LPCSTR function_name, ID3D11LinkingNode **call_node)
{
    struct d3d11_function_linking_graph *graph = impl_from_ID3D11FunctionLinkingGraph(iface);
    const struct library_function *function;

    TRACE("iface %p, namespace %s, module %p, function_name %s, call_node %p.\n",
            iface, debugstr_a(namespace), module, debugstr_a(function_name), call_node);

    if (!module || !function_name || !call_node)
        return E_INVALIDARG;
    if (module->lpVtbl != &d3d11_module_vtbl)
        return E_INVALIDARG;
    if (!(function = module_find_function(impl_from_ID3D11Module(module), function_name)))
        return graph_error(graph, E_FAIL, "The module has no function '%s'.", function_name);
    return graph_add_node(graph, NODE_CALL, namespace, function_name, function->parameters, function->parameter_count, call_node);
}

/* "xyzw" or "rgba" as component numbers */
static int parse_swizzle(const char *text, unsigned int *components)
{
    static const char names[] = "xyzwrgba";
    int count = 0;
    const char *p;

    while (*text)
    {
        if (count == 4 || !(p = strchr(names, *text++)))
            return -1;
        components[count++] = (p - names) & 3;
    }
    return count;
}

static HRESULT graph_pass_value(struct d3d11_function_linking_graph *graph, ID3D11LinkingNode *src_iface, INT src_index,
        const char *src_swizzle, ID3D11LinkingNode *dst_iface, INT dst_index, const char *dst_swizzle)
{
    struct function_linking_graph_data *data = graph->data;
    unsigned int src_comp[4] = {0, 1, 2, 3}, dst_comp[4] = {0, 1, 2, 3}, i;
    const D3D11_PARAMETER_DESC *src_param, *dst_param;
    struct d3d11_linking_node *src, *dst;
    struct graph_node *src_node, *dst_node;
    int src_count, dst_count;

    if (!src_iface || !dst_iface || src_iface->lpVtbl != &d3d11_linking_node_vtbl || dst_iface->lpVtbl != &d3d11_linking_node_vtbl)
        return E_INVALIDARG;
    src = impl_from_ID3D11LinkingNode(src_iface);
    dst = impl_from_ID3D11LinkingNode(dst_iface);
    if (src->graph != data || dst->graph != data)
        return graph_error(graph, E_INVALIDARG, "A node belongs to another graph.");
    src_node = &data->nodes[src->index];
    dst_node = &data->nodes[dst->index];
    if (src_node->type == NODE_CALL)
        ++src_index;                    /* D3D_RETURN_PARAMETER_INDEX is -1 */
    if (dst_node->type == NODE_CALL)
        ++dst_index;
    if (src_node->type == NODE_OUTPUT || dst_node->type == NODE_INPUT || src_index < 0 || dst_index < 0
            || src_index >= src_node->parameter_count || dst_index >= dst_node->parameter_count)
        return graph_error(graph, E_INVALIDARG, "There is no such parameter.");
    if (src->index >= dst->index && dst_node->type == NODE_CALL)
        return graph_error(graph, E_INVALIDARG, "A value cannot be passed to an earlier call.");
    src_param = &src_node->parameters[src_index];
    dst_param = &dst_node->parameters[dst_index];
    if ((src_node->type == NODE_CALL && !(src_param->Flags & D3D_PF_OUT)) || (dst_node->type == NODE_CALL && !(dst_param->Flags & D3D_PF_IN)))
        return graph_error(graph, E_INVALIDARG, "The parameter goes the other way.");

    src_count = src_swizzle ? parse_swizzle(src_swizzle, src_comp) : src_param->Columns;
    dst_count = dst_swizzle ? parse_swizzle(dst_swizzle, dst_comp) : dst_param->Columns;
    if (src_count <= 0 || dst_count <= 0)
        return graph_error(graph, E_INVALIDARG, "'%s' is no swizzle.", debugstr_a(src_count <= 0 ? src_swizzle : dst_swizzle));
    if (src_count < dst_count && src_count != 1)
        return graph_error(graph, E_FAIL, "%d components cannot be passed to %d.", src_count, dst_count);
    for (i = 0; i < dst_count; ++i)
    {
        unsigned int c = src_comp[src_count == 1 ? 0 : i];
        struct node_source *source;

        if (c >= src_param->Columns || dst_comp[i] >= dst_param->Columns)
            return graph_error(graph, E_INVALIDARG, "The parameter has no such component.");
        source = &dst_node->sources[4 * dst_index + dst_comp[i]];
        source->node = src->index;
        source->parameter = src_index;
        source->component = c;
    }
    return S_OK;
}

static HRESULT WINAPI d3d11_function_linking_graph_PassValue(ID3D11FunctionLinkingGraph *iface,
        ID3D11LinkingNode *src_node, INT src_parameter_index, ID3D11LinkingNode *dst_node,
        INT dst_parameter_index)
{
    TRACE("iface %p, src_node %p, src_parameter_index %d, dst_node %p, dst_parameter_index %d.\n",
            iface, src_node, src_parameter_index, dst_node, dst_parameter_index);

    return graph_pass_value(impl_from_ID3D11FunctionLinkingGraph(iface), src_node, src_parameter_index, NULL,
            dst_node, dst_parameter_index, NULL);
}

static HRESULT WINAPI d3d11_function_linking_graph_PassValueWithSwizzle(ID3D11FunctionLinkingGraph *iface,
        ID3D11LinkingNode *src_node, INT src_parameter_index, LPCSTR src_swizzle,
        ID3D11LinkingNode *dst_node, INT dst_parameter_index, LPCSTR dst_swizzle)
{
    TRACE("iface %p, src_node %p, src_parameter_index %d, src_swizzle %s, dst_node %p, "
            "dst_parameter_index %d, dst_swizzle %s.\n", iface, src_node, src_parameter_index,
            debugstr_a(src_swizzle), dst_node, dst_parameter_index, debugstr_a(dst_swizzle));

    return graph_pass_value(impl_from_ID3D11FunctionLinkingGraph(iface), src_node, src_parameter_index, src_swizzle,
            dst_node, dst_parameter_index, dst_swizzle);
}

static HRESULT WINAPI d3d11_function_linking_graph_GetLastError(ID3D11FunctionLinkingGraph *iface,
        ID3DBlob **error)
{
    struct d3d11_function_linking_graph *graph = impl_from_ID3D11FunctionLinkingGraph(iface);

    TRACE("iface %p, error %p.\n", iface, error);

    if (!error)
        return E_INVALIDARG;
    *error = NULL;
    return graph->last_error ? blob_from_string(graph->last_error, error) : S_OK;
}

static HRESULT WINAPI d3d11_function_linking_graph_GenerateHlsl(ID3D11FunctionLinkingGraph *iface,
        UINT flags, ID3DBlob **buffer)
{
    FIXME("iface %p, flags %#x, buffer %p stub!\n", iface, flags, buffer);
    return E_NOTIMPL;
}

static const struct ID3D11FunctionLinkingGraphVtbl d3d11_function_linking_graph_vtbl =
{
    d3d11_function_linking_graph_QueryInterface,
    d3d11_function_linking_graph_AddRef,
    d3d11_function_linking_graph_Release,
    d3d11_function_linking_graph_CreateModuleInstance,
    d3d11_function_linking_graph_SetInputSignature,
    d3d11_function_linking_graph_SetOutputSignature,
    d3d11_function_linking_graph_CallFunction,
    d3d11_function_linking_graph_PassValue,
    d3d11_function_linking_graph_PassValueWithSwizzle,
    d3d11_function_linking_graph_GetLastError,
    d3d11_function_linking_graph_GenerateHlsl,
};

HRESULT WINAPI D3DCreateFunctionLinkingGraph(UINT flags, ID3D11FunctionLinkingGraph **graph)
{
    struct d3d11_function_linking_graph *object;

    TRACE("flags %#x, graph %p.\n", flags, graph);

    if (!graph)
        return E_INVALIDARG;
    if (flags)
        FIXME("Ignoring flags %#x.\n", flags);

    if (!(object = calloc(1, sizeof(*object))))
        return E_OUTOFMEMORY;
    if (!(object->data = calloc(1, sizeof(*object->data))))
    {
        free(object);
        return E_OUTOFMEMORY;
    }

    object->ID3D11FunctionLinkingGraph_iface.lpVtbl = &d3d11_function_linking_graph_vtbl;
    object->refcount = 1;
    object->data->refcount = 1;

    *graph = &object->ID3D11FunctionLinkingGraph_iface;
    return S_OK;
}

/* ---- linking ---- */

struct token_buffer
{
    uint32_t *tokens;
    size_t count, capacity;
    BOOL failed;
};

static void put_token(struct token_buffer *buffer, uint32_t token)
{
    if (buffer->count == buffer->capacity)
    {
        size_t capacity = buffer->capacity ? 2 * buffer->capacity : 1024;
        uint32_t *tokens;

        if (buffer->failed || !(tokens = realloc(buffer->tokens, capacity * sizeof(*tokens))))
        {
            buffer->failed = TRUE;
            return;
        }
        buffer->tokens = tokens;
        buffer->capacity = capacity;
    }
    buffer->tokens[buffer->count++] = token;
}

struct value                            /* a component of a register */
{
    BYTE type;                          /* OPERAND_TEMP, OPERAND_INPUT; OPERAND_IMMCONST = nothing was passed */
    BYTE component;
    unsigned int reg;
};

struct signature_element
{
    unsigned int reg, component, semantic_index, system_value;
    char name[128];
};

struct link_context
{
    const struct function_linking_graph_data *graph;
    struct token_buffer code;
    unsigned int temp_count;
    struct signature_element *inputs, *outputs;         /* for each parameter of the two signatures */
    unsigned int (*results)[MAX_REGISTERS];             /* for each node: the temporary register of each result register */
    struct
    {
        BYTE used, dynamic;
        unsigned int size;
    } buffers[MAX_SLOTS];
    struct
    {
        uint32_t tokens[2];                             /* opcode token, return type */
    } resources[MAX_SLOTS];
    uint32_t samplers[MAX_SLOTS];                       /* opcode token */
    char *error;
};

static HRESULT link_error(struct link_context *context, HRESULT hr, const char *format, ...)
{
    char text[512];
    va_list args;

    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    ERR("%s\n", debugstr_a(text));
    free(context->error);
    context->error = strdup(text);
    return hr;
}

static struct value get_source(const struct link_context *context, const struct node_source *source)
{
    struct value value = {OPERAND_IMMCONST, 0, 0};
    const struct graph_node *node;

    if (source->node < 0)
        return value;
    node = &context->graph->nodes[source->node];
    if (node->type == NODE_INPUT)
    {
        value.type = OPERAND_INPUT;
        value.reg = context->inputs[source->parameter].reg;
        value.component = context->inputs[source->parameter].component + source->component;
    }
    else
    {
        const D3D11_PARAMETER_DESC *p = &node->parameters[source->parameter];

        value.type = OPERAND_TEMP;
        value.reg = context->results[source->node][p->FirstOutRegister];
        value.component = p->FirstOutComponent + source->component;
    }
    return value;
}

/* mov <type><reg>.<mask>, values: one instruction for each register the values come from */
static void emit_mov(struct link_context *context, unsigned int type, unsigned int reg, unsigned int mask, const struct value *values)
{
    unsigned int i, done = 0;

    while (done != mask)
    {
        unsigned int part = 0, swizzle = 0, first = 0;

        while (!((mask & ~done) & (1u << first)))
            ++first;
        for (i = 0; i < 4; ++i)
        {
            const struct value *v = (mask & ~done & (1u << i)) && values[i].type == values[first].type
                    && values[i].reg == values[first].reg ? &values[i] : NULL;

            if (v)
                part |= 1u << i;
            swizzle |= (v ? v->component : values[first].component) << (2 * i);
        }
        if (values[first].type == OPERAND_IMMCONST)
        {
            put_token(&context->code, OP_MOV | (8u << 24));
            put_token(&context->code, 2 | (part << 4) | (type << 12) | (1u << 20));
            put_token(&context->code, reg);
            put_token(&context->code, 2 | (1u << 2) | (0xe4u << 4) | (OPERAND_IMMCONST << 12));
            for (i = 0; i < 4; ++i)
                put_token(&context->code, 0);
        }
        else
        {
            put_token(&context->code, OP_MOV | (5u << 24));
            put_token(&context->code, 2 | (part << 4) | (type << 12) | (1u << 20));
            put_token(&context->code, reg);
            put_token(&context->code, 2 | (1u << 2) | (swizzle << 4) | (values[first].type << 12) | (1u << 20));
            put_token(&context->code, values[first].reg);
        }
        done |= part;
    }
}

struct call
{
    const struct d3d11_module_instance *library;
    const struct library_function *function;
    struct value inputs[MAX_REGISTERS][4];              /* what the function finds in v# */
    const unsigned int *results;
    unsigned int temp_base, temp_count;
};

static unsigned int map_slot(const struct slot_map *map, unsigned int slot, unsigned int *offset)
{
    if (slot >= MAX_SLOTS || !map[slot].used)
        return slot;
    if (offset)
        *offset = map[slot].offset / 16;
    return map[slot].slot;
}

/* One operand of a function, with the registers it has in the new shader. Returns the number of tokens read, 0 for an error. */
static unsigned int relocate_operand(struct link_context *context, const struct call *call, const uint32_t *src, unsigned int count)
{
    unsigned int components, dimension, type, pos = 1, i, index[3] = {0}, representation[3];
    struct token_buffer *code = &context->code;
    size_t token_pos = code->count;
    uint32_t token, extended;

    if (!count)
        return 0;
    token = src[0];
    put_token(code, token);
    for (extended = token; extended & 0x80000000u; ++pos)
    {
        if (pos >= count)
            return 0;
        put_token(code, extended = src[pos]);
    }
    components = token & 3;
    type = (token >> 12) & 0xff;
    dimension = (token >> 20) & 3;
    if (type == OPERAND_IMMCONST || type == OPERAND_IMMCONST64)
    {
        unsigned int n = components == 2 ? 4 : components == 1 ? 1 : 0;

        if (type == OPERAND_IMMCONST64)
            n = n == 4 ? 4 : 2;
        if (n > count - pos)
            return 0;
        for (i = 0; i < n; ++i)
            put_token(code, src[pos++]);
        return pos;
    }

    for (i = 0; i < dimension; ++i)
    {
        size_t index_pos = code->count;

        representation[i] = (token >> (22 + 3 * i)) & 7;
        if (representation[i] == 0 || representation[i] == 3)
        {
            if (pos >= count)
                return 0;
            put_token(code, index[i] = src[pos++]);
        }
        else if (representation[i] != 2)
        {
            return 0;
        }
        if (representation[i] == 2 || representation[i] == 3)
        {
            unsigned int n = relocate_operand(context, call, src + pos, count - pos);

            if (!n)
                return 0;
            pos += n;
        }

        if (code->failed)
            continue;
        switch (type)
        {
            case OPERAND_TEMP:
                if (representation[i] || index[i] >= call->temp_count)
                    return 0;
                code->tokens[index_pos] = call->temp_base + index[i];
                break;

            case OPERAND_OUTPUT:
                if (representation[i] || i || index[i] >= MAX_REGISTERS)
                    return 0;
                code->tokens[token_pos] = token & ~(0xffu << 12);       /* a temporary register */
                code->tokens[index_pos] = call->results[index[i]];
                break;

            case OPERAND_INPUT:
            {
                const struct value *values;
                unsigned int mode = (token >> 2) & 3, first = 4, c;
                uint32_t t = token & ~(0xffu << 12);

                if (representation[i] || i || index[i] >= MAX_REGISTERS || components != 2)
                    return 0;
                values = call->inputs[index[i]];
                if (mode == 1)
                {
                    t &= ~(0xffu << 4);
                    for (c = 0; c < 4; ++c)
                    {
                        const struct value *v = &values[(token >> (4 + 2 * c)) & 3];

                        if (v->type == OPERAND_IMMCONST && first == 4 && c < 3)
                            continue;
                        if (first == 4)
                            first = (token >> (4 + 2 * c)) & 3;
                    }
                    if (first == 4)
                        first = (token >> 4) & 3;
                    for (c = 0; c < 4; ++c)
                    {
                        const struct value *v = &values[(token >> (4 + 2 * c)) & 3];

                        /* a component nothing was passed for is one the function does not have */
                        t |= (uint32_t)(v->type == OPERAND_IMMCONST ? values[first].component : v->component) << (4 + 2 * c);
                    }
                }
                else if (mode == 2)
                {
                    first = (token >> 4) & 3;
                    t = (t & ~(3u << 4)) | ((uint32_t)values[first].component << 4);
                }
                else
                {
                    return 0;
                }
                code->tokens[token_pos] = t | ((uint32_t)values[first].type << 12);
                code->tokens[index_pos] = values[first].reg;
                break;
            }

            case OPERAND_SAMPLER:
                if (!i)
                    code->tokens[index_pos] = map_slot(call->library->samplers, index[i], NULL);
                break;

            case OPERAND_RESOURCE:
                if (!i)
                    code->tokens[index_pos] = map_slot(call->library->resources, index[i], NULL);
                break;

            case OPERAND_CONSTBUFFER:
                if (representation[0])
                    return 0;
                if (!i)
                    code->tokens[index_pos] = map_slot(call->library->buffers, index[i], NULL);
                else if (i == 1)
                {
                    unsigned int offset = 0, slot = map_slot(call->library->buffers, index[0], &offset);

                    if (representation[i] == 2 && offset)
                        return 0;
                    if (representation[i] != 2)
                        code->tokens[index_pos] = index[i] + offset;
                    if (!representation[i] && slot < MAX_SLOTS && context->buffers[slot].size < index[i] + offset + 1)
                        context->buffers[slot].size = index[i] + offset + 1;
                }
                break;
        }
    }
    return pos;
}

static HRESULT link_declaration(struct link_context *context, struct call *call, const uint32_t *t, unsigned int length)
{
    unsigned int op = t[0] & 0x7ff, slot, offset = 0;

    switch (op)
    {
        case OP_DCL_TEMPS:
            if (length < 2 || t[1] > 4096)
                return E_INVALIDARG;
            call->temp_count = t[1];
            return S_OK;

        case OP_DCL_CONSTANT_BUFFER:
            if (length < 4)
                return E_INVALIDARG;
            slot = map_slot(call->library->buffers, t[2], &offset);
            if (slot >= MAX_SLOTS)
                return E_INVALIDARG;
            context->buffers[slot].used = 1;
            if (t[0] & 0x800)                                           /* dynamically indexed: all of it counts */
            {
                context->buffers[slot].dynamic = 1;
                context->buffers[slot].size = max(context->buffers[slot].size, t[3] + offset);
            }
            return S_OK;

        case OP_DCL_RESOURCE:
            if (length < 4)
                return E_INVALIDARG;
            if ((slot = map_slot(call->library->resources, t[2], NULL)) >= MAX_SLOTS)
                return E_INVALIDARG;
            context->resources[slot].tokens[0] = t[0];
            context->resources[slot].tokens[1] = t[3];
            return S_OK;

        case OP_DCL_SAMPLER:
            if (length < 3)
                return E_INVALIDARG;
            if ((slot = map_slot(call->library->samplers, t[2], NULL)) >= MAX_SLOTS)
                return E_INVALIDARG;
            context->samplers[slot] = t[0];
            return S_OK;

        case OP_DCL_INPUT:
        case OP_DCL_INPUT_PS:
        case OP_DCL_OUTPUT:
        case OP_DCL_GLOBAL_FLAGS:
            return S_OK;
    }
    return link_error(context, E_NOTIMPL, "Function %s: declaration %u is not supported.", call->function->name, op);
}

static HRESULT link_call(struct link_context *context, struct d3d11_linker *linker, unsigned int node_index)
{
    const struct graph_node *node = &context->graph->nodes[node_index];
    unsigned int i, j, pos, length, outputs = 0;
    const uint32_t *t;
    struct call call;
    HRESULT hr;

    memset(&call, 0, sizeof(call));
    for (i = 0; i < linker->library_count && !call.function; ++i)
    {
        call.library = linker->libraries[i];
        if (call.library->module && !strcmp(call.library->namespace, node->namespace))
            call.function = module_find_function(call.library->module, node->function);
    }
    if (!call.function)
        return link_error(context, E_FAIL, "No library has the function '%s%s%s'.", node->namespace, *node->namespace ? "::" : "", node->function);
    if (call.function->parameter_count != node->parameter_count)
        return link_error(context, E_FAIL, "The function '%s' of the library has other parameters.", node->function);

    /* the parameters */
    for (i = 0; i < MAX_REGISTERS; ++i)
    {
        for (j = 0; j < 4; ++j)
            call.inputs[i][j].type = OPERAND_IMMCONST;
    }
    for (i = 0; i < node->parameter_count; ++i)
    {
        const D3D11_PARAMETER_DESC *p = &call.function->parameters[i];

        if (p->Flags & D3D_PF_OUT)
            outputs = max(outputs, p->FirstOutRegister + 1);
        if (!(p->Flags & D3D_PF_IN))
            continue;
        for (j = 0; j < p->Columns; ++j)
        {
            struct value v = get_source(context, &node->sources[4 * i + j]);

            if (v.type == OPERAND_IMMCONST)
                return link_error(context, E_FAIL, "Nothing is passed to parameter %u of '%s'.", i, node->function);
            call.inputs[p->FirstInRegister][p->FirstInComponent + j] = v;
        }
    }
    /* a register that is put together from several ones becomes one of its own */
    for (i = 0; i < MAX_REGISTERS; ++i)
    {
        const struct value *first = NULL;
        unsigned int mask = 0, mixed = 0;

        for (j = 0; j < 4; ++j)
        {
            const struct value *v = &call.inputs[i][j];

            if (v->type == OPERAND_IMMCONST)
                continue;
            mask |= 1u << j;
            if (!first)
                first = v;
            else if (first->type != v->type || first->reg != v->reg)
                mixed = 1;
        }
        if (!mixed)
            continue;
        emit_mov(context, OPERAND_TEMP, context->temp_count, mask, call.inputs[i]);
        for (j = 0; j < 4; ++j)
        {
            if (!(mask & (1u << j)))
                continue;
            call.inputs[i][j].type = OPERAND_TEMP;
            call.inputs[i][j].reg = context->temp_count;
            call.inputs[i][j].component = j;
        }
        ++context->temp_count;
    }
    /* the results */
    for (i = 0; i < outputs; ++i)
        context->results[node_index][i] = context->temp_count++;
    call.results = context->results[node_index];

    t = call.function->code;
    for (pos = 0; pos < call.function->code_size; pos += length)
    {
        unsigned int op = t[pos] & 0x7ff, k;
        size_t start;

        length = op == OP_CUSTOMDATA ? (pos + 1 < call.function->code_size ? t[pos + 1] : 0) : (t[pos] >> 24) & 0x7f;
        if (!length || length > call.function->code_size - pos)
            return link_error(context, E_INVALIDARG, "Function %s: its code is damaged.", call.function->name);
        if (op == OP_CUSTOMDATA)
            return link_error(context, E_NOTIMPL, "Function %s: tables of constants are not supported.", call.function->name);
        if (op >= OP_DCL_RESOURCE && op <= OP_DCL_GLOBAL_FLAGS)
        {
            if (FAILED(hr = link_declaration(context, &call, t + pos, length)))
                return hr;
            if (op == OP_DCL_TEMPS)
            {
                call.temp_base = context->temp_count;
                context->temp_count += call.temp_count;
            }
            continue;
        }
        if (op == OP_RET)
        {
            if (pos + length != call.function->code_size)
                return link_error(context, E_NOTIMPL, "Function %s: it returns in the middle.", call.function->name);
            break;
        }

        start = context->code.count;
        k = 0;
        do                                                              /* the opcode and what belongs to it */
            put_token(&context->code, t[pos + k]);
        while ((t[pos + k++] & 0x80000000u) && k < length);
        while (k < length)
        {
            unsigned int n = relocate_operand(context, &call, t + pos + k, length - k);

            if (!n)
                return link_error(context, E_NOTIMPL, "Function %s: an operand of instruction %u is not supported.", call.function->name, op);
            k += n;
        }
        if (context->code.failed)
            return E_OUTOFMEMORY;
        if (k != length || context->code.count - start != length)
            return link_error(context, E_INVALIDARG, "Function %s: its code is damaged.", call.function->name);
    }
    return S_OK;
}

/* "TEXCOORD12" = "TEXCOORD", 12 */
static void split_semantic(const char *semantic, struct signature_element *element)
{
    size_t length = min(strlen(semantic), sizeof(element->name) - 1), digits = length;

    while (digits && semantic[digits - 1] >= '0' && semantic[digits - 1] <= '9')
        --digits;
    memcpy(element->name, semantic, digits);
    element->name[digits] = 0;
    element->semantic_index = digits < length ? strtoul(semantic + digits, NULL, 10) : 0;
}

static unsigned int input_interpolation(const D3D11_PARAMETER_DESC *p, unsigned int system_value)
{
    if (p->InterpolationMode != D3D_INTERPOLATION_UNDEFINED)
        return p->InterpolationMode;
    if (system_value == D3D_NAME_POSITION)
        return D3D_INTERPOLATION_LINEAR_NOPERSPECTIVE;
    return p->Type == D3D_SVT_INT || p->Type == D3D_SVT_UINT || p->Type == D3D_SVT_BOOL ? D3D_INTERPOLATION_CONSTANT : D3D_INTERPOLATION_LINEAR;
}

static unsigned int component_type(D3D_SHADER_VARIABLE_TYPE type)
{
    if (type == D3D_SVT_INT)
        return D3D_REGISTER_COMPONENT_SINT32;
    return type == D3D_SVT_UINT || type == D3D_SVT_BOOL ? D3D_REGISTER_COMPONENT_UINT32 : D3D_REGISTER_COMPONENT_FLOAT32;
}

/* The registers of a signature.  Values of one kind share registers as the HLSL compiler lets them: each goes into the
 * first register with room behind what is there. */
static HRESULT layout_signature(struct link_context *context, const struct graph_node *node, BOOL pixel_shader, struct signature_element **out)
{
    BOOL input = node->type == NODE_INPUT, share = input == pixel_shader;       /* what lies between two shaders */
    struct { unsigned int used, interpolation, system; } registers[MAX_REGISTERS];
    unsigned int i, r, count = 0;
    struct signature_element *e;

    if (!(e = *out = calloc(node->parameter_count, sizeof(*e))))
        return E_OUTOFMEMORY;
    for (i = 0; i < node->parameter_count; ++i, ++e)
    {
        const D3D11_PARAMETER_DESC *p = &node->parameters[i];
        unsigned int interpolation;

        split_semantic(p->SemanticName, e);
        if (!_strnicmp(e->name, "SV_", 3))
        {
            if (!_stricmp(e->name, "SV_Position") && share)
                e->system_value = D3D_NAME_POSITION;
            else if (!_stricmp(e->name, "SV_Target") && !input && pixel_shader)
            {
                e->reg = e->semantic_index;
                e->system_value = 0;
                continue;
            }
            else
                return link_error(context, E_NOTIMPL, "The system value %s is not supported here.", p->SemanticName);
        }
        interpolation = input ? input_interpolation(p, e->system_value) : 0;
        for (r = 0; r < count; ++r)
        {
            if (share && !e->system_value && !registers[r].system && registers[r].interpolation == interpolation && registers[r].used + p->Columns <= 4)
                break;
        }
        if (r == count)
        {
            if (count == MAX_REGISTERS)
                return link_error(context, E_FAIL, "The signature has too many registers.");
            registers[count].used = 0;
            registers[count].interpolation = interpolation;
            registers[count++].system = e->system_value;
        }
        e->reg = r;
        e->component = registers[r].used;
        registers[r].used += p->Columns;
    }
    return S_OK;
}

static BOOL write_signature(struct token_buffer *buffer, const struct graph_node *node, const struct signature_element *elements)
{
    unsigned int i, count = node->parameter_count;
    size_t names = 8 + 24 * count, offset = names, base = buffer->count;

    put_token(buffer, count);
    put_token(buffer, 8);
    for (i = 0; i < count; ++i)
    {
        const D3D11_PARAMETER_DESC *p = &node->parameters[i];
        unsigned int mask = ((1u << p->Columns) - 1) << elements[i].component;

        put_token(buffer, offset);
        put_token(buffer, elements[i].semantic_index);
        put_token(buffer, elements[i].system_value);
        put_token(buffer, component_type(p->Type));
        put_token(buffer, elements[i].reg);
        put_token(buffer, mask | (node->type == NODE_INPUT ? mask << 8 : 0));   /* read there, or: not written */
        offset += strlen(elements[i].name) + 1;
    }
    while (buffer->count - base < (offset + 3) / 4)
        put_token(buffer, 0);
    if (buffer->failed)
        return FALSE;
    for (i = 0, offset = names; i < count; ++i)
    {
        strcpy((char *)(buffer->tokens + base) + offset, elements[i].name);
        offset += strlen(elements[i].name) + 1;
    }
    return TRUE;
}

static void put_register_declaration(struct token_buffer *code, uint32_t opcode, unsigned int type, unsigned int reg, unsigned int mask, unsigned int system_value)
{
    put_token(code, opcode | ((system_value ? 4u : 3u) << 24));
    put_token(code, 2 | (mask << 4) | (type << 12) | (1u << 20));
    put_token(code, reg);
    if (system_value)
        put_token(code, system_value);
}

static HRESULT link_graph(struct d3d11_linker *linker, struct link_context *context, unsigned int shader_type,
        unsigned int version, ID3DBlob **shader)
{
    const struct function_linking_graph_data *graph = context->graph;
    const struct graph_node *input = NULL, *output = NULL;
    struct token_buffer head = {0}, isgn = {0}, osgn = {0};
    struct vkd3d_shader_dxbc_section_desc sections[3];
    unsigned int i, j, output_registers = 0;
    struct vkd3d_shader_code dxbc;
    BOOL ps = !shader_type;
    HRESULT hr;
    int ret;

    for (i = 0; i < graph->node_count; ++i)
    {
        if (graph->nodes[i].type == NODE_INPUT)
            input = &graph->nodes[i];
        else if (graph->nodes[i].type == NODE_OUTPUT)
            output = &graph->nodes[i];
    }
    if (!input || !output)
        return link_error(context, E_INVALIDARG, "The graph has no %s signature.", input ? "output" : "input");
    if (!(context->results = calloc(graph->node_count, sizeof(*context->results))))
        return E_OUTOFMEMORY;
    if (FAILED(hr = layout_signature(context, input, ps, &context->inputs)) || FAILED(hr = layout_signature(context, output, ps, &context->outputs)))
        return hr;

    for (i = 0; i < graph->node_count; ++i)
    {
        if (graph->nodes[i].type == NODE_CALL && FAILED(hr = link_call(context, linker, i)))
            return hr;
    }
    for (i = 0; i < output->parameter_count; ++i)
    {
        const D3D11_PARAMETER_DESC *p = &output->parameters[i];
        const struct signature_element *e = &context->outputs[i];
        struct value values[4] = {0};

        for (j = 0; j < p->Columns; ++j)
        {
            values[e->component + j] = get_source(context, &output->sources[4 * i + j]);
            if (values[e->component + j].type == OPERAND_IMMCONST)
                return link_error(context, E_FAIL, "Nothing is passed to %s.", p->SemanticName);
        }
        emit_mov(context, OPERAND_OUTPUT, e->reg, ((1u << p->Columns) - 1) << e->component, values);
        output_registers = max(output_registers, e->reg + 1);
    }
    put_token(&context->code, OP_RET | (1u << 24));
    if (context->temp_count > 4096)
        return link_error(context, E_FAIL, "The shader needs %u registers.", context->temp_count);

    /* version, length, declarations */
    put_token(&head, (shader_type << 16) | version);
    put_token(&head, 0);
    for (i = 0; i < MAX_SLOTS; ++i)
    {
        if (!context->buffers[i].used || !context->buffers[i].size)
            continue;
        put_token(&head, OP_DCL_CONSTANT_BUFFER | (4u << 24) | (context->buffers[i].dynamic ? 0x800 : 0));
        put_token(&head, 2 | (1u << 2) | (0xe4u << 4) | (OPERAND_CONSTBUFFER << 12) | (2u << 20));
        put_token(&head, i);
        put_token(&head, context->buffers[i].size);
    }
    for (i = 0; i < MAX_SLOTS; ++i)
    {
        if (!context->samplers[i])
            continue;
        put_token(&head, context->samplers[i]);
        put_token(&head, (OPERAND_SAMPLER << 12) | (1u << 20));
        put_token(&head, i);
    }
    for (i = 0; i < MAX_SLOTS; ++i)
    {
        if (!context->resources[i].tokens[0])
            continue;
        put_token(&head, context->resources[i].tokens[0]);
        put_token(&head, (OPERAND_RESOURCE << 12) | (1u << 20));
        put_token(&head, i);
        put_token(&head, context->resources[i].tokens[1]);
    }
    for (i = 0; i < input->parameter_count; ++i)
    {
        const D3D11_PARAMETER_DESC *p = &input->parameters[i];
        const struct signature_element *e = &context->inputs[i];
        unsigned int mask = ((1u << p->Columns) - 1) << e->component;
        uint32_t opcode = OP_DCL_INPUT;

        if (ps)
            opcode = (e->system_value ? OP_DCL_INPUT_PS_SIV : OP_DCL_INPUT_PS) | (input_interpolation(p, e->system_value) << 11);
        put_register_declaration(&head, opcode, OPERAND_INPUT, e->reg, mask, e->system_value);
    }
    for (i = 0; i < output->parameter_count; ++i)
    {
        const struct signature_element *e = &context->outputs[i];

        put_register_declaration(&head, e->system_value ? OP_DCL_OUTPUT_SIV : OP_DCL_OUTPUT, OPERAND_OUTPUT, e->reg,
                ((1u << output->parameters[i].Columns) - 1) << e->component, e->system_value);
    }
    if (context->temp_count)
    {
        put_token(&head, OP_DCL_TEMPS | (2u << 24));
        put_token(&head, context->temp_count);
    }
    for (i = 0; i < context->code.count; ++i)
        put_token(&head, context->code.tokens[i]);

    hr = E_OUTOFMEMORY;
    if (!head.failed && !context->code.failed && write_signature(&isgn, input, context->inputs) && write_signature(&osgn, output, context->outputs))
    {
        head.tokens[1] = head.count;
        sections[0].tag = TAG_ISGN;
        sections[0].data.code = isgn.tokens;
        sections[0].data.size = isgn.count * 4;
        sections[1].tag = TAG_OSGN;
        sections[1].data.code = osgn.tokens;
        sections[1].data.size = osgn.count * 4;
        sections[2].tag = version < 0x50 ? TAG_SHDR : TAG_SHEX;
        sections[2].data.code = head.tokens;
        sections[2].data.size = head.count * 4;
        if ((ret = vkd3d_shader_serialize_dxbc(ARRAY_SIZE(sections), sections, &dxbc, NULL)) < 0)
            hr = hresult_from_vkd3d_result(ret);
        else
        {
            if (SUCCEEDED(hr = D3DCreateBlob(dxbc.size, shader)))
                memcpy(ID3D10Blob_GetBufferPointer(*shader), dxbc.code, dxbc.size);
            vkd3d_shader_free_shader_code(&dxbc);
        }
    }
    free(head.tokens);
    free(isgn.tokens);
    free(osgn.tokens);
    return hr;
}

static inline struct d3d11_linker *impl_from_ID3D11Linker(ID3D11Linker *iface)
{
    return CONTAINING_RECORD(iface, struct d3d11_linker, ID3D11Linker_iface);
}

static HRESULT WINAPI d3d11_linker_QueryInterface(ID3D11Linker *iface, REFIID riid, void **object)
{
    struct d3d11_linker *linker = impl_from_ID3D11Linker(iface);

    TRACE("linker %p, riid %s, object %p.\n", linker, debugstr_guid(riid), object);

    if (IsEqualGUID(riid, &IID_ID3D11Linker)
            || IsEqualGUID(riid, &IID_IUnknown))
    {
        IUnknown_AddRef(iface);
        *object = iface;
        return S_OK;
    }

    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(riid));
    *object = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI d3d11_linker_AddRef(ID3D11Linker *iface)
{
    struct d3d11_linker *linker = impl_from_ID3D11Linker(iface);
    ULONG refcount = InterlockedIncrement(&linker->refcount);

    TRACE("%p increasing refcount to %lu.\n", iface, refcount);

    return refcount;
}

static ULONG WINAPI d3d11_linker_Release(ID3D11Linker *iface)
{
    struct d3d11_linker *linker = impl_from_ID3D11Linker(iface);
    ULONG refcount = InterlockedDecrement(&linker->refcount);
    unsigned int i;

    TRACE("%p decreasing refcount to %lu.\n", iface, refcount);

    if (!refcount)
    {
        for (i = 0; i < linker->library_count; ++i)
            d3d11_module_instance_Release(&linker->libraries[i]->ID3D11ModuleInstance_iface);
        free(linker->libraries);
        free(linker);
    }

    return refcount;
}

static HRESULT WINAPI d3d11_linker_Link(ID3D11Linker *iface, ID3D11ModuleInstance *instance,
        LPCSTR instance_name, LPCSTR target_name, UINT flags, ID3DBlob **shader, ID3DBlob **error)
{
    static const struct { const char *prefix; unsigned int type; } types[] = {{"ps_", 0}, {"vs_", 1}};
    struct d3d11_linker *linker = impl_from_ID3D11Linker(iface);
    struct d3d11_module_instance *graph;
    struct link_context *context;
    unsigned int i;
    HRESULT hr;

    TRACE("iface %p, instance %p, instance_name %s, target_name %s, flags %#x, shader %p, error %p.\n",
            iface, instance, debugstr_a(instance_name), debugstr_a(target_name), flags, shader, error);

    if (error)
        *error = NULL;
    if (!instance || !target_name || !shader || instance->lpVtbl != &d3d11_module_instance_vtbl)
        return E_INVALIDARG;
    *shader = NULL;
    if (!(graph = impl_from_ID3D11ModuleInstance(instance))->graph)
    {
        FIXME("Linking a function of a library is not supported.\n");
        return E_NOTIMPL;
    }
    for (i = 0; i < ARRAY_SIZE(types); ++i)
    {
        if (!strncmp(target_name, types[i].prefix, 3))
            break;
    }
    if (i == ARRAY_SIZE(types) || target_name[3] < '4' || target_name[3] > '5' || target_name[4] != '_' || target_name[5] < '0' || target_name[5] > '1')
    {
        ERR("Linking for %s is not supported.\n", debugstr_a(target_name));
        return E_NOTIMPL;
    }
    if (target_name[6])
        FIXME("The part for feature level 9 is left out of a %s.\n", debugstr_a(target_name));

    if (!(context = calloc(1, sizeof(*context))))
        return E_OUTOFMEMORY;
    context->graph = graph->graph;
    hr = link_graph(linker, context, types[i].type, ((target_name[3] - '0') << 4) | (target_name[5] - '0'), shader);
    if (FAILED(hr) && error && context->error)
        blob_from_string(context->error, error);
    free(context->code.tokens);
    free(context->inputs);
    free(context->outputs);
    free(context->results);
    free(context->error);
    free(context);
    return hr;
}

static HRESULT WINAPI d3d11_linker_UseLibrary(ID3D11Linker *iface, ID3D11ModuleInstance *instance)
{
    struct d3d11_linker *linker = impl_from_ID3D11Linker(iface);
    struct d3d11_module_instance *library;

    TRACE("iface %p, instance %p.\n", iface, instance);

    if (!instance || instance->lpVtbl != &d3d11_module_instance_vtbl)
        return E_INVALIDARG;
    library = impl_from_ID3D11ModuleInstance(instance);
    if (!library->module)
        return E_INVALIDARG;
    if (linker->library_count == linker->library_capacity)
    {
        unsigned int capacity = linker->library_capacity ? 2 * linker->library_capacity : 8;
        struct d3d11_module_instance **libraries;

        if (!(libraries = realloc(linker->libraries, capacity * sizeof(*libraries))))
            return E_OUTOFMEMORY;
        linker->libraries = libraries;
        linker->library_capacity = capacity;
    }
    d3d11_module_instance_AddRef(instance);
    linker->libraries[linker->library_count++] = library;
    return S_OK;
}

static HRESULT WINAPI d3d11_linker_AddClipPlaneFromCBuffer(ID3D11Linker *iface, UINT buffer_slot,
        UINT buffer_entry)
{
    FIXME("iface %p, buffer_slot %u, buffer_entry %u stub!\n", iface, buffer_slot, buffer_entry);
    return E_NOTIMPL;
}

static const struct ID3D11LinkerVtbl d3d11_linker_vtbl =
{
    d3d11_linker_QueryInterface,
    d3d11_linker_AddRef,
    d3d11_linker_Release,
    d3d11_linker_Link,
    d3d11_linker_UseLibrary,
    d3d11_linker_AddClipPlaneFromCBuffer,
};

HRESULT WINAPI D3DCreateLinker(ID3D11Linker **linker)
{
    struct d3d11_linker *object;

    TRACE("linker %p.\n", linker);

    if (!linker)
        return E_INVALIDARG;

    if (!(object = calloc(1, sizeof(*object))))
        return E_OUTOFMEMORY;

    object->ID3D11Linker_iface.lpVtbl = &d3d11_linker_vtbl;
    object->refcount = 1;

    *linker = &object->ID3D11Linker_iface;
    return S_OK;
}
