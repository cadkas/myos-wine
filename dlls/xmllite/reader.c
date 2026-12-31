/*
 * IXmlReader implementation
 *
 * Copyright 2010, 2012-2013, 2016-2017 Nikolay Sivov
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

#define COBJMACROS

#include <stdio.h>
#include <stdarg.h>
#include <assert.h>
#include "windef.h"
#include "winbase.h"
#include "initguid.h"
#include "objbase.h"
#include "xmllite.h"
#include "xmllite_private.h"

#include "wine/debug.h"
#include "wine/list.h"

WINE_DEFAULT_DEBUG_CHANNEL(xmllite);

/* not defined in public headers */
DEFINE_GUID(IID_IXmlReaderInput, 0x0b3ccc9b, 0x9214, 0x428b, 0xa2, 0xae, 0xef, 0x3a, 0xa8, 0x71, 0xaf, 0xda);

typedef enum
{
    XmlReadInState_Initial,
    XmlReadInState_XmlDecl,
    XmlReadInState_Misc_DTD,
    XmlReadInState_DTD,
    XmlReadInState_DTD_Misc,
    XmlReadInState_Element,
    XmlReadInState_Content,
    XmlReadInState_MiscEnd, /* optional Misc at the end of a document */
    XmlReadInState_Eof
} XmlReaderInternalState;

/* This state denotes where parsing was interrupted by input problem.
   Reader resumes parsing using this information. */
typedef enum
{
    XmlReadResumeState_Initial,
    XmlReadResumeState_PIBody,
    XmlReadResumeState_CDATA,
    XmlReadResumeState_Comment,
    XmlReadResumeState_CharData,
    XmlReadResumeState_Whitespace /* or character data, not known yet */
} XmlReaderResumeState;

typedef enum
{
    StringValue_LocalName,
    StringValue_Prefix,
    StringValue_QualifiedName,
    StringValue_Value,
    StringValue_Last
} XmlReaderStringValue;

static const char *debugstr_nodetype(XmlNodeType nodetype)
{
    static const char * const type_names[] =
    {
        "None",
        "Element",
        "Attribute",
        "Text",
        "CDATA",
        "",
        "",
        "ProcessingInstruction",
        "Comment",
        "",
        "DocumentType",
        "",
        "",
        "Whitespace",
        "",
        "EndElement",
        "",
        "XmlDeclaration"
    };

    if (nodetype > _XmlNodeType_Last)
        return wine_dbg_sprintf("unknown type=%d", nodetype);

    return type_names[nodetype];
}

static const char *debugstr_reader_prop(XmlReaderProperty prop)
{
    static const char * const prop_names[] =
    {
        "MultiLanguage",
        "ConformanceLevel",
        "RandomAccess",
        "XmlResolver",
        "DtdProcessing",
        "ReadState",
        "MaxElementDepth",
        "MaxEntityExpansion"
    };

    if (prop > _XmlReaderProperty_Last)
        return wine_dbg_sprintf("unknown property=%d", prop);

    return prop_names[prop];
}

struct xml_encoding_data
{
    const WCHAR *name;
    xml_encoding enc;
    UINT cp;
};

static const struct xml_encoding_data xml_encoding_map[] =
{
    { L"ISO-8859-1", XmlEncoding_ISO_8859_1, 28591 },
    { L"ISO-8859-2", XmlEncoding_ISO_8859_2, 28592 },
    { L"ISO-8859-3", XmlEncoding_ISO_8859_3, 28593 },
    { L"ISO-8859-4", XmlEncoding_ISO_8859_4, 28594 },
    { L"ISO-8859-5", XmlEncoding_ISO_8859_5, 28595 },
    { L"ISO-8859-6", XmlEncoding_ISO_8859_6, 28596 },
    { L"ISO-8859-7", XmlEncoding_ISO_8859_7, 28597 },
    { L"ISO-8859-8", XmlEncoding_ISO_8859_8, 28598 },
    { L"ISO-8859-9", XmlEncoding_ISO_8859_9, 28599 },
    { L"US-ASCII", XmlEncoding_USASCII, 20127 },
    { L"UTF-16", XmlEncoding_UTF16, 1200 },
    { L"UTF-8", XmlEncoding_UTF8, CP_UTF8 },
    { L"WINDOWS-1250", XmlEncoding_WINDOWS1250, 1250 },
    { L"WINDOWS-1251", XmlEncoding_WINDOWS1251, 1251 },
    { L"WINDOWS-1252", XmlEncoding_WINDOWS1252, 1252 },
    { L"WINDOWS-1253", XmlEncoding_WINDOWS1253, 1253 },
    { L"WINDOWS-1254", XmlEncoding_WINDOWS1254, 1254 },
    { L"WINDOWS-1255", XmlEncoding_WINDOWS1255, 1255 },
    { L"WINDOWS-1256", XmlEncoding_WINDOWS1256, 1256 },
    { L"WINDOWS-1257", XmlEncoding_WINDOWS1257, 1257 },
    { L"WINDOWS-1258", XmlEncoding_WINDOWS1258, 1258 },
};

const WCHAR *get_encoding_name(xml_encoding encoding)
{
    return xml_encoding_map[encoding].name;
}

xml_encoding get_encoding_from_codepage(UINT codepage)
{
    int i;
    for (i = 0; i < ARRAY_SIZE(xml_encoding_map); i++)
    {
        if (xml_encoding_map[i].cp == codepage) return xml_encoding_map[i].enc;
    }
    return XmlEncoding_Unknown;
}

typedef struct
{
    char *data;
    UINT  cur;
    unsigned int allocated;
    unsigned int written;
    BOOL prev_cr;
} encoded_buffer;

typedef struct input_buffer input_buffer;

typedef struct
{
    IXmlReaderInput IXmlReaderInput_iface;
    LONG ref;
    /* reference passed on IXmlReaderInput creation, is kept when input is created */
    IUnknown *input;
    IMalloc *imalloc;
    xml_encoding encoding;
    BOOL hint;
    WCHAR *baseuri;
    /* stream reference set after SetInput() call from reader,
       stored as sequential stream, cause currently
       optimizations possible with IStream aren't implemented */
    ISequentialStream *stream;
    input_buffer *buffer;
    HRESULT status; /* why there was no character */
} xmlreaderinput;

static const struct IUnknownVtbl xmlreaderinputvtbl;

/* Structure to hold parsed string of specific length.

   Reader stores node value as 'start' pointer, on request
   a null-terminated version of it is allocated.

   To init a strval variable use reader_init_strval(),
   to set strval as a reader value use reader_set_strval().
 */
typedef struct
{
    WCHAR *str;   /* allocated null-terminated string */
    UINT   len;   /* length in WCHARs, altered after ReadValueChunk */
    UINT   start; /* input position where value starts */
} strval;

static WCHAR emptyW[] = L"";
static WCHAR xmlW[] = L"xml";
static WCHAR xmlnsW[] = L"xmlns";
static const strval strval_empty = { emptyW, 0 };
static const strval strval_xml = { xmlW, 3 };
static const strval strval_xmlns = { xmlnsW, 5 };

struct reader_position
{
    UINT line_number;
    UINT line_position;
};

enum attribute_flags
{
    ATTRIBUTE_NS_DEFINITION = 0x1,
    ATTRIBUTE_DEFAULT_NS_DEFINITION = 0x2,
};

struct attribute
{
    struct list entry;
    strval prefix;
    strval localname;
    strval qname;
    strval value;
    struct reader_position position;
    unsigned int flags;
};

struct element
{
    struct list entry;
    strval prefix;
    strval localname;
    strval qname;
    struct reader_position position;
};

struct ns
{
    struct list entry;
    strval prefix;
    strval uri;
    struct element *element;
};

typedef struct
{
    IXmlReader IXmlReader_iface;
    LONG ref;
    xmlreaderinput *input;
    IMalloc *imalloc;
    XmlReadState state;
    HRESULT error; /* error set on XmlReadState_Error */
    XmlReaderInternalState instate;
    XmlReaderResumeState resumestate;
    XmlNodeType nodetype;
    DtdProcessing dtdmode;
    IXmlResolver *resolver;
    IUnknown *mlang;
    struct reader_position position;
    struct list attrs; /* attributes list for current node */
    struct attribute *attr; /* current attribute */
    UINT attr_count;
    struct list nsdef;
    struct list ns;
    struct list elements;
    int chunk_read_off;
    BOOL value_given;
    strval body; /* text of a node, as far as it was read; start is the room there is */
    HRESULT body_error;
    BOOL available_only;
    strval strvalues[StringValue_Last];
    UINT depth;
    UINT max_depth;
    BOOL is_empty_element;
    struct element empty_element; /* used for empty elements without end tag <a />,
                                     and to keep <?xml reader position */
} xmlreader;

struct input_buffer
{
    encoded_buffer utf16;
    encoded_buffer encoded;
    UINT code_page;
    xmlreaderinput *input;
};

static inline xmlreader *impl_from_IXmlReader(IXmlReader *iface)
{
    return CONTAINING_RECORD(iface, xmlreader, IXmlReader_iface);
}

static inline xmlreaderinput *impl_from_IXmlReaderInput(IXmlReaderInput *iface)
{
    return CONTAINING_RECORD(iface, xmlreaderinput, IXmlReaderInput_iface);
}

/* reader memory allocation functions */
static inline void *reader_alloc(xmlreader *reader, size_t len)
{
    return m_alloc(reader->imalloc, len);
}

static inline void *reader_alloc_zero(xmlreader *reader, size_t len)
{
    void *ret = reader_alloc(reader, len);
    if (ret)
        memset(ret, 0, len);
    return ret;
}

static inline void reader_free(xmlreader *reader, void *mem)
{
    m_free(reader->imalloc, mem);
}

/* Just return pointer from offset, no attempt to read more. */
static inline WCHAR *reader_get_ptr2(const xmlreader *reader, UINT offset)
{
    encoded_buffer *buffer = &reader->input->buffer->utf16;
    return (WCHAR*)buffer->data + offset;
}

static inline WCHAR *reader_get_strptr(const xmlreader *reader, const strval *v)
{
    return v->str ? v->str : reader_get_ptr2(reader, v->start);
}

static HRESULT reader_strvaldup(xmlreader *reader, const strval *src, strval *dest)
{
    *dest = *src;

    if (src->str != strval_empty.str)
    {
        dest->str = reader_alloc(reader, (dest->len+1)*sizeof(WCHAR));
        if (!dest->str) return E_OUTOFMEMORY;
        memcpy(dest->str, reader_get_strptr(reader, src), dest->len*sizeof(WCHAR));
        dest->str[dest->len] = 0;
        dest->start = 0;
    }

    return S_OK;
}

/* reader input memory allocation functions */
static inline void *readerinput_alloc(xmlreaderinput *input, size_t len)
{
    return m_alloc(input->imalloc, len);
}

static inline void *readerinput_realloc(xmlreaderinput *input, void *mem, size_t len)
{
    return m_realloc(input->imalloc, mem, len);
}

static inline void readerinput_free(xmlreaderinput *input, void *mem)
{
    m_free(input->imalloc, mem);
}

static inline WCHAR *readerinput_strdupW(xmlreaderinput *input, const WCHAR *str)
{
    LPWSTR ret = NULL;

    if(str) {
        DWORD size;

        size = (lstrlenW(str)+1)*sizeof(WCHAR);
        ret = readerinput_alloc(input, size);
        if (ret) memcpy(ret, str, size);
    }

    return ret;
}

/* This one frees stored string value if needed */
static void reader_free_strvalued(xmlreader *reader, strval *v)
{
    if (v->str != strval_empty.str)
    {
        reader_free(reader, v->str);
        *v = strval_empty;
    }
}

static void reader_clear_attrs(xmlreader *reader)
{
    struct attribute *attr, *attr2;
    LIST_FOR_EACH_ENTRY_SAFE(attr, attr2, &reader->attrs, struct attribute, entry)
    {
        reader_free_strvalued(reader, &attr->localname);
        reader_free_strvalued(reader, &attr->value);
        reader_free(reader, attr);
    }
    list_init(&reader->attrs);
    reader->attr_count = 0;
    reader->attr = NULL;
}

/* attribute data holds pointers to buffer data, so buffer shrink is not possible
   while we are on a node with attributes */
static HRESULT reader_add_attr(xmlreader *reader, strval *prefix, strval *localname, strval *qname,
    strval *value, const struct reader_position *position, unsigned int flags)
{
    struct attribute *attr;
    HRESULT hr;

    attr = reader_alloc(reader, sizeof(*attr));
    if (!attr) return E_OUTOFMEMORY;

    hr = reader_strvaldup(reader, localname, &attr->localname);
    if (hr == S_OK)
    {
        hr = reader_strvaldup(reader, value, &attr->value);
        if (hr != S_OK)
            reader_free_strvalued(reader, &attr->localname);
    }
    if (hr != S_OK)
    {
        reader_free(reader, attr);
        return hr;
    }

    if (prefix)
        attr->prefix = *prefix;
    else
        memset(&attr->prefix, 0, sizeof(attr->prefix));
    attr->qname = qname ? *qname : *localname;
    attr->position = *position;
    attr->flags = flags;
    list_add_tail(&reader->attrs, &attr->entry);
    reader->attr_count++;

    return S_OK;
}

/* Returns current element, doesn't check if reader is actually positioned on it. */
static struct element *reader_get_element(xmlreader *reader)
{
    if (reader->is_empty_element)
        return &reader->empty_element;

    return LIST_ENTRY(list_head(&reader->elements), struct element, entry);
}

static inline void reader_init_strvalue(UINT start, UINT len, strval *v)
{
    v->start = start;
    v->len = len;
    v->str = NULL;
}

/* used to initialize from constant string */
static inline void reader_init_cstrvalue(WCHAR *str, UINT len, strval *v)
{
    v->start = 0;
    v->len = len;
    v->str = str;
}

static void reader_free_strvalue(xmlreader *reader, XmlReaderStringValue type)
{
    reader_free_strvalued(reader, &reader->strvalues[type]);
}

static void reader_free_strvalues(xmlreader *reader)
{
    int type;
    for (type = 0; type < StringValue_Last; type++)
        reader_free_strvalue(reader, type);
}

/* This helper should only be used to test if strings are the same,
   it doesn't try to sort. */
static inline int strval_eq(const xmlreader *reader, const strval *str1, const strval *str2)
{
    if (str1->len != str2->len) return 0;
    return !memcmp(reader_get_strptr(reader, str1), reader_get_strptr(reader, str2), str1->len*sizeof(WCHAR));
}

static void reader_clear_elements(xmlreader *reader)
{
    struct element *elem, *elem2;
    LIST_FOR_EACH_ENTRY_SAFE(elem, elem2, &reader->elements, struct element, entry)
    {
        reader_free_strvalued(reader, &elem->prefix);
        reader_free_strvalued(reader, &elem->localname);
        reader_free_strvalued(reader, &elem->qname);
        reader_free(reader, elem);
    }
    list_init(&reader->elements);
    reader_free_strvalued(reader, &reader->empty_element.prefix);
    reader_free_strvalued(reader, &reader->empty_element.localname);
    reader_free_strvalued(reader, &reader->empty_element.qname);
    reader->is_empty_element = FALSE;
}

static struct ns *reader_lookup_ns(xmlreader *reader, const strval *prefix)
{
    struct list *nslist = prefix ? &reader->ns : &reader->nsdef;
    struct ns *ns;

    LIST_FOR_EACH_ENTRY(ns, nslist, struct ns, entry) {
        if (strval_eq(reader, prefix, &ns->prefix))
            return ns;
    }

    return NULL;
}

static HRESULT reader_inc_depth(xmlreader *reader)
{
    return (++reader->depth >= reader->max_depth && reader->max_depth) ? SC_E_MAXELEMENTDEPTH : S_OK;
}

static void reader_dec_depth(xmlreader *reader)
{
    if (reader->depth)
        reader->depth--;
}

static HRESULT reader_push_ns(xmlreader *reader, const strval *prefix, const strval *uri, BOOL def)
{
    struct ns *ns;
    HRESULT hr;

    ns = reader_alloc(reader, sizeof(*ns));
    if (!ns) return E_OUTOFMEMORY;

    if (def)
        memset(&ns->prefix, 0, sizeof(ns->prefix));
    else {
        hr = reader_strvaldup(reader, prefix, &ns->prefix);
        if (FAILED(hr)) {
            reader_free(reader, ns);
            return hr;
        }
    }

    hr = reader_strvaldup(reader, uri, &ns->uri);
    if (FAILED(hr)) {
        reader_free_strvalued(reader, &ns->prefix);
        reader_free(reader, ns);
        return hr;
    }

    ns->element = NULL;
    list_add_head(def ? &reader->nsdef : &reader->ns, &ns->entry);
    return hr;
}

static void reader_free_element(xmlreader *reader, struct element *element)
{
    reader_free_strvalued(reader, &element->prefix);
    reader_free_strvalued(reader, &element->localname);
    reader_free_strvalued(reader, &element->qname);
    reader_free(reader, element);
}

static void reader_mark_ns_nodes(xmlreader *reader, struct element *element)
{
    struct ns *ns;

    LIST_FOR_EACH_ENTRY(ns, &reader->ns, struct ns, entry) {
        if (ns->element)
            break;
        ns->element = element;
    }

    LIST_FOR_EACH_ENTRY(ns, &reader->nsdef, struct ns, entry) {
        if (ns->element)
            break;
        ns->element = element;
    }
}

static HRESULT reader_push_element(xmlreader *reader, strval *prefix, strval *localname,
    strval *qname, const struct reader_position *position)
{
    struct element *element;
    HRESULT hr;

    element = reader_alloc_zero(reader, sizeof(*element));
    if (!element)
        return E_OUTOFMEMORY;

    if ((hr = reader_strvaldup(reader, prefix, &element->prefix)) == S_OK &&
            (hr = reader_strvaldup(reader, localname, &element->localname)) == S_OK &&
            (hr = reader_strvaldup(reader, qname, &element->qname)) == S_OK)
    {
        list_add_head(&reader->elements, &element->entry);
        reader_mark_ns_nodes(reader, element);
        reader->is_empty_element = FALSE;
        element->position = *position;
    }
    else
        reader_free_element(reader, element);

    return hr;
}

static void reader_pop_ns_nodes(xmlreader *reader, struct element *element)
{
    struct ns *ns, *ns2;

    LIST_FOR_EACH_ENTRY_SAFE(ns, ns2, &reader->ns, struct ns, entry) {
        if (ns->element != element)
            break;

        list_remove(&ns->entry);
        reader_free_strvalued(reader, &ns->prefix);
        reader_free_strvalued(reader, &ns->uri);
        reader_free(reader, ns);
    }

    if (!list_empty(&reader->nsdef)) {
        ns = LIST_ENTRY(list_head(&reader->nsdef), struct ns, entry);
        if (ns->element == element) {
            list_remove(&ns->entry);
            reader_free_strvalued(reader, &ns->prefix);
            reader_free_strvalued(reader, &ns->uri);
            reader_free(reader, ns);
        }
    }
}

static void reader_pop_element(xmlreader *reader)
{
    struct element *element;

    if (list_empty(&reader->elements))
        return;

    element = LIST_ENTRY(list_head(&reader->elements), struct element, entry);
    list_remove(&element->entry);

    reader_pop_ns_nodes(reader, element);
    reader_free_element(reader, element);

    /* It was a root element, the rest is expected as Misc */
    if (list_empty(&reader->elements))
        reader->instate = XmlReadInState_MiscEnd;
}

/* Always make a copy, cause strings are supposed to be null terminated. Null pointer for 'value'
   means node value is to be determined. */
static void reader_set_strvalue(xmlreader *reader, XmlReaderStringValue type, const strval *value)
{
    strval *v = &reader->strvalues[type];

    reader_free_strvalue(reader, type);
    if (!value)
    {
        v->str = NULL;
        v->start = 0;
        v->len = 0;
        return;
    }

    if (value->str == strval_empty.str)
        *v = *value;
    else
    {
        if (type == StringValue_Value)
        {
            /* defer allocation for value string */
            v->str = NULL;
            v->start = value->start;
            v->len = value->len;
        }
        else
        {
            v->str = reader_alloc(reader, (value->len + 1)*sizeof(WCHAR));
            memcpy(v->str, reader_get_strptr(reader, value), value->len*sizeof(WCHAR));
            v->str[value->len] = 0;
            v->len = value->len;
        }
    }
}

static HRESULT init_encoded_buffer(xmlreaderinput *input, encoded_buffer *buffer)
{
    const int initial_len = 0x2000;
    buffer->data = readerinput_alloc(input, initial_len);
    if (!buffer->data) return E_OUTOFMEMORY;

    memset(buffer->data, 0, 4);
    buffer->cur = 0;
    buffer->allocated = initial_len;
    buffer->written = 0;
    buffer->prev_cr = FALSE;

    return S_OK;
}

static void free_encoded_buffer(xmlreaderinput *input, encoded_buffer *buffer)
{
    readerinput_free(input, buffer->data);
}

HRESULT get_code_page(xml_encoding encoding, UINT *cp)
{
    if (encoding == XmlEncoding_Unknown)
    {
        FIXME("unsupported encoding %d\n", encoding);
        return E_NOTIMPL;
    }

    *cp = xml_encoding_map[encoding].cp;

    return S_OK;
}

xml_encoding parse_encoding_name(const WCHAR *name, int len)
{
    /* other names of the byte order that is usual here */
    static const WCHAR *const utf16[] = { L"UTF-16LE", L"UCS-2", L"ISO-10646-UCS-2", L"unicode" };
    WCHAR buffer[32];
    int min, max, n, c;

    if (!name) return XmlEncoding_Unknown;

    if (len != -1)
    {
        if (len >= ARRAY_SIZE(buffer)) return XmlEncoding_Unknown;
        memcpy(buffer, name, len * sizeof(WCHAR));
        buffer[len] = 0;
        name = buffer;
    }

    min = 0;
    max = ARRAY_SIZE(xml_encoding_map) - 1;

    while (min <= max)
    {
        n = (min+max)/2;

        c = wcsicmp(xml_encoding_map[n].name, name);
        if (!c)
            return xml_encoding_map[n].enc;

        if (c > 0)
            max = n-1;
        else
            min = n+1;
    }

    for (n = 0; n < ARRAY_SIZE(utf16); n++)
        if (!wcsicmp(utf16[n], name)) return XmlEncoding_UTF16;

    return XmlEncoding_Unknown;
}

/* What a document says about its encoding has to go with how it was read. */
static HRESULT check_declared_encoding(const WCHAR *name, UINT len, UINT cp)
{
    static const WCHAR *const ucs4[] = { L"UTF-32", L"UCS-4", L"ISO-10646-UCS-4" };
    const BOOL wide = cp == 1200 || cp == 1201;
    xml_encoding enc = parse_encoding_name(name, len);
    unsigned int i;

    if (len == 8 && !wcsnicmp(name, L"UTF-16BE", len)) return cp == 1201 ? S_OK : MX_E_ENCODINGSWITCH;
    for (i = 0; i < ARRAY_SIZE(ucs4); i++)
        if (len == wcslen(ucs4[i]) && !wcsnicmp(name, ucs4[i], len)) return cp == 12000 || cp == 12001 ? S_OK : MX_E_ENCODINGSWITCH;
    if (enc == XmlEncoding_Unknown) return MX_E_ENCODINGSIGNATURE;
    return (enc == XmlEncoding_UTF16) == wide ? S_OK : MX_E_ENCODINGSWITCH;
}

/* [81] EncName ::= [A-Za-z] ([A-Za-z0-9._] | '-')* */
static BOOL is_encoding_name(const WCHAR *name, UINT len)
{
    UINT i;

    for (i = 0; i < len; i++)
        if (!((name[i] >= 'A' && name[i] <= 'Z') || (name[i] >= 'a' && name[i] <= 'z') ||
                (i && ((name[i] >= '0' && name[i] <= '9') || name[i] == '.' || name[i] == '_' || name[i] == '-')))) return FALSE;
    return len != 0;
}

static HRESULT alloc_input_buffer(xmlreaderinput *input)
{
    input_buffer *buffer;
    HRESULT hr;

    input->buffer = NULL;

    buffer = readerinput_alloc(input, sizeof(*buffer));
    if (!buffer) return E_OUTOFMEMORY;

    buffer->input = input;
    buffer->code_page = ~0; /* code page is unknown at this point */
    hr = init_encoded_buffer(input, &buffer->utf16);
    if (hr != S_OK) {
        readerinput_free(input, buffer);
        return hr;
    }

    hr = init_encoded_buffer(input, &buffer->encoded);
    if (hr != S_OK) {
        free_encoded_buffer(input, &buffer->utf16);
        readerinput_free(input, buffer);
        return hr;
    }

    input->buffer = buffer;
    return S_OK;
}

static void free_input_buffer(input_buffer *buffer)
{
    free_encoded_buffer(buffer->input, &buffer->encoded);
    free_encoded_buffer(buffer->input, &buffer->utf16);
    readerinput_free(buffer->input, buffer);
}

static void readerinput_release_stream(xmlreaderinput *readerinput)
{
    if (readerinput->stream) {
        ISequentialStream_Release(readerinput->stream);
        readerinput->stream = NULL;
    }
}

/* Queries already stored interface for IStream/ISequentialStream.
   Interface supplied on creation will be overwritten */
static inline HRESULT readerinput_query_for_stream(xmlreaderinput *readerinput)
{
    HRESULT hr;

    readerinput_release_stream(readerinput);
    hr = IUnknown_QueryInterface(readerinput->input, &IID_IStream, (void**)&readerinput->stream);
    if (hr != S_OK)
        hr = IUnknown_QueryInterface(readerinput->input, &IID_ISequentialStream, (void**)&readerinput->stream);

    return hr;
}

/* [13] PubidChar ::= #x20 | #xD | #xA | [a-zA-Z0-9] | [-'()+,./:=?;!*#@$_%] */
BOOL is_pubchar(WCHAR ch)
{
    return (ch == ' ') ||
           (ch >= 'a' && ch <= 'z') ||
           (ch >= 'A' && ch <= 'Z') ||
           (ch >= '0' && ch <= '9') ||
           (ch >= '-' && ch <= ';') || /* '()*+,-./:; */
           (ch == '=') || (ch == '?') ||
           (ch == '@') || (ch == '!') ||
           (ch >= '#' && ch <= '%') || /* #$% */
           (ch == '_') || (ch == '\r') || (ch == '\n');
}

BOOL is_ncnamestartchar(WCHAR ch)
{
    return (ch >= 'A' && ch <= 'Z') ||
           (ch == '_') || (ch >= 'a' && ch <= 'z') ||
           (ch >= 0xc0   && ch <= 0xd6)   ||
           (ch >= 0xd8   && ch <= 0xf6)   ||
           (ch >= 0xf8   && ch <= 0x2ff)  ||
           (ch >= 0x370  && ch <= 0x37d)  ||
           (ch >= 0x37f  && ch <= 0x1fff) ||
           (ch >= 0x200c && ch <= 0x200d) ||
           (ch >= 0x2070 && ch <= 0x218f) ||
           (ch >= 0x2c00 && ch <= 0x2fef) ||
           (ch >= 0x3001 && ch <= 0xd7ff) ||
           (ch >= 0xd800 && ch <= 0xdbff) || /* high surrogate */
           (ch >= 0xdc00 && ch <= 0xdfff) || /* low surrogate */
           (ch >= 0xf900 && ch <= 0xfdcf) ||
           (ch >= 0xfdf0 && ch <= 0xfffd);
}

BOOL is_namestartchar(WCHAR ch)
{
    return is_ncnamestartchar(ch) || ch == ':';
}

/* [4 NS] NCName ::= Name - (Char* ':' Char*) */
BOOL is_ncnamechar(WCHAR ch)
{
    return (ch >= 'A' && ch <= 'Z') ||
           (ch == '_') || (ch >= 'a' && ch <= 'z') ||
           (ch == '-') || (ch == '.') ||
           (ch >= '0'    && ch <= '9')    ||
           (ch == 0xb7)                   ||
           (ch >= 0xc0   && ch <= 0xd6)   ||
           (ch >= 0xd8   && ch <= 0xf6)   ||
           (ch >= 0xf8   && ch <= 0x2ff)  ||
           (ch >= 0x300  && ch <= 0x36f)  ||
           (ch >= 0x370  && ch <= 0x37d)  ||
           (ch >= 0x37f  && ch <= 0x1fff) ||
           (ch >= 0x200c && ch <= 0x200d) ||
           (ch >= 0x203f && ch <= 0x2040) ||
           (ch >= 0x2070 && ch <= 0x218f) ||
           (ch >= 0x2c00 && ch <= 0x2fef) ||
           (ch >= 0x3001 && ch <= 0xd7ff) ||
           (ch >= 0xd800 && ch <= 0xdbff) || /* high surrogate */
           (ch >= 0xdc00 && ch <= 0xdfff) || /* low surrogate */
           (ch >= 0xf900 && ch <= 0xfdcf) ||
           (ch >= 0xfdf0 && ch <= 0xfffd);
}

BOOL is_namechar(WCHAR ch)
{
    return (ch == ':') || is_ncnamechar(ch);
}

static XmlNodeType reader_get_nodetype(const xmlreader *reader)
{
    /* When we're on attribute always return attribute type, container node type is kept.
       Note that container is not necessarily an element, and attribute doesn't mean it's
       an attribute in XML spec terms. */
    return reader->attr ? XmlNodeType_Attribute : reader->nodetype;
}

/* reads a chunk to raw buffer */
static HRESULT readerinput_growraw(xmlreaderinput *readerinput)
{
    encoded_buffer *buffer = &readerinput->buffer->encoded;
    ULONG len, read = 0;
    HRESULT hr;

    /* what is left over from the last conversion is less than one character, normally there is a lot of room */
    if (buffer->allocated - buffer->written < 0x100)
    {
        char *data = readerinput_realloc(readerinput, buffer->data, buffer->allocated * 2);
        if (!data) return E_OUTOFMEMORY;
        buffer->data = data;
        buffer->allocated *= 2;
    }

    len = (buffer->allocated - buffer->written) & ~3;
    hr = ISequentialStream_Read(readerinput->stream, buffer->data + buffer->written, len, &read);
    TRACE("written=%d, alloc=%d, requested=%ld, read=%ld, ret=%#lx\n", buffer->written, buffer->allocated, len, read, hr);
    if (FAILED(hr)) return hr;
    if (!read) return MX_E_INPUTEND;
    buffer->written += min(read, len);
    return S_OK;
}

/* grows UTF-16 buffer so it has at least 'length' WCHAR chars free on return, and room for a null */
static HRESULT readerinput_grow(xmlreaderinput *readerinput, unsigned int length)
{
    encoded_buffer *buffer = &readerinput->buffer->utf16;
    unsigned int size = buffer->written + (length + 2) * sizeof(WCHAR);

    if (buffer->allocated < size)
    {
        char *data;

        size = max(2 * buffer->allocated, size);
        if (!(data = readerinput_realloc(readerinput, buffer->data, size))) return E_OUTOFMEMORY;
        buffer->data = data;
        buffer->allocated = size;
    }
    return S_OK;
}

/* No character of a document; stands for bytes that are none in the encoding of the input, and for a null,
   so that a null in the converted text is always its end. */
#define BAD_CHAR 0xffff

/* Converts as many whole characters as there are. Returns the number of bytes used up. */
static unsigned int decode_utf8(const BYTE *src, unsigned int len, WCHAR *dst, unsigned int *count)
{
    static const unsigned int least[] = { 0, 0, 0x80, 0x800, 0x10000 };
    unsigned int i = 0, n = 0;

    while (i < len)
    {
        unsigned int c = src[i], k, size;

        if (c < 0x80)
        {
            dst[n++] = c ? c : BAD_CHAR;
            i++;
            continue;
        }

        size = c < 0xc2 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : c < 0xf5 ? 4 : 1;
        c &= 0xff >> (size + 1);
        for (k = 1; k < size && i + k < len; k++)
        {
            if ((src[i + k] & 0xc0) != 0x80) break;
            c = c << 6 | (src[i + k] & 0x3f);
        }
        if (k < size && i + k == len) break; /* the rest is still to come */

        if (size == 1 || k < size || c < least[size] || c > 0x10ffff || (c >= 0xd800 && c < 0xe000))
            dst[n++] = BAD_CHAR;
        else if (c >= 0x10000)
        {
            dst[n++] = 0xd800 + ((c - 0x10000) >> 10);
            dst[n++] = 0xdc00 + (c & 0x3ff);
        }
        else
            dst[n++] = c;
        i += k;
    }

    *count = n;
    return i;
}

static HRESULT decode(UINT cp, const BYTE *src, unsigned int len, WCHAR *dst, unsigned int *used, unsigned int *count)
{
    unsigned int i, n = 0, c;

    switch (cp)
    {
    case CP_UTF8:
        *used = decode_utf8(src, len, dst, count);
        return S_OK;
    case 1200:
    case 1201: /* the other byte order */
        for (i = 0; i + 1 < len; i += 2)
        {
            c = cp == 1200 ? src[i] | src[i + 1] << 8 : src[i] << 8 | src[i + 1];
            dst[n++] = c ? c : BAD_CHAR;
        }
        break;
    case 12000:
    case 12001:
        for (i = 0; i + 3 < len; i += 4)
        {
            c = cp == 12000 ? src[i] | src[i + 1] << 8 | src[i + 2] << 16 | (UINT)src[i + 3] << 24 :
                    (UINT)src[i] << 24 | src[i + 1] << 16 | src[i + 2] << 8 | src[i + 3];
            if (!c || c > 0x10ffff || (c >= 0xd800 && c < 0xe000)) dst[n++] = BAD_CHAR;
            else if (c >= 0x10000)
            {
                dst[n++] = 0xd800 + ((c - 0x10000) >> 10);
                dst[n++] = 0xdc00 + (c & 0x3ff);
            }
            else dst[n++] = c;
        }
        break;
    case 20127:
        for (i = 0; i < len; i++) dst[n++] = (src[i] & 0x7f) ? src[i] & 0x7f : BAD_CHAR;
        break;
    default: /* one byte for each character */
        i = len;
        if (len && !(n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, (const char *)src, len, dst, len)))
            return HRESULT_FROM_WIN32(GetLastError());
        for (c = 0; c < n; c++) if (!dst[c]) dst[c] = BAD_CHAR;
        break;
    }

    *used = i;
    *count = n;
    return S_OK;
}

/* Line ends are one character, however they are written. */
static unsigned int normalize_line_ends(encoded_buffer *buffer, WCHAR *str, unsigned int count)
{
    unsigned int i, n = 0;

    for (i = 0; i < count; i++)
    {
        if (str[i] == '\n' && buffer->prev_cr)
        {
            buffer->prev_cr = FALSE;
            continue;
        }
        buffer->prev_cr = str[i] == '\r';
        str[n++] = buffer->prev_cr ? '\n' : str[i];
    }
    return n;
}

/* Appends what the raw buffer holds to the UTF-16 one. */
static HRESULT readerinput_convert(xmlreaderinput *readerinput)
{
    encoded_buffer *src = &readerinput->buffer->encoded, *dst = &readerinput->buffer->utf16;
    unsigned int len = src->written - src->cur, used, count;
    WCHAR *ptr;
    HRESULT hr;

    /* no encoding has more characters than bytes */
    if (FAILED(hr = readerinput_grow(readerinput, len))) return hr;
    ptr = (WCHAR *)(dst->data + dst->written);
    if (FAILED(hr = decode(readerinput->buffer->code_page, (const BYTE *)src->data + src->cur, len, ptr, &used, &count)))
        return hr;
    count = normalize_line_ends(dst, ptr, count);
    dst->written += count * sizeof(WCHAR);
    ptr[count] = 0;

    src->written = len - used;
    memmove(src->data, src->data + src->cur + used, src->written);
    src->cur = 0;
    return S_OK;
}

/* At least one more character of the document; MX_E_INPUTEND if there is none. */
static HRESULT readerinput_more(xmlreaderinput *readerinput)
{
    encoded_buffer *dst = &readerinput->buffer->utf16;
    const unsigned int had = dst->written;
    HRESULT hr;

    do
    {
        if (FAILED(hr = readerinput_growraw(readerinput)))
        {
            /* a piece of a character is left */
            if (hr == MX_E_INPUTEND && readerinput->buffer->encoded.written) hr = MX_E_ENCODINGSIGNATURE;
            return hr;
        }
        if (FAILED(hr = readerinput_convert(readerinput))) return hr;
    }
    while (dst->written == had);

    return S_OK;
}

/* The declaration names the encoding everything that follows is in. All bytes of it have to be there. */
static HRESULT readerinput_get_declaration(xmlreaderinput *readerinput, unsigned int width)
{
    static const char start[] = {'<','?','x','m','l'};
    encoded_buffer *buffer = &readerinput->buffer->encoded;
    HRESULT hr;

    for (;;)
    {
        const char *data = buffer->data + buffer->cur;
        const unsigned int count = (buffer->written - buffer->cur) / width;
        unsigned int i;

        for (i = 0; i < count && i < ARRAY_SIZE(start); i++)
            if (data[i * width] != start[i]) return S_OK;
        for (; i < count; i++)
            if (data[i * width] == '>') return S_OK;
        if (FAILED(hr = readerinput_growraw(readerinput))) return hr == MX_E_INPUTEND ? S_OK : hr;
    }
}

static UINT readerinput_get_declared_codepage(xmlreaderinput *readerinput)
{
    encoded_buffer *buffer = &readerinput->buffer->encoded;
    const char *ptr = buffer->data + buffer->cur, *end = buffer->data + buffer->written;
    WCHAR name[32];
    unsigned int len = 0;
    xml_encoding enc;
    char quote;

    if (end - ptr < 6 || memcmp(ptr, "<?xml", 5)) return 0;
    for (;; ptr++)
    {
        if (end - ptr < 10 || *ptr == '>') return 0;
        if (is_wchar_space(*ptr) && !memcmp(ptr + 1, "encoding", 8)) break;
    }
    for (ptr += 9; ptr < end && is_wchar_space(*ptr); ptr++) ;
    if (ptr == end || *ptr++ != '=') return 0;
    for (; ptr < end && is_wchar_space(*ptr); ptr++) ;
    if (ptr == end || ((quote = *ptr++) != '"' && quote != '\'')) return 0;
    while (ptr < end && *ptr != quote && len < ARRAY_SIZE(name) - 1) name[len++] = *ptr++;
    name[len] = 0;
    enc = parse_encoding_name(name, -1);
    return enc == XmlEncoding_Unknown || enc == XmlEncoding_UTF16 ? 0 : xml_encoding_map[enc].cp;
}

/* The first bytes tell the encoding: a mark, or how the '<' looks. */
static HRESULT readerinput_detect_encoding(xmlreaderinput *readerinput)
{
    static const struct { BYTE bytes[4]; unsigned int len, skip; UINT cp; } marks[] =
    {
        { { 0xef, 0xbb, 0xbf }, 3, 3, CP_UTF8 },
        { { 0xff, 0xfe }, 2, 2, 1200 },
        { { 0xfe, 0xff }, 2, 2, 1201 },
        { { '<', 0, 0, 0 }, 4, 0, 12000 },
        { { 0, 0, 0, '<' }, 4, 0, 12001 },
        { { '<', 0 }, 2, 0, 1200 },
        { { 0, '<' }, 2, 0, 1201 },
    };
    encoded_buffer *buffer = &readerinput->buffer->encoded;
    UINT cp = 0, declared;
    unsigned int i;
    HRESULT hr;

    if (readerinput->encoding != XmlEncoding_Unknown) get_code_page(readerinput->encoding, &cp);

    while (buffer->written < 6)
        if (FAILED(hr = readerinput_growraw(readerinput)))
        {
            if (hr == MX_E_INPUTEND) break;
            return hr;
        }

    buffer->cur = 0;
    for (i = 0; i < ARRAY_SIZE(marks); i++)
    {
        if (buffer->written < marks[i].len || memcmp(buffer->data, marks[i].bytes, marks[i].len)) continue;
        if (cp && cp != marks[i].cp) break; /* the caller knows better */
        cp = marks[i].cp;
        buffer->cur = marks[i].skip;
        break;
    }

    if (!cp || cp == CP_UTF8)
    {
        if (FAILED(hr = readerinput_get_declaration(readerinput, 1))) return hr;
        if (!cp && (declared = readerinput_get_declared_codepage(readerinput))) cp = declared;
        else cp = CP_UTF8;
    }

    TRACE("code page %u\n", cp);
    readerinput->buffer->code_page = cp;
    return readerinput_convert(readerinput);
}

/* shrinks parsed data a buffer begins with */
static void reader_shrink(xmlreader *reader)
{
    encoded_buffer *buffer = &reader->input->buffer->utf16;

    /* avoid to move too often using threshold shrink length */
    if (buffer->cur*sizeof(WCHAR) > buffer->written / 2)
    {
        buffer->written -= buffer->cur*sizeof(WCHAR);
        memmove(buffer->data, (WCHAR*)buffer->data + buffer->cur, buffer->written);
        buffer->cur = 0;
        *(WCHAR*)&buffer->data[buffer->written] = 0;
    }
}

/* A place in the document. Tags are read with one of these: if the stream has nothing more for now
   (E_PENDING) the reader itself has not moved, and the next attempt begins at the '<' again. */
struct cursor
{
    UINT at; /* in the UTF-16 buffer */
    struct reader_position position;
};

static struct cursor reader_get_cursor(const xmlreader *reader)
{
    struct cursor c = { reader->input->buffer->utf16.cur, reader->position };
    return c;
}

static void reader_set_cursor(xmlreader *reader, const struct cursor *c)
{
    reader->input->buffer->utf16.cur = c->at;
    reader->position = c->position;
}

/* The character n places behind the cursor. Null if there is none, input->status says why. The stream
   is not asked again then: not at all after its end, and not before the next call of the reader if it
   had nothing for now. */
static WCHAR look(xmlreader *reader, const struct cursor *c, unsigned int n)
{
    encoded_buffer *buffer = &reader->input->buffer->utf16;

    while (c->at + n >= buffer->written / sizeof(WCHAR))
    {
        if (reader->input->status) return 0;
        if (reader->available_only)
        {
            reader->input->status = S_FALSE;
            return 0;
        }
        if (FAILED(reader->input->status = readerinput_more(reader->input))) return 0;
    }
    return ((const WCHAR *)buffer->data)[c->at + n];
}

static void step(xmlreader *reader, struct cursor *c, unsigned int n)
{
    const WCHAR *ptr = reader_get_ptr2(reader, c->at);

    c->at += n;
    while (n--)
    {
        if (*ptr++ == '\n')
        {
            c->position.line_number++;
            c->position.line_position = 1;
        }
        else c->position.line_position++;
    }
}

/* What went wrong at the cursor: the document is not what it should be, or it ends here, or its input failed. */
static HRESULT parse_error(xmlreader *reader, const struct cursor *c, unsigned int n, HRESULT wrong, HRESULT at_end)
{
    if (c->at + n < reader->input->buffer->utf16.written / sizeof(WCHAR)) return wrong;
    return reader->input->status == MX_E_INPUTEND ? at_end : reader->input->status;
}

/* 1: the characters are there, 0: others are, or the document ends before (*hr says so) */
static BOOL look_for(xmlreader *reader, const struct cursor *c, const char *str, HRESULT *hr)
{
    unsigned int i;

    *hr = S_OK;
    for (i = 0; str[i]; i++)
    {
        const WCHAR ch = look(reader, c, i);
        if (!ch) *hr = reader->input->status;
        if (ch != (BYTE)str[i]) return FALSE;
    }
    return TRUE;
}

static BOOL skip_spaces(xmlreader *reader, struct cursor *c)
{
    BOOL ret = FALSE;

    while (is_wchar_space(look(reader, c, 0)))
    {
        step(reader, c, 1);
        ret = TRUE;
    }
    return ret;
}

/* [7 NS] QName ::= PrefixedName | UnprefixedName, [4 NS] NCName. 'colon' is the error for one where none may be. */
static HRESULT parse_name(xmlreader *reader, struct cursor *c, BOOL qualified, HRESULT wrong, HRESULT colon,
        strval *prefix, strval *local, strval *qname)
{
    const struct cursor start = *c;
    UINT name = c->at;
    WCHAR ch;

    reader_init_strvalue(0, 0, prefix);
    if (!is_ncnamestartchar(look(reader, c, 0))) return parse_error(reader, c, 0, wrong, wrong);
    for (;;)
    {
        do step(reader, c, 1);
        while (is_ncnamechar(ch = look(reader, c, 0)));

        if (!ch)
        {
            HRESULT hr = parse_error(reader, c, 0, wrong, wrong);
            *c = start;
            return hr;
        }
        if (ch != ':') break;
        if (!qualified || prefix->len) return colon;

        reader_init_strvalue(name, c->at - name, prefix);
        step(reader, c, 1);
        name = c->at;
        if (!is_ncnamestartchar(look(reader, c, 0))) return parse_error(reader, c, 0, WC_E_NAME, WC_E_NAME);
    }

    reader_init_strvalue(name, c->at - name, local);
    reader_init_strvalue(start.at, c->at - start.at, qname);
    return S_OK;
}

static BOOL name_is(const xmlreader *reader, const strval *name, const char *str)
{
    const WCHAR *ptr = reader_get_strptr(reader, name);
    UINT i;

    for (i = 0; i < name->len; i++) if (ptr[i] != (BYTE)str[i]) return FALSE;
    return !str[i];
}

/* a string that grows */
static HRESULT append_text(xmlreader *reader, strval *str, const WCHAR *text, UINT len)
{
    /* 'start' is the room there is */
    if (!str->str || str->len + len >= str->start)
    {
        const UINT size = max(64, max(str->len + len + 1, 2 * str->start));
        WCHAR *ptr = m_realloc(reader->imalloc, str->str, size * sizeof(WCHAR));

        if (!ptr) return E_OUTOFMEMORY;
        str->str = ptr;
        str->start = size;
    }
    memcpy(str->str + str->len, text, len * sizeof(WCHAR));
    str->len += len;
    str->str[str->len] = 0;
    return S_OK;
}

/* [66] CharRef ::= '&#' [0-9]+ ';' | '&#x' [0-9a-fA-F]+ ';'
   [67] Reference ::= EntityRef | CharRef
   [68] EntityRef ::= '&' Name ';' */
static HRESULT parse_reference(xmlreader *reader, struct cursor *c, BOOL in_value, WCHAR *out, UINT *count)
{
    static const struct { const char *name; WCHAR ch; } entities[] =
        { { "lt", '<' }, { "gt", '>' }, { "amp", '&' }, { "apos", '\'' }, { "quot", '"' } };
#define AT_END(hr) (in_value ? MX_E_INPUTEND : (hr))
    struct cursor start;
    unsigned int i;
    WCHAR ch;

    step(reader, c, 1);
    if (look(reader, c, 0) == '#')
    {
        unsigned int value = 0, base = 10;

        step(reader, c, 1);
        if (look(reader, c, 0) == 'x')
        {
            base = 16;
            step(reader, c, 1);
        }
        start = *c;
        for (;;)
        {
            unsigned int digit;

            ch = look(reader, c, 0);
            digit = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : 16;
            if (digit >= base) break;
            if (value < 0x110000) value = value * base + digit;
            step(reader, c, 1);
        }
        if (ch != ';')
            return parse_error(reader, c, 0, WC_E_SEMICOLON, AT_END(c->at == start.at && base == 10 ? WC_E_DIGIT : WC_E_SEMICOLON));
        if (value >= 0x110000 || (value < 0x10000 && (!is_char(value) || (value >= 0xd800 && value < 0xe000))))
        {
            *c = start;
            return WC_E_XMLCHARACTER;
        }
        step(reader, c, 1);
        if (value >= 0x10000)
        {
            out[0] = 0xd800 + ((value - 0x10000) >> 10);
            out[1] = 0xdc00 + (value & 0x3ff);
            *count = 2;
        }
        else
        {
            out[0] = value;
            *count = 1;
        }
        return S_OK;
    }

    start = *c;
    if (!is_ncnamestartchar(look(reader, c, 0))) return parse_error(reader, c, 0, WC_E_NAMECHARACTER, AT_END(WC_E_NAMECHARACTER));
    while (is_ncnamechar(ch = look(reader, c, 0))) step(reader, c, 1);
    if (!ch)
    {
        HRESULT hr = parse_error(reader, c, 0, WC_E_NAMECHARACTER, AT_END(WC_E_NAMECHARACTER));
        *c = start;
        return hr;
    }
    if (ch != ';') return WC_E_SEMICOLON;

    for (i = 0; i < ARRAY_SIZE(entities); i++)
    {
        strval name;

        reader_init_strvalue(start.at, c->at - start.at, &name);
        if (!name_is(reader, &name, entities[i].name)) continue;
        step(reader, c, 1);
        out[0] = entities[i].ch;
        *count = 1;
        return S_OK;
    }

    *c = start;
    return WC_E_UNDECLAREDENTITY;
#undef AT_END
}

/* [10 NS] AttValue ::= '"' ([^<&"] | Reference)* '"' | "'" ([^<&'] | Reference)* "'" */
static HRESULT parse_attribute_value(xmlreader *reader, struct cursor *c, strval *value)
{
    const WCHAR quote = look(reader, c, 0);
    struct cursor start;
    HRESULT hr;

    if (quote != '"' && quote != '\'') return parse_error(reader, c, 0, WC_E_QUOTE, WC_E_QUOTE);
    step(reader, c, 1);
    start = *c;
    if (FAILED(hr = append_text(reader, value, L"", 0))) return hr;

    for (;;)
    {
        const UINT from = c->at;
        WCHAR ch, chars[2];
        UINT count;

        while ((ch = look(reader, c, 0)) != quote && ch != '<' && ch != '&' && !is_wchar_space(ch) && is_char(ch)) step(reader, c, 1);
        if (c->at != from && FAILED(hr = append_text(reader, value, reader_get_ptr2(reader, from), c->at - from))) return hr;

        if (ch == quote)
        {
            step(reader, c, 1);
            return S_OK;
        }
        if (is_wchar_space(ch))
        {
            step(reader, c, 1);
            chars[0] = ' ';
            count = 1;
        }
        else if (ch == '&')
        {
            hr = parse_reference(reader, c, TRUE, chars, &count);
        }
        else hr = parse_error(reader, c, 0, ch == '<' ? WC_E_LESSTHAN : WC_E_XMLCHARACTER, MX_E_INPUTEND);

        if (FAILED(hr))
        {
            if (hr == MX_E_INPUTEND) *c = start;
            return hr;
        }

        if (FAILED(hr = append_text(reader, value, chars, count))) return hr;
    }
}

/* Attributes and namespaces of a tag that is not complete yet */
static void reader_drop_tag(xmlreader *reader)
{
    struct ns *ns, *ns2;

    reader_clear_attrs(reader);
    LIST_FOR_EACH_ENTRY_SAFE(ns, ns2, &reader->ns, struct ns, entry)
    {
        if (ns->element) break;
        list_remove(&ns->entry);
        reader_free_strvalued(reader, &ns->prefix);
        reader_free_strvalued(reader, &ns->uri);
        reader_free(reader, ns);
    }
    LIST_FOR_EACH_ENTRY_SAFE(ns, ns2, &reader->nsdef, struct ns, entry)
    {
        if (ns->element) break;
        list_remove(&ns->entry);
        reader_free_strvalued(reader, &ns->uri);
        reader_free(reader, ns);
    }
}

static HRESULT check_namespace_definition(xmlreader *reader, const strval *prefix, const strval *uri, BOOL is_default)
{
    static const char xml_uri[] = "http://www.w3.org/XML/1998/namespace", xmlns_uri[] = "http://www.w3.org/2000/xmlns/";
    const BOOL is_xml = name_is(reader, uri, xml_uri);

    if (!is_default)
    {
        if (name_is(reader, prefix, "xmlns")) return NC_E_XMLNSPREFIXRESERVED;
        if (name_is(reader, prefix, "xml")) return is_xml ? S_OK : NC_E_XMLPREFIXRESERVED;
        if (!uri->len) return NC_E_EMPTYURI;
    }
    if (is_xml) return NC_E_XMLURIRESERVED;
    if (name_is(reader, uri, xmlns_uri)) return NC_E_XMLNSURIRESERVED;
    return S_OK;
}

/* [1  NS] NSAttName ::= PrefixedAttName | DefaultAttName
   [2  NS] PrefixedAttName ::= 'xmlns:' NCName
   [3  NS] DefaultAttName  ::= 'xmlns'
   [15 NS] Attribute ::= NSAttName Eq AttValue | QName Eq AttValue */
static HRESULT parse_attribute(xmlreader *reader, struct cursor *c)
{
    const struct reader_position position = c->position;
    strval prefix, local, qname, value = { 0 };
    unsigned int flags = 0;
    HRESULT hr;

    if (FAILED(hr = parse_name(reader, c, TRUE, NC_E_QNAMECHARACTER, NC_E_QNAMECOLON, &prefix, &local, &qname))) return hr;
    skip_spaces(reader, c);
    if (look(reader, c, 0) != '=') return parse_error(reader, c, 0, WC_E_EQUAL, WC_E_EQUAL);
    step(reader, c, 1);
    skip_spaces(reader, c);

    if (SUCCEEDED(hr = parse_attribute_value(reader, c, &value)))
    {
        if (name_is(reader, &prefix, "xmlns")) flags = ATTRIBUTE_NS_DEFINITION;
        else if (name_is(reader, &qname, "xmlns")) flags = ATTRIBUTE_DEFAULT_NS_DEFINITION;

        if (flags)
        {
            if (SUCCEEDED(hr = check_namespace_definition(reader, &local, &value, flags & ATTRIBUTE_DEFAULT_NS_DEFINITION)))
                hr = reader_push_ns(reader, &local, &value, !!(flags & ATTRIBUTE_DEFAULT_NS_DEFINITION));
        }
        else if (name_is(reader, &qname, "xml:space") && !name_is(reader, &value, "default") && !name_is(reader, &value, "preserve"))
            hr = WC_E_INVALIDXMLSPACE;
    }
    if (SUCCEEDED(hr)) hr = reader_add_attr(reader, &prefix, &local, &qname, &value, &position, flags);
    reader_free(reader, value.str);
    return hr;
}

/* What can only be said when all attributes are known. */
static HRESULT check_attributes(xmlreader *reader, const strval *prefix)
{
    struct attribute *attr, *other;

    if (prefix->len && !name_is(reader, prefix, "xml") && !name_is(reader, prefix, "xmlns") && !reader_lookup_ns(reader, prefix))
        return NC_E_UNDECLAREDPREFIX;
    LIST_FOR_EACH_ENTRY(attr, &reader->attrs, struct attribute, entry)
        if (attr->prefix.len && !(attr->flags & ATTRIBUTE_NS_DEFINITION) && !name_is(reader, &attr->prefix, "xml") && !reader_lookup_ns(reader, &attr->prefix))
            return NC_E_UNDECLAREDPREFIX;

    if (reader->attr_count < 2) return S_OK;
    LIST_FOR_EACH_ENTRY(attr, &reader->attrs, struct attribute, entry)
    {
        struct ns *ns = attr->prefix.len && !(attr->flags & ATTRIBUTE_NS_DEFINITION) ? reader_lookup_ns(reader, &attr->prefix) : NULL, *ns2;

        for (other = LIST_ENTRY(attr->entry.next, struct attribute, entry); &other->entry != &reader->attrs;
                other = LIST_ENTRY(other->entry.next, struct attribute, entry))
        {
            if (strval_eq(reader, &attr->qname, &other->qname)) return WC_E_UNIQUEATTRIBUTE;
            if (!ns || !other->prefix.len || !strval_eq(reader, &attr->localname, &other->localname)) continue;
            if ((other->flags & ATTRIBUTE_NS_DEFINITION) || !(ns2 = reader_lookup_ns(reader, &other->prefix))) continue;
            if (strval_eq(reader, &ns->uri, &ns2->uri)) return WC_E_UNIQUEATTRIBUTE;
        }
    }
    return S_OK;
}

/* [12 NS] STag ::= '<' QName (S Attribute)* S? '>'
   [14 NS] EmptyElemTag ::= '<' QName (S Attribute)* S? '/>'
   The cursor is behind the '<'. */
static HRESULT parse_start_tag(xmlreader *reader, struct cursor *c)
{
    const struct reader_position position = c->position;
    strval prefix, local, qname;
    HRESULT hr;

    if (FAILED(hr = parse_name(reader, c, TRUE, NC_E_QNAMECHARACTER, NC_E_QNAMECOLON, &prefix, &local, &qname))) return hr;
    for (;;)
    {
        const BOOL spaces = skip_spaces(reader, c);
        const WCHAR ch = look(reader, c, 0);

        if (ch == '>')
        {
            step(reader, c, 1);
            reader->is_empty_element = FALSE;
            break;
        }
        if (ch == '/')
        {
            if (look(reader, c, 1) != '>')
            {
                hr = parse_error(reader, c, 1, WC_E_GREATERTHAN, WC_E_GREATERTHAN);
                if (!spaces) step(reader, c, 1);
                return hr;
            }
            step(reader, c, 2);
            reader->is_empty_element = TRUE;
            break;
        }
        if (!ch) return parse_error(reader, c, 0, MX_E_INPUTEND, MX_E_INPUTEND);
        if (!spaces) return is_ncnamestartchar(ch) || ch == ':' ? WC_E_WHITESPACE : NC_E_QNAMECHARACTER;
        if (FAILED(hr = parse_attribute(reader, c))) return hr;
    }

    if (FAILED(hr = check_attributes(reader, &prefix))) return hr;

    if (reader->is_empty_element)
    {
        struct element *element = &reader->empty_element;

        reader_free_strvalued(reader, &element->prefix);
        reader_free_strvalued(reader, &element->qname);
        reader_free_strvalued(reader, &element->localname);
        if (FAILED(hr = reader_strvaldup(reader, &prefix, &element->prefix)) || FAILED(hr = reader_strvaldup(reader, &qname, &element->qname)) ||
                FAILED(hr = reader_strvaldup(reader, &local, &element->localname))) return hr;
        element->position = position;
        reader_mark_ns_nodes(reader, element);
    }
    else if (FAILED(hr = reader_push_element(reader, &prefix, &local, &qname, &position))) return hr;

    /* a root without content is followed by Misc only */
    reader->instate = list_empty(&reader->elements) ? XmlReadInState_MiscEnd : XmlReadInState_Content;
    reader->nodetype = XmlNodeType_Element;
    reader_set_strvalue(reader, StringValue_Prefix, &prefix);
    reader_set_strvalue(reader, StringValue_QualifiedName, &qname);
    return S_OK;
}

/* [13 NS] ETag ::= '</' QName S? '>'. The cursor is behind the '</'. */
static HRESULT parse_end_tag(xmlreader *reader, struct cursor *c)
{
    struct element *element = LIST_ENTRY(list_head(&reader->elements), struct element, entry);
    const struct cursor start = *c;
    strval prefix, local, qname;
    HRESULT hr;

    if (FAILED(hr = parse_name(reader, c, TRUE, NC_E_QNAMECHARACTER, NC_E_QNAMECOLON, &prefix, &local, &qname))) return hr;
    if (!strval_eq(reader, &element->qname, &qname))
    {
        *c = start;
        return WC_E_ELEMENTMATCH;
    }
    skip_spaces(reader, c);
    if (look(reader, c, 0) != '>') return parse_error(reader, c, 0, WC_E_GREATERTHAN, WC_E_GREATERTHAN);
    step(reader, c, 1);

    /* update position stored for start tag, we won't be using it */
    element->position = start.position;
    reader->nodetype = XmlNodeType_EndElement;
    reader->is_empty_element = FALSE;
    reader_set_strvalue(reader, StringValue_Prefix, &prefix);
    return S_OK;
}

/* name="value" of the declaration */
static HRESULT parse_declaration_item(xmlreader *reader, struct cursor *c, const char *name, strval *value, struct cursor *start)
{
    const struct cursor item = *c;
    struct reader_position position = c->position;
    strval local;
    HRESULT hr;
    WCHAR quote;

    if (!look_for(reader, c, name, &hr))
        return !hr ? S_FALSE : hr == MX_E_INPUTEND ? WC_E_XMLDECL : hr;
    step(reader, c, strlen(name));
    reader_init_strvalue(item.at, c->at - item.at, &local);
    skip_spaces(reader, c);
    if (look(reader, c, 0) != '=') return parse_error(reader, c, 0, WC_E_EQUAL, WC_E_XMLDECL);
    step(reader, c, 1);
    skip_spaces(reader, c);
    quote = look(reader, c, 0);
    if (quote != '"' && quote != '\'') return parse_error(reader, c, 0, WC_E_QUOTE, WC_E_XMLDECL);
    step(reader, c, 1);
    *start = *c;
    while (look(reader, c, 0) && look(reader, c, 0) != quote && look(reader, c, 0) != '>') step(reader, c, 1);
    reader_init_strvalue(start->at, c->at - start->at, value);
    if (look(reader, c, 0) != quote) return parse_error(reader, c, 0, WC_E_QUOTE, WC_E_XMLDECL);
    step(reader, c, 1);
    return reader_add_attr(reader, NULL, &local, NULL, value, &position, 0);
}

/* [23] XMLDecl ::= '<?xml' VersionInfo EncodingDecl? SDDecl? S? '?>'. S_FALSE if there is none. */
static HRESULT parse_xml_declaration(xmlreader *reader, struct cursor *c)
{
    struct cursor start = *c, value_start;
    HRESULT hr, encoding_error = S_OK;
    BOOL spaces;
    strval value;

    if (!look_for(reader, c, "<?xml", &hr)) return hr && hr != MX_E_INPUTEND ? hr : S_FALSE;
    if (!is_wchar_space(look(reader, c, 5))) return parse_error(reader, c, 5, S_FALSE, S_FALSE);
    step(reader, &start, 2);
    step(reader, c, 6);
    skip_spaces(reader, c);

    if ((hr = parse_declaration_item(reader, c, "version", &value, &value_start))) return hr == S_FALSE ? WC_E_XMLDECL : hr;
    if (!name_is(reader, &value, "1.0"))
    {
        *c = value_start;
        return WC_E_XMLDECL;
    }

    spaces = skip_spaces(reader, c);
    if (spaces)
    {
        if (FAILED(hr = parse_declaration_item(reader, c, "encoding", &value, &value_start))) return hr;
        if (hr == S_OK)
        {
            const WCHAR *name = reader_get_strptr(reader, &value);

            if (!is_encoding_name(name, value.len))
            {
                *c = value_start;
                return WC_E_ENCNAME;
            }
            /* the caller may know better than the document */
            encoding_error = check_declared_encoding(name, value.len, reader->input->buffer->code_page);
            if (encoding_error == MX_E_ENCODINGSWITCH && reader->input->encoding != XmlEncoding_Unknown) encoding_error = S_OK;
            spaces = skip_spaces(reader, c);
        }
    }
    if (spaces)
    {
        if (FAILED(hr = parse_declaration_item(reader, c, "standalone", &value, &value_start))) return hr;
        if (hr == S_OK)
        {
            if (!name_is(reader, &value, "yes") && !name_is(reader, &value, "no"))
            {
                *c = value_start;
                return WC_E_XMLDECL;
            }
            skip_spaces(reader, c);
        }
    }
    if (!look_for(reader, c, "?>", &hr)) return !hr || hr == MX_E_INPUTEND ? WC_E_XMLDECL : hr;
    step(reader, c, 2);
    if (encoding_error) return encoding_error;

    reader->nodetype = XmlNodeType_XmlDeclaration;
    reader->empty_element.position = start.position;
    reader_set_strvalue(reader, StringValue_LocalName, &strval_xml);
    reader_set_strvalue(reader, StringValue_QualifiedName, &strval_xml);
    return S_OK;
}

/* [11] SystemLiteral, [12] PubidLiteral */
static HRESULT parse_literal(xmlreader *reader, struct cursor *c, BOOL is_public, strval *value)
{
    const WCHAR quote = look(reader, c, 0);
    UINT start;

    if (quote != '"' && quote != '\'') return parse_error(reader, c, 0, WC_E_QUOTE, WC_E_QUOTE);
    step(reader, c, 1);
    start = c->at;
    while (look(reader, c, 0) != quote)
    {
        const WCHAR ch = look(reader, c, 0);
        if (!ch || (is_public ? !is_pubchar(ch) : !is_char(ch))) return parse_error(reader, c, 0, is_public ? WC_E_PUBLICID : WC_E_XMLCHARACTER, MX_E_INPUTEND);
        step(reader, c, 1);
    }
    reader_init_strvalue(start, c->at - start, value);
    step(reader, c, 1);
    return S_OK;
}

/* The declarations between '[' and ']' are skipped. */
static HRESULT skip_internal_subset(xmlreader *reader, struct cursor *c)
{
    const UINT start = c->at;
    WCHAR quote = 0, ch;
    HRESULT hr;

    FIXME("declarations are ignored\n");
    for (;;)
    {
        if (!(ch = look(reader, c, 0))) return parse_error(reader, c, 0, MX_E_INPUTEND, MX_E_INPUTEND);
        if (quote)
        {
            if (ch == quote) quote = 0;
        }
        else if (ch == '"' || ch == '\'') quote = ch;
        else if (ch == '<' && look_for(reader, c, "<!--", &hr))
        {
            step(reader, c, 4);
            while (!look_for(reader, c, "-->", &hr)) if (hr) return hr; else step(reader, c, 1);
            step(reader, c, 2);
        }
        else if (ch == '<' && look_for(reader, c, "<?", &hr))
        {
            step(reader, c, 2);
            while (!look_for(reader, c, "?>", &hr)) if (hr) return hr; else step(reader, c, 1);
            step(reader, c, 1);
        }
        else if (ch == ']')
        {
            /* the text is the value of the node */
            hr = append_text(reader, &reader->body, reader_get_ptr2(reader, start), c->at - start);
            step(reader, c, 1);
            return hr;
        }
        step(reader, c, 1);
    }
}

/* [28] doctypedecl ::= '<!DOCTYPE' S Name (S ExternalID)? S? ('[' intSubset ']' S?)? '>'
   [75] ExternalID ::= 'SYSTEM' S SystemLiteral | 'PUBLIC' S PubidLiteral S SystemLiteral
   The cursor is behind the '<!'. */
static HRESULT parse_doctype(xmlreader *reader, struct cursor *c)
{
    static WCHAR systemW[] = L"SYSTEM", publicW[] = L"PUBLIC";
    struct cursor start;
    strval prefix, local, name, id, value;
    HRESULT hr;

    /* DTD processing is not allowed by default */
    if (reader->dtdmode == DtdProcessing_Prohibit) return WC_E_DTDPROHIBITED;

    step(reader, c, 7);
    if (!skip_spaces(reader, c)) return parse_error(reader, c, 0, WC_E_WHITESPACE, MX_E_INPUTEND);
    start = *c;
    if (FAILED(hr = parse_name(reader, c, TRUE, WC_E_DECLDOCTYPE, NC_E_QNAMECOLON, &prefix, &local, &name)))
    {
        while (hr == WC_E_DECLDOCTYPE && is_ncnamechar(look(reader, c, 0))) step(reader, c, 1);
        return hr == WC_E_DECLDOCTYPE && !look(reader, c, 0) ? parse_error(reader, c, 0, WC_E_SYNTAX, WC_E_SYNTAX) : hr;
    }
    skip_spaces(reader, c);

    if (look_for(reader, c, "PUBLIC", &hr) || (!hr && look_for(reader, c, "SYSTEM", &hr)))
    {
        const struct reader_position position = c->position;
        const BOOL is_public = look(reader, c, 0) == 'P';

        step(reader, c, 6);
        if (!skip_spaces(reader, c)) return parse_error(reader, c, 0, WC_E_WHITESPACE, MX_E_INPUTEND);
        if (is_public)
        {
            if (FAILED(hr = parse_literal(reader, c, TRUE, &value))) return hr;
            reader_init_cstrvalue(publicW, lstrlenW(publicW), &id);
            if (FAILED(hr = reader_add_attr(reader, NULL, &id, NULL, &value, &position, 0))) return hr;
            skip_spaces(reader, c);
        }
        {
            if (FAILED(hr = parse_literal(reader, c, FALSE, &value))) return hr;
            reader_init_cstrvalue(systemW, lstrlenW(systemW), &id);
            if (FAILED(hr = reader_add_attr(reader, NULL, &id, NULL, &value, &position, 0))) return hr;
        }
        skip_spaces(reader, c);
    }
    else if (hr) return hr;

    if (look(reader, c, 0) == '[')
    {
        step(reader, c, 1);
        if (FAILED(hr = skip_internal_subset(reader, c))) return hr;
        skip_spaces(reader, c);
    }
    if (look(reader, c, 0) != '>') return parse_error(reader, c, 0, WC_E_GREATERTHAN, MX_E_INPUTEND);
    step(reader, c, 1);

    reader->nodetype = XmlNodeType_DocumentType;
    reader->empty_element.position = start.position;
    reader_set_strvalue(reader, StringValue_LocalName, &name);
    reader_set_strvalue(reader, StringValue_QualifiedName, &name);
    return S_OK;
}

/* The text of comments, processing instructions, CDATA sections and of character data. The reader stops at such a node as
   soon as it knows what it is; the rest is read when somebody asks for the value, or for the next node. Goes on until the
   node is complete (S_OK, resumestate is Initial then) or 'enough' characters are there; S_FALSE if the stream had to be asked
   and this is not wanted. */
static HRESULT reader_parse_body(xmlreader *reader, UINT enough)
{
    static const char *const ends[] = { "?>", "]]>", "-->", "" };
    const XmlReaderResumeState state = reader->resumestate;
    const char *end = ends[state == XmlReadResumeState_PIBody ? 0 : state == XmlReadResumeState_CDATA ? 1 : state == XmlReadResumeState_Comment ? 2 : 3];
    const BOOL content = reader->instate == XmlReadInState_Content;
    HRESULT hr;

    if (state == XmlReadResumeState_Initial) return S_OK;
    if (reader->body_error) return reader->body_error;
    for (;;)
    {
        struct cursor c = reader_get_cursor(reader), before;
        const UINT from = c.at;
        BOOL done = FALSE;
        WCHAR ch, chars[2];
        UINT count = 0;

        reader_shrink(reader);
        if (reader->input->buffer->utf16.cur != from) continue;
        if (reader->body.len >= enough) return S_OK;

        if (*end)
        {
            while ((ch = look(reader, &c, 0)) != *end && is_char(ch)) step(reader, &c, 1);
        }
        else
        {
            /* until the first character that is no space a node may be one or the other */
            while ((ch = look(reader, &c, 0)) != '<' && ch != '&' && ch != ']' && is_char(ch) &&
                    (state != XmlReadResumeState_Whitespace || is_wchar_space(ch))) step(reader, &c, 1);
        }
        if (c.at != from)
        {
            if (FAILED(hr = append_text(reader, &reader->body, reader_get_ptr2(reader, from), c.at - from))) return hr;
            reader_set_cursor(reader, &c);
        }

        hr = S_OK;
        before = c;
        if (!ch)
        {
            hr = reader->input->status;
            if (hr == MX_E_INPUTEND)
            {
                if (!*end) done = TRUE; /* what follows is missing, not this */
                else hr = state == XmlReadResumeState_PIBody ? WC_E_PI : state == XmlReadResumeState_CDATA ? WC_E_CDSECT : WC_E_COMMENT;
            }
        }
        else if (*end && ch == *end)
        {
            if (look_for(reader, &c, end, &hr))
            {
                step(reader, &c, strlen(end));
                done = TRUE;
            }
            else if (hr == MX_E_INPUTEND) hr = state == XmlReadResumeState_PIBody ? WC_E_PI : state == XmlReadResumeState_CDATA ? WC_E_CDSECT : WC_E_COMMENT;
            else if (!hr)
            {
                /* two of them are not allowed in a comment */
                if (state == XmlReadResumeState_Comment && look(reader, &c, 1) == '-') hr = WC_E_COMMENT;
                chars[0] = ch;
                count = 1;
                step(reader, &c, 1);
            }
        }
        else if (!*end && ch == '<') done = TRUE;
        else if (!content && state == XmlReadResumeState_Whitespace) hr = WC_E_SYNTAX; /* nothing else outside of the root */
        else if (!*end && ch == '&')
        {
            if (reader->available_only && reader->body.len && look(reader, &c, 1) != '#') return S_FALSE;
            hr = parse_reference(reader, &c, FALSE, chars, &count);
            if (hr == S_OK && state == XmlReadResumeState_Whitespace && !is_wchar_space(chars[0]))
            {
                reader->resumestate = XmlReadResumeState_CharData;
                return S_OK;
            }
        }
        else if (!*end && ch == ']' && state != XmlReadResumeState_Whitespace)
        {
            if (look_for(reader, &c, "]]>", &hr)) hr = WC_E_CDSECTEND;
            else if (hr == MX_E_INPUTEND || !hr)
            {
                hr = S_OK;
                chars[0] = ch;
                count = 1;
                step(reader, &c, 1);
            }
        }
        else if (!*end && is_char(ch))
        {
            /* no space any more */
            reader->resumestate = XmlReadResumeState_CharData;
            return S_OK;
        }
        else hr = WC_E_XMLCHARACTER;

        if (done)
        {
            reader_set_cursor(reader, &c);
            reader->resumestate = XmlReadResumeState_Initial;
            return S_OK;
        }
        if (hr == S_FALSE) return hr;
        if (FAILED(hr))
        {
            /* a place to be shown; nothing is lost if there is more to come */
            if (hr != E_PENDING) reader->body_error = hr;
            if (hr != E_PENDING) reader_set_cursor(reader, state == XmlReadResumeState_Comment && hr == WC_E_COMMENT ? &before : &c);
            return hr;
        }
        if (FAILED(hr = append_text(reader, &reader->body, chars, count))) return hr;
        reader_set_cursor(reader, &c);
    }
}

/* What can be read of the node without asking the stream; an error in there is one of this node. */
static HRESULT reader_begin_body(xmlreader *reader)
{
    HRESULT hr;

    reader->available_only = TRUE;
    hr = reader_parse_body(reader, ~0u);
    reader->available_only = FALSE;
    if (reader->input->status == S_FALSE) reader->input->status = S_OK;
    return FAILED(hr) ? hr : S_OK;
}

/* A node with a text: the end of an empty one has to be there, or as many characters. */
static HRESULT reader_start_body(xmlreader *reader, struct cursor *c, XmlNodeType type, XmlReaderResumeState state, unsigned int least, HRESULT at_end,
        const struct reader_position *position)
{
    if (!look(reader, c, least - 1)) return parse_error(reader, c, least - 1, at_end, at_end);
    reader->nodetype = type;
    reader->empty_element.position = *position;
    reader->resumestate = state;
    reader_set_cursor(reader, c);
    return reader_begin_body(reader);
}

/* [16] PI ::= '<?' PITarget (S (Char* - (Char* '?>' Char*)))? '?>'. The cursor is behind the '<?'. */
static HRESULT parse_pi(xmlreader *reader, struct cursor *c)
{
    const struct cursor start = *c;
    strval prefix, local, name;
    const WCHAR *ptr;
    HRESULT hr;

    if (FAILED(hr = parse_name(reader, c, FALSE, WC_E_PI, NC_E_NAMECOLON, &prefix, &local, &name))) return hr;
    ptr = reader_get_strptr(reader, &name);
    if (name.len == 3 && (ptr[0] | 0x20) == 'x' && (ptr[1] | 0x20) == 'm' && (ptr[2] | 0x20) == 'l')
    {
        *c = start;
        return WC_E_TEXTXMLDECL;
    }
    if (!skip_spaces(reader, c))
    {
        if (look(reader, c, 0) != '?') return parse_error(reader, c, 0, WC_E_WHITESPACE, WC_E_PI);
        if (look(reader, c, 1) != '>')
        {
            hr = parse_error(reader, c, 1, WC_E_GREATERTHAN, WC_E_PI);
            step(reader, c, 1);
            return hr;
        }
    }
    if (!look(reader, c, 1)) return parse_error(reader, c, 1, WC_E_PI, WC_E_PI);
    reader_set_strvalue(reader, StringValue_LocalName, &name);
    reader_set_strvalue(reader, StringValue_QualifiedName, &name);
    return reader_start_body(reader, c, XmlNodeType_ProcessingInstruction, XmlReadResumeState_PIBody, 2, WC_E_PI, &start.position);
}

/* Character data; whether it is more than spaces is found out here, too. */
static HRESULT parse_text(xmlreader *reader)
{
    HRESULT hr;

    if (reader->resumestate == XmlReadResumeState_Initial)
    {
        reader->empty_element.position = reader->position;
        reader->resumestate = XmlReadResumeState_Whitespace;
    }
    if (reader->instate != XmlReadInState_Content)
    {
        /* outside of the root there is nothing else */
        reader->nodetype = XmlNodeType_Whitespace;
        return reader_begin_body(reader);
    }
    if (FAILED(hr = reader_parse_body(reader, ~0u)))
    {
        /* what was read stays there for the next attempt */
        reader->nodetype = XmlNodeType_None;
        return hr;
    }
    if (reader->resumestate == XmlReadResumeState_Initial)
    {
        reader->nodetype = XmlNodeType_Whitespace;
        return S_OK;
    }
    reader->nodetype = XmlNodeType_Text;
    return reader_begin_body(reader);
}

/* Everything that begins with '<', and what is between it */
static HRESULT parse_node(xmlreader *reader, struct cursor *c)
{
    const BOOL content = reader->instate == XmlReadInState_Content;
    WCHAR ch = look(reader, c, 0);
    HRESULT hr;

    if (!ch)
    {
        if ((hr = reader->input->status) != MX_E_INPUTEND || content) return hr;
        if (reader->instate != XmlReadInState_MiscEnd) return WC_E_ROOTELEMENT;
        reader->instate = XmlReadInState_Eof;
        reader->state = XmlReadState_EndOfFile;
        reader->nodetype = XmlNodeType_None;
        return S_FALSE;
    }

    if (ch != '<')
    {
        if (!content && !is_wchar_space(ch)) return WC_E_SYNTAX;
        return parse_text(reader);
    }

    step(reader, c, 1);
    switch (look(reader, c, 0))
    {
    case 0:
        return parse_error(reader, c, 0, MX_E_INPUTEND, MX_E_INPUTEND);
    case '?':
        step(reader, c, 1);
        return parse_pi(reader, c);
    case '!':
        if (!look(reader, c, 1)) return parse_error(reader, c, 1, MX_E_INPUTEND, MX_E_INPUTEND);
        if (look(reader, c, 1) == '-')
        {
            if (look(reader, c, 2) != '-')
            {
                hr = parse_error(reader, c, 2, WC_E_COMMENT, MX_E_INPUTEND);
                if (hr == WC_E_COMMENT) step(reader, c, 2);
                return hr;
            }
            step(reader, c, 3);
            return reader_start_body(reader, c, XmlNodeType_Comment, XmlReadResumeState_Comment, 3, WC_E_COMMENT, &c->position);
        }
        if (look(reader, c, 1) == '[' && content)
        {
            struct cursor name = *c;

            step(reader, &name, 1);
            if (look_for(reader, &name, "[CDATA[", &hr))
            {
                *c = name;
                step(reader, c, 7);
                return reader_start_body(reader, c, XmlNodeType_CDATA, XmlReadResumeState_CDATA, 3, WC_E_CDSECT, &c->position);
            }
            if (hr) return hr;
            step(reader, c, 2);
            return WC_E_CDSECT;
        }
        step(reader, c, 1);
        if (look(reader, c, 0) == '[') return WC_E_ROOTELEMENT;
        if (!content && look_for(reader, c, "DOCTYPE", &hr))
        {
            if (reader->instate != XmlReadInState_Misc_DTD && reader->dtdmode != DtdProcessing_Prohibit) return WC_E_SYNTAX;
            if (SUCCEEDED(hr = parse_doctype(reader, c))) reader->instate = XmlReadInState_DTD_Misc;
            return hr;
        }
        return !content && hr ? hr : WC_E_SYNTAX;
    case '/':
        if (!content) break;
        step(reader, c, 1);
        return parse_end_tag(reader, c);
    default:
        if (reader->instate == XmlReadInState_MiscEnd) return WC_E_ROOTELEMENT;
        break;
    }
    return parse_start_tag(reader, c);
}

static HRESULT reader_parse_nextnode(xmlreader *reader)
{
    struct cursor c;
    HRESULT hr;

    /* the rest of a node nobody wanted to see */
    if (reader->nodetype != XmlNodeType_None)
        while (reader->resumestate != XmlReadResumeState_Initial)
        {
            if (FAILED(hr = reader_parse_body(reader, 0x1000))) return hr;
            reader->body.len = 0;
        }

    /* When moving from EndElement or empty element, pop its own namespace definitions */
    switch (reader_get_nodetype(reader))
    {
    case XmlNodeType_Attribute:
        reader_dec_depth(reader);
        /* fallthrough */
    case XmlNodeType_Element:
        if (reader->nodetype != XmlNodeType_Element) break;
        if (reader->is_empty_element)
            reader_pop_ns_nodes(reader, &reader->empty_element);
        else if (FAILED(hr = reader_inc_depth(reader)))
            return hr;
        break;
    case XmlNodeType_EndElement:
        reader_pop_element(reader);
        reader_dec_depth(reader);
        break;
    default:
        ;
    }

    /* all of this happens once, a stream that has nothing for now or not */
    if (reader->resumestate == XmlReadResumeState_Initial)
    {
        reader->body.len = 0;
        if (reader->body.str) reader->body.str[0] = 0;
    }
    reader->nodetype = XmlNodeType_None;
    reader->is_empty_element = FALSE;
    reader->chunk_read_off = 0;
    reader->value_given = FALSE;
    reader_clear_attrs(reader);
    reader_set_strvalue(reader, StringValue_LocalName, &strval_empty);
    reader_set_strvalue(reader, StringValue_Prefix, &strval_empty);
    reader_set_strvalue(reader, StringValue_QualifiedName, &strval_empty);

    if (reader->instate == XmlReadInState_Eof) return S_FALSE;
    if (reader->resumestate != XmlReadResumeState_Initial) return parse_text(reader);

    if (reader->instate == XmlReadInState_Initial)
    {
        encoded_buffer *buffer = &reader->input->buffer->utf16;

        reader->position.line_number = 1;
        reader->position.line_position = 1;
        if (reader->input->buffer->code_page == ~0u && FAILED(hr = readerinput_detect_encoding(reader->input))) return hr;
        /* enough to see if there is a declaration */
        while (buffer->written < 6 * sizeof(WCHAR))
        {
            if (SUCCEEDED(hr = readerinput_more(reader->input))) continue;
            if (hr == MX_E_INPUTEND) break;
            if (hr != E_PENDING) reader->position.line_position += buffer->written / sizeof(WCHAR);
            return hr;
        }
        c = reader_get_cursor(reader);
        hr = parse_xml_declaration(reader, &c);
        if (hr != S_FALSE)
        {
            if (hr == E_PENDING) reader_drop_tag(reader);
            else reader_set_cursor(reader, &c);
            if (hr == S_OK) reader->instate = XmlReadInState_Misc_DTD;
            return hr;
        }
        reader->instate = XmlReadInState_Misc_DTD;
    }

    reader_shrink(reader);
    c = reader_get_cursor(reader);
    hr = parse_node(reader, &c);
    if (hr == E_PENDING)
        reader_drop_tag(reader);
    else if (hr == S_FALSE)
        reader->position.line_number = reader->position.line_position = 0;
    else if (reader->nodetype == XmlNodeType_Element || reader->nodetype == XmlNodeType_EndElement ||
            reader->nodetype == XmlNodeType_DocumentType || (FAILED(hr) && reader->nodetype == XmlNodeType_None && reader->resumestate == XmlReadResumeState_Initial))
        reader_set_cursor(reader, &c);
    return hr;
}

static HRESULT WINAPI xmlreader_QueryInterface(IXmlReader *iface, REFIID riid, void** ppvObject)
{
    TRACE("%p, %s, %p.\n", iface, debugstr_guid(riid), ppvObject);

    if (IsEqualGUID(riid, &IID_IUnknown) ||
        IsEqualGUID(riid, &IID_IXmlReader))
    {
        *ppvObject = iface;
    }
    else
    {
        FIXME("interface %s not implemented\n", debugstr_guid(riid));
        *ppvObject = NULL;
        return E_NOINTERFACE;
    }

    IXmlReader_AddRef(iface);

    return S_OK;
}

static ULONG WINAPI xmlreader_AddRef(IXmlReader *iface)
{
    xmlreader *reader = impl_from_IXmlReader(iface);
    ULONG ref = InterlockedIncrement(&reader->ref);
    TRACE("%p, refcount %ld.\n", iface, ref);
    return ref;
}

static void reader_clear_ns(xmlreader *reader)
{
    struct ns *ns, *ns2;

    LIST_FOR_EACH_ENTRY_SAFE(ns, ns2, &reader->ns, struct ns, entry) {
        list_remove(&ns->entry);
        reader_free_strvalued(reader, &ns->prefix);
        reader_free_strvalued(reader, &ns->uri);
        reader_free(reader, ns);
    }

    LIST_FOR_EACH_ENTRY_SAFE(ns, ns2, &reader->nsdef, struct ns, entry) {
        list_remove(&ns->entry);
        reader_free_strvalued(reader, &ns->uri);
        reader_free(reader, ns);
    }
}

static void reader_reset_parser(xmlreader *reader)
{
    reader->position.line_number = 0;
    reader->position.line_position = 0;

    reader_clear_elements(reader);
    reader_clear_attrs(reader);
    reader_clear_ns(reader);
    reader_free_strvalues(reader);

    reader->depth = 0;
    reader->nodetype = XmlNodeType_None;
    reader->resumestate = XmlReadResumeState_Initial;
    reader->body_error = S_OK;
    reader_free(reader, reader->body.str);
    memset(&reader->body, 0, sizeof(reader->body));
    reader->is_empty_element = FALSE;
}

static ULONG WINAPI xmlreader_Release(IXmlReader *iface)
{
    xmlreader *This = impl_from_IXmlReader(iface);
    LONG ref = InterlockedDecrement(&This->ref);

    TRACE("%p, refcount %ld.\n", iface, ref);

    if (ref == 0)
    {
        IMalloc *imalloc = This->imalloc;
        reader_reset_parser(This);
        if (This->input) IUnknown_Release(&This->input->IXmlReaderInput_iface);
        if (This->resolver) IXmlResolver_Release(This->resolver);
        if (This->mlang) IUnknown_Release(This->mlang);
        reader_free(This, This);
        if (imalloc) IMalloc_Release(imalloc);
    }

    return ref;
}

static HRESULT WINAPI xmlreader_SetInput(IXmlReader* iface, IUnknown *input)
{
    xmlreader *This = impl_from_IXmlReader(iface);
    IXmlReaderInput *readerinput;
    HRESULT hr;

    TRACE("%p, %p.\n", iface, input);

    if (This->input)
    {
        readerinput_release_stream(This->input);
        IUnknown_Release(&This->input->IXmlReaderInput_iface);
        This->input = NULL;
    }

    reader_reset_parser(This);

    /* just reset current input */
    if (!input)
    {
        This->state = XmlReadState_Initial;
        return S_OK;
    }

    /* now try IXmlReaderInput, ISequentialStream, IStream */
    hr = IUnknown_QueryInterface(input, &IID_IXmlReaderInput, (void**)&readerinput);
    if (hr == S_OK)
    {
        if (readerinput->lpVtbl == &xmlreaderinputvtbl)
            This->input = impl_from_IXmlReaderInput(readerinput);
        else
        {
            ERR("got external IXmlReaderInput implementation: %p, vtbl=%p\n",
                readerinput, readerinput->lpVtbl);
            IUnknown_Release(readerinput);
            return E_FAIL;

        }
    }

    if (hr != S_OK || !readerinput)
    {
        /* create IXmlReaderInput basing on supplied interface */
        hr = CreateXmlReaderInputWithEncodingName(input,
                                         This->imalloc, NULL, FALSE, NULL, &readerinput);
        if (hr != S_OK) return hr;
        This->input = impl_from_IXmlReaderInput(readerinput);
    }

    /* set stream for supplied IXmlReaderInput */
    hr = readerinput_query_for_stream(This->input);
    if (hr == S_OK)
    {
        This->state = XmlReadState_Initial;
        This->instate = XmlReadInState_Initial;
    }
    return hr;
}

static HRESULT WINAPI xmlreader_GetProperty(IXmlReader* iface, UINT property, LONG_PTR *value)
{
    xmlreader *This = impl_from_IXmlReader(iface);

    TRACE("%p, %s, %p.\n", iface, debugstr_reader_prop(property), value);

    if (!value) return E_INVALIDARG;

    switch (property)
    {
        case XmlReaderProperty_MultiLanguage:
            *value = (LONG_PTR)This->mlang;
            if (This->mlang)
                IUnknown_AddRef(This->mlang);
            break;
        case XmlReaderProperty_XmlResolver:
            *value = (LONG_PTR)This->resolver;
            if (This->resolver)
                IXmlResolver_AddRef(This->resolver);
            break;
        case XmlReaderProperty_DtdProcessing:
            *value = This->dtdmode;
            break;
        case XmlReaderProperty_ReadState:
            *value = This->state;
            break;
        case XmlReaderProperty_MaxElementDepth:
            *value = This->max_depth;
            break;
        default:
            FIXME("Unimplemented property (%u)\n", property);
            return E_NOTIMPL;
    }

    return S_OK;
}

static HRESULT WINAPI xmlreader_SetProperty(IXmlReader* iface, UINT property, LONG_PTR value)
{
    xmlreader *This = impl_from_IXmlReader(iface);

    TRACE("%p, %s, %Ix.\n", iface, debugstr_reader_prop(property), value);

    switch (property)
    {
        case XmlReaderProperty_MultiLanguage:
            if (This->mlang)
                IUnknown_Release(This->mlang);
            This->mlang = (IUnknown*)value;
            if (This->mlang)
                IUnknown_AddRef(This->mlang);
            if (This->mlang)
                FIXME("Ignoring MultiLanguage %p\n", This->mlang);
            break;
        case XmlReaderProperty_XmlResolver:
            if (This->resolver)
                IXmlResolver_Release(This->resolver);
            This->resolver = (IXmlResolver*)value;
            if (This->resolver)
                IXmlResolver_AddRef(This->resolver);
            break;
        case XmlReaderProperty_DtdProcessing:
            if (value < 0 || value > _DtdProcessing_Last) return E_INVALIDARG;
            This->dtdmode = value;
            break;
        case XmlReaderProperty_MaxElementDepth:
            This->max_depth = value;
            break;
        default:
            FIXME("Unimplemented property (%u)\n", property);
            return E_NOTIMPL;
    }

    return S_OK;
}

static HRESULT WINAPI xmlreader_Read(IXmlReader* iface, XmlNodeType *nodetype)
{
    xmlreader *This = impl_from_IXmlReader(iface);
    XmlNodeType oldtype = This->nodetype;
    XmlNodeType type;
    HRESULT hr;

    TRACE("%p, %p.\n", iface, nodetype);

    if (!nodetype)
        nodetype = &type;

    switch (This->state)
    {
    case XmlReadState_Closed:
        hr = S_FALSE;
        break;
    case XmlReadState_Error:
        hr = This->error;
        break;
    default:
        if (This->input->status == E_PENDING) This->input->status = S_OK;
        hr = reader_parse_nextnode(This);
        if (SUCCEEDED(hr) && oldtype == XmlNodeType_None && This->nodetype != oldtype)
            This->state = XmlReadState_Interactive;

        /* a stream that has nothing for now may be asked again */
        if (FAILED(hr) && hr != E_PENDING)
        {
            This->state = XmlReadState_Error;
            This->nodetype = XmlNodeType_None;
            This->depth = 0;
            This->error = hr;
        }
    }

    TRACE("node type %s\n", debugstr_nodetype(This->nodetype));
    *nodetype = This->nodetype;

    return hr;
}

static HRESULT WINAPI xmlreader_GetNodeType(IXmlReader* iface, XmlNodeType *node_type)
{
    xmlreader *This = impl_from_IXmlReader(iface);

    TRACE("%p, %p.\n", iface, node_type);

    if (!node_type)
        return E_INVALIDARG;

    *node_type = reader_get_nodetype(This);
    return This->state == XmlReadState_Closed ? S_FALSE : S_OK;
}

static void reader_set_current_attribute(xmlreader *reader, struct attribute *attr)
{
    if (!reader->attr)
        reader_inc_depth(reader);
    reader->attr = attr;
    reader->chunk_read_off = 0;
    reader->value_given = FALSE;
    reader_set_strvalue(reader, StringValue_Prefix, &attr->prefix);
    reader_set_strvalue(reader, StringValue_QualifiedName, &attr->qname);
    reader_set_strvalue(reader, StringValue_Value, &attr->value);
}

static HRESULT reader_move_to_first_attribute(xmlreader *reader)
{
    if (!reader->attr_count)
        return S_FALSE;

    reader_set_current_attribute(reader, LIST_ENTRY(list_head(&reader->attrs), struct attribute, entry));

    return S_OK;
}

static HRESULT WINAPI xmlreader_MoveToFirstAttribute(IXmlReader* iface)
{
    xmlreader *This = impl_from_IXmlReader(iface);

    TRACE("%p.\n", iface);

    return reader_move_to_first_attribute(This);
}

static HRESULT WINAPI xmlreader_MoveToNextAttribute(IXmlReader* iface)
{
    xmlreader *This = impl_from_IXmlReader(iface);
    const struct list *next;

    TRACE("%p.\n", iface);

    if (!This->attr_count) return S_FALSE;

    if (!This->attr)
        return reader_move_to_first_attribute(This);

    next = list_next(&This->attrs, &This->attr->entry);
    if (next)
        reader_set_current_attribute(This, LIST_ENTRY(next, struct attribute, entry));

    return next ? S_OK : S_FALSE;
}

static void reader_get_attribute_ns_uri(xmlreader *reader, struct attribute *attr, const WCHAR **uri, UINT *len)
{
    static const WCHAR xmlns_uriW[] = L"http://www.w3.org/2000/xmlns/";
    static const WCHAR xml_uriW[] = L"http://www.w3.org/XML/1998/namespace";

    /* Check for reserved prefixes first */
    if ((strval_eq(reader, &attr->prefix, &strval_empty) && strval_eq(reader, &attr->localname, &strval_xmlns)) ||
            strval_eq(reader, &attr->prefix, &strval_xmlns))
    {
        *uri = xmlns_uriW;
        *len = ARRAY_SIZE(xmlns_uriW) - 1;
    }
    else if (strval_eq(reader, &attr->prefix, &strval_xml))
    {
        *uri = xml_uriW;
        *len = ARRAY_SIZE(xml_uriW) - 1;
    }
    else
    {
        *uri = NULL;
        *len = 0;
    }

    if (!*uri)
    {
        struct ns *ns;

        if ((ns = reader_lookup_ns(reader, &attr->prefix)))
        {
            *uri = ns->uri.str;
            *len = ns->uri.len;
        }
        else
        {
            *uri = emptyW;
            *len = 0;
        }
    }
}

static void reader_get_attribute_local_name(xmlreader *reader, struct attribute *attr, const WCHAR **name, UINT *len)
{
    if (attr->flags & ATTRIBUTE_DEFAULT_NS_DEFINITION)
    {
        *name = xmlnsW;
        *len = 5;
    }
    else if (attr->flags & ATTRIBUTE_NS_DEFINITION)
    {
        const struct ns *ns = reader_lookup_ns(reader, &attr->localname);
        *name = ns->prefix.str;
        *len = ns->prefix.len;
    }
    else
    {
        *name = attr->localname.str;
        *len = attr->localname.len;
    }
}

static HRESULT WINAPI xmlreader_MoveToAttributeByName(IXmlReader* iface,
    const WCHAR *local_name, const WCHAR *namespace_uri)
{
    xmlreader *This = impl_from_IXmlReader(iface);
    UINT target_name_len, target_uri_len;
    struct attribute *attr;

    TRACE("%p, %s, %s.\n", iface, debugstr_w(local_name), debugstr_w(namespace_uri));

    if (!local_name)
        return E_INVALIDARG;

    if (!This->attr_count)
        return S_FALSE;

    if (!namespace_uri)
        namespace_uri = emptyW;

    target_name_len = lstrlenW(local_name);
    target_uri_len = lstrlenW(namespace_uri);

    LIST_FOR_EACH_ENTRY(attr, &This->attrs, struct attribute, entry)
    {
        UINT name_len, uri_len;
        const WCHAR *name, *uri;

        reader_get_attribute_local_name(This, attr, &name, &name_len);
        reader_get_attribute_ns_uri(This, attr, &uri, &uri_len);

        if (name_len == target_name_len && uri_len == target_uri_len &&
                !wcscmp(name, local_name) && !wcscmp(uri, namespace_uri))
        {
            reader_set_current_attribute(This, attr);
            return S_OK;
        }
    }

    return S_FALSE;
}

static HRESULT WINAPI xmlreader_MoveToElement(IXmlReader* iface)
{
    xmlreader *This = impl_from_IXmlReader(iface);

    TRACE("%p.\n", iface);

    if (!This->attr_count) return S_FALSE;

    if (This->attr)
        reader_dec_depth(This);

    This->attr = NULL;

    if (This->nodetype != XmlNodeType_Element) {
        reader_set_strvalue(This, StringValue_Prefix, &strval_empty);
        reader_set_strvalue(This, StringValue_QualifiedName, &This->strvalues[StringValue_LocalName]);
    }
    else if (This->is_empty_element) {
        reader_set_strvalue(This, StringValue_Prefix, &This->empty_element.prefix);
        reader_set_strvalue(This, StringValue_QualifiedName, &This->empty_element.qname);
    }
    else {
        struct element *element = LIST_ENTRY(list_head(&This->elements), struct element, entry);
        if (element) {
            reader_set_strvalue(This, StringValue_Prefix, &element->prefix);
            reader_set_strvalue(This, StringValue_QualifiedName, &element->qname);
        }
    }
    This->chunk_read_off = 0;
    This->value_given = FALSE;
    reader_set_strvalue(This, StringValue_Value, &strval_empty);

    return S_OK;
}

static HRESULT WINAPI xmlreader_GetQualifiedName(IXmlReader* iface, LPCWSTR *name, UINT *len)
{
    xmlreader *This = impl_from_IXmlReader(iface);
    struct attribute *attribute = This->attr;
    struct element *element;
    UINT length;

    TRACE("%p, %p, %p.\n", iface, name, len);

    if (!len)
        len = &length;

    switch (reader_get_nodetype(This))
    {
    case XmlNodeType_Text:
    case XmlNodeType_CDATA:
    case XmlNodeType_Comment:
    case XmlNodeType_Whitespace:
        *name = emptyW;
        *len = 0;
        break;
    case XmlNodeType_Element:
    case XmlNodeType_EndElement:
        element = reader_get_element(This);
        if (element->prefix.len)
        {
            *name = element->qname.str;
            *len = element->qname.len;
        }
        else
        {
            *name = element->localname.str;
            *len = element->localname.len;
        }
        break;
    case XmlNodeType_Attribute:
        if (attribute->flags & ATTRIBUTE_DEFAULT_NS_DEFINITION)
        {
            *name = xmlnsW;
            *len = 5;
        } else if (attribute->prefix.len)
        {
            *name = This->strvalues[StringValue_QualifiedName].str;
            *len = This->strvalues[StringValue_QualifiedName].len;
        }
        else
        {
            *name = attribute->localname.str;
            *len = attribute->localname.len;
        }
        break;
    default:
        *name = This->strvalues[StringValue_QualifiedName].str;
        *len = This->strvalues[StringValue_QualifiedName].len;
        break;
    }

    return S_OK;
}

static struct ns *reader_lookup_nsdef(xmlreader *reader)
{
    if (list_empty(&reader->nsdef))
        return NULL;

    return LIST_ENTRY(list_head(&reader->nsdef), struct ns, entry);
}

static HRESULT WINAPI xmlreader_GetNamespaceUri(IXmlReader* iface, const WCHAR **uri, UINT *len)
{
    xmlreader *This = impl_from_IXmlReader(iface);
    const strval *prefix = &This->strvalues[StringValue_Prefix];
    XmlNodeType nodetype;
    struct ns *ns;
    UINT length;

    TRACE("%p, %p, %p.\n", iface, uri, len);

    if (!len)
        len = &length;

    switch ((nodetype = reader_get_nodetype(This)))
    {
    case XmlNodeType_Attribute:
        reader_get_attribute_ns_uri(This, This->attr, uri, len);
        break;
    case XmlNodeType_Element:
    case XmlNodeType_EndElement:
        {
            ns = reader_lookup_ns(This, prefix);

            /* pick top default ns if any */
            if (!ns)
                ns = reader_lookup_nsdef(This);

            if (ns) {
                *uri = ns->uri.str;
                *len = ns->uri.len;
            }
            else {
                *uri = emptyW;
                *len = 0;
            }
        }
        break;
    case XmlNodeType_Text:
    case XmlNodeType_CDATA:
    case XmlNodeType_ProcessingInstruction:
    case XmlNodeType_Comment:
    case XmlNodeType_Whitespace:
    case XmlNodeType_XmlDeclaration:
    case XmlNodeType_DocumentType:
    case XmlNodeType_None:
        *uri = emptyW;
        *len = 0;
        break;
    default:
        FIXME("Unhandled node type %d\n", nodetype);
        *uri = NULL;
        *len = 0;
        return E_NOTIMPL;
    }

    return S_OK;
}

static HRESULT WINAPI xmlreader_GetLocalName(IXmlReader* iface, LPCWSTR *name, UINT *len)
{
    xmlreader *This = impl_from_IXmlReader(iface);
    struct element *element;
    UINT length;

    TRACE("%p, %p, %p.\n", iface, name, len);

    if (!len)
        len = &length;

    switch (reader_get_nodetype(This))
    {
    case XmlNodeType_Text:
    case XmlNodeType_CDATA:
    case XmlNodeType_Comment:
    case XmlNodeType_Whitespace:
        *name = emptyW;
        *len = 0;
        break;
    case XmlNodeType_Element:
    case XmlNodeType_EndElement:
        element = reader_get_element(This);
        *name = element->localname.str;
        *len = element->localname.len;
        break;
    case XmlNodeType_Attribute:
        reader_get_attribute_local_name(This, This->attr, name, len);
        break;
    default:
        *name = This->strvalues[StringValue_LocalName].str;
        *len = This->strvalues[StringValue_LocalName].len;
        break;
    }

    return S_OK;
}

static HRESULT WINAPI xmlreader_GetPrefix(IXmlReader* iface, const WCHAR **ret, UINT *len)
{
    xmlreader *This = impl_from_IXmlReader(iface);
    XmlNodeType nodetype;
    UINT length;

    TRACE("%p, %p, %p.\n", iface, ret, len);

    if (!len)
        len = &length;

    *ret = emptyW;
    *len = 0;

    switch ((nodetype = reader_get_nodetype(This)))
    {
    case XmlNodeType_Element:
    case XmlNodeType_EndElement:
    case XmlNodeType_Attribute:
    {
        const strval *prefix = &This->strvalues[StringValue_Prefix];
        struct ns *ns;

        if (strval_eq(This, prefix, &strval_xml))
        {
            *ret = xmlW;
            *len = 3;
        }
        else if (strval_eq(This, prefix, &strval_xmlns))
        {
            *ret = xmlnsW;
            *len = 5;
        }
        else if ((ns = reader_lookup_ns(This, prefix)))
        {
            *ret = ns->prefix.str;
            *len = ns->prefix.len;
        }

        break;
    }
    default:
        ;
    }

    return S_OK;
}

static const strval *reader_get_value(xmlreader *reader, BOOL ensure_allocated)
{
    strval *val;

    switch (reader_get_nodetype(reader))
    {
    case XmlNodeType_XmlDeclaration:
    case XmlNodeType_EndElement:
    case XmlNodeType_None:
        return &strval_empty;
    case XmlNodeType_Attribute:
        /* For namespace definition attributes return values from namespace list */
        if (reader->attr->flags & (ATTRIBUTE_NS_DEFINITION | ATTRIBUTE_DEFAULT_NS_DEFINITION))
        {
            struct ns *ns;

            if (!(ns = reader_lookup_ns(reader, &reader->attr->localname)))
                ns = reader_lookup_nsdef(reader);

            return &ns->uri;
        }
        return &reader->attr->value;
    default:
        break;
    }

    if (reader->nodetype != XmlNodeType_Element)
        return reader->body.str ? &reader->body : &strval_empty;

    val = &reader->strvalues[StringValue_Value];
    if (!val->str && ensure_allocated)
    {
        WCHAR *ptr = reader_alloc(reader, (val->len+1)*sizeof(WCHAR));
        if (!ptr) return NULL;
        memcpy(ptr, reader_get_strptr(reader, val), val->len*sizeof(WCHAR));
        ptr[val->len] = 0;
        val->str = ptr;
    }

    return val;
}

/* the text of a node is read when it is wanted */
static HRESULT reader_need_value(xmlreader *reader, UINT len)
{
    if (reader->attr || reader->nodetype == XmlNodeType_None) return S_OK;
    if (reader->input->status == E_PENDING) reader->input->status = S_OK;
    return reader_parse_body(reader, len);
}

static HRESULT WINAPI xmlreader_GetValue(IXmlReader* iface, const WCHAR **value, UINT *len)
{
    xmlreader *reader = impl_from_IXmlReader(iface);
    const strval *val;
    HRESULT hr;
    UINT off;

    TRACE("%p, %p, %p.\n", iface, value, len);

    *value = NULL;
    if (len) *len = 0;

    if (FAILED(hr = reader_need_value(reader, ~0u))) return hr;

    val = reader_get_value(reader, TRUE);
    if (!val)
        return E_OUTOFMEMORY;

    off = reader->chunk_read_off;
    assert(off <= val->len);
    *value = val->str + off;
    if (len) *len = val->len - off;
    reader->value_given = TRUE;
    return S_OK;
}

static HRESULT WINAPI xmlreader_ReadValueChunk(IXmlReader* iface, WCHAR *buffer, UINT chunk_size, UINT *read)
{
    xmlreader *reader = impl_from_IXmlReader(iface);
    const strval *val;
    UINT len = 0;

    TRACE("%p, %p, %u, %p.\n", iface, buffer, chunk_size, read);

    if (read) *read = 0;

    /* When the value was read by GetValue chunked reads are not possible. */
    if (!reader->value_given)
    {
        HRESULT hr = reader_need_value(reader, reader->chunk_read_off + chunk_size);

        val = reader_get_value(reader, FALSE);
        len = min(val->len - reader->chunk_read_off, chunk_size);
        if (FAILED(hr) && !len) return hr;
    }
    if (read) *read = len;

    if (len)
    {
        memcpy(buffer, reader_get_strptr(reader, val) + reader->chunk_read_off, len*sizeof(WCHAR));
        reader->chunk_read_off += len;

        /* what was taken is not needed any more, a text may be longer than the memory */
        if (val == &reader->body && reader->chunk_read_off == reader->body.len)
        {
            reader->chunk_read_off = reader->body.len = 0;
            reader->body.str[0] = 0;
        }
    }

    return len || !chunk_size ? S_OK : S_FALSE;
}

static HRESULT WINAPI xmlreader_GetBaseUri(IXmlReader* iface,
                                           LPCWSTR *baseUri,
                                           UINT *baseUri_length)
{
    xmlreader *This = impl_from_IXmlReader(iface);

    TRACE("%p, %p, %p.\n", iface, baseUri, baseUri_length);

    *baseUri = This->input && This->input->baseuri ? This->input->baseuri : emptyW;
    if (baseUri_length) *baseUri_length = lstrlenW(*baseUri);
    return S_OK;
}

static BOOL WINAPI xmlreader_IsDefault(IXmlReader* iface)
{
    /* attributes a DTD gives are not supported */
    TRACE("%p.\n", iface);
    return FALSE;
}

static BOOL WINAPI xmlreader_IsEmptyElement(IXmlReader* iface)
{
    xmlreader *This = impl_from_IXmlReader(iface);

    TRACE("%p.\n", iface);

    /* Empty elements are not placed in stack, it's stored as a global reader flag that makes sense
       when current node is start tag of an element */
    return (reader_get_nodetype(This) == XmlNodeType_Element) ? This->is_empty_element : FALSE;
}

static HRESULT WINAPI xmlreader_GetLineNumber(IXmlReader* iface, UINT *line_number)
{
    xmlreader *This = impl_from_IXmlReader(iface);
    const struct element *element;

    TRACE("%p, %p.\n", iface, line_number);

    if (!line_number)
        return E_INVALIDARG;

    switch (reader_get_nodetype(This))
    {
    case XmlNodeType_Element:
    case XmlNodeType_EndElement:
        element = reader_get_element(This);
        *line_number = element->position.line_number;
        break;
    case XmlNodeType_Attribute:
        *line_number = This->attr->position.line_number;
        break;
    case XmlNodeType_None:
        *line_number = This->position.line_number;
        break;
    default:
        *line_number = This->empty_element.position.line_number;
        break;
    }

    return This->state == XmlReadState_Closed ? S_FALSE : S_OK;
}

static HRESULT WINAPI xmlreader_GetLinePosition(IXmlReader* iface, UINT *line_position)
{
    xmlreader *This = impl_from_IXmlReader(iface);
    const struct element *element;

    TRACE("%p, %p.\n", iface, line_position);

    if (!line_position)
        return E_INVALIDARG;

    switch (reader_get_nodetype(This))
    {
    case XmlNodeType_Element:
    case XmlNodeType_EndElement:
        element = reader_get_element(This);
        *line_position = element->position.line_position;
        break;
    case XmlNodeType_Attribute:
        *line_position = This->attr->position.line_position;
        break;
    case XmlNodeType_None:
        *line_position = This->position.line_position;
        break;
    default:
        *line_position = This->empty_element.position.line_position;
        break;
    }

    return This->state == XmlReadState_Closed ? S_FALSE : S_OK;
}

static HRESULT WINAPI xmlreader_GetAttributeCount(IXmlReader* iface, UINT *count)
{
    xmlreader *This = impl_from_IXmlReader(iface);

    TRACE("%p, %p.\n", iface, count);

    if (!count) return E_INVALIDARG;

    *count = This->attr_count;
    return S_OK;
}

static HRESULT WINAPI xmlreader_GetDepth(IXmlReader* iface, UINT *depth)
{
    xmlreader *This = impl_from_IXmlReader(iface);

    TRACE("%p, %p.\n", iface, depth);

    *depth = This->depth;
    return S_OK;
}

static BOOL WINAPI xmlreader_IsEOF(IXmlReader* iface)
{
    xmlreader *This = impl_from_IXmlReader(iface);

    TRACE("%p.\n", iface);

    return This->state == XmlReadState_EndOfFile;
}

static const struct IXmlReaderVtbl xmlreader_vtbl =
{
    xmlreader_QueryInterface,
    xmlreader_AddRef,
    xmlreader_Release,
    xmlreader_SetInput,
    xmlreader_GetProperty,
    xmlreader_SetProperty,
    xmlreader_Read,
    xmlreader_GetNodeType,
    xmlreader_MoveToFirstAttribute,
    xmlreader_MoveToNextAttribute,
    xmlreader_MoveToAttributeByName,
    xmlreader_MoveToElement,
    xmlreader_GetQualifiedName,
    xmlreader_GetNamespaceUri,
    xmlreader_GetLocalName,
    xmlreader_GetPrefix,
    xmlreader_GetValue,
    xmlreader_ReadValueChunk,
    xmlreader_GetBaseUri,
    xmlreader_IsDefault,
    xmlreader_IsEmptyElement,
    xmlreader_GetLineNumber,
    xmlreader_GetLinePosition,
    xmlreader_GetAttributeCount,
    xmlreader_GetDepth,
    xmlreader_IsEOF
};

/** IXmlReaderInput **/
static HRESULT WINAPI xmlreaderinput_QueryInterface(IXmlReaderInput *iface, REFIID riid, void** ppvObject)
{
    TRACE("%p, %s, %p.\n", iface, debugstr_guid(riid), ppvObject);

    if (IsEqualGUID(riid, &IID_IXmlReaderInput) ||
        IsEqualGUID(riid, &IID_IUnknown))
    {
        *ppvObject = iface;
    }
    else
    {
        WARN("interface %s not implemented\n", debugstr_guid(riid));
        *ppvObject = NULL;
        return E_NOINTERFACE;
    }

    IUnknown_AddRef(iface);

    return S_OK;
}

static ULONG WINAPI xmlreaderinput_AddRef(IXmlReaderInput *iface)
{
    xmlreaderinput *input = impl_from_IXmlReaderInput(iface);
    ULONG ref = InterlockedIncrement(&input->ref);
    TRACE("%p, refcount %ld.\n", iface, ref);
    return ref;
}

static ULONG WINAPI xmlreaderinput_Release(IXmlReaderInput *iface)
{
    xmlreaderinput *This = impl_from_IXmlReaderInput(iface);
    LONG ref = InterlockedDecrement(&This->ref);

    TRACE("%p, refcount %ld.\n", iface, ref);

    if (ref == 0)
    {
        IMalloc *imalloc = This->imalloc;
        if (This->input) IUnknown_Release(This->input);
        if (This->stream) ISequentialStream_Release(This->stream);
        if (This->buffer) free_input_buffer(This->buffer);
        readerinput_free(This, This->baseuri);
        readerinput_free(This, This);
        if (imalloc) IMalloc_Release(imalloc);
    }

    return ref;
}

static const struct IUnknownVtbl xmlreaderinputvtbl =
{
    xmlreaderinput_QueryInterface,
    xmlreaderinput_AddRef,
    xmlreaderinput_Release
};

HRESULT WINAPI CreateXmlReader(REFIID riid, void **obj, IMalloc *imalloc)
{
    xmlreader *reader;
    HRESULT hr;
    int i;

    TRACE("%s, %p, %p.\n", wine_dbgstr_guid(riid), obj, imalloc);

    if (!(reader = m_alloc(imalloc, sizeof(*reader))))
        return E_OUTOFMEMORY;

    memset(reader, 0, sizeof(*reader));
    reader->IXmlReader_iface.lpVtbl = &xmlreader_vtbl;
    reader->ref = 1;
    reader->state = XmlReadState_Closed;
    reader->instate = XmlReadInState_Initial;
    reader->resumestate = XmlReadResumeState_Initial;
    reader->dtdmode = DtdProcessing_Prohibit;
    reader->imalloc = imalloc;
    if (imalloc) IMalloc_AddRef(imalloc);
    reader->nodetype = XmlNodeType_None;
    list_init(&reader->attrs);
    list_init(&reader->nsdef);
    list_init(&reader->ns);
    list_init(&reader->elements);
    reader->max_depth = 256;

    reader->chunk_read_off = 0;
    for (i = 0; i < StringValue_Last; i++)
        reader->strvalues[i] = strval_empty;

    hr = IXmlReader_QueryInterface(&reader->IXmlReader_iface, riid, obj);
    IXmlReader_Release(&reader->IXmlReader_iface);

    TRACE("returning iface %p, hr %#lx.\n", *obj, hr);

    return hr;
}

static HRESULT create_reader_input(IUnknown *stream, IMalloc *imalloc, xml_encoding encoding,
        BOOL hint, const WCHAR *base_uri, IXmlReaderInput **ppInput)
{
    xmlreaderinput *readerinput;
    HRESULT hr;

    if (!stream || !ppInput) return E_INVALIDARG;

    if (!(readerinput = m_alloc(imalloc, sizeof(*readerinput))))
        return E_OUTOFMEMORY;
    memset(readerinput, 0, sizeof(*readerinput));

    readerinput->IXmlReaderInput_iface.lpVtbl = &xmlreaderinputvtbl;
    readerinput->ref = 1;
    readerinput->imalloc = imalloc;
    if (imalloc) IMalloc_AddRef(imalloc);
    readerinput->encoding = encoding;
    readerinput->hint = hint;
    readerinput->baseuri = readerinput_strdupW(readerinput, base_uri);

    hr = alloc_input_buffer(readerinput);
    if (hr != S_OK)
    {
        readerinput_free(readerinput, readerinput->baseuri);
        readerinput_free(readerinput, readerinput);
        if (imalloc) IMalloc_Release(imalloc);
        return hr;
    }
    IUnknown_QueryInterface(stream, &IID_IUnknown, (void**)&readerinput->input);

    *ppInput = &readerinput->IXmlReaderInput_iface;

    TRACE("returning iface %p\n", *ppInput);

    return S_OK;
}

/***********************************************************************
 *      CreateXmlReaderInputWithEncodingName (xmllite.@)
 */
HRESULT WINAPI CreateXmlReaderInputWithEncodingName(IUnknown *stream, IMalloc *imalloc,
        const WCHAR *encoding, BOOL hint, const WCHAR *base_uri, IXmlReaderInput **input)
{
    TRACE("%p, %p, %s, %d, %s, %p.\n", stream, imalloc, wine_dbgstr_w(encoding),
            hint, wine_dbgstr_w(base_uri), input);

    return create_reader_input(stream, imalloc, parse_encoding_name(encoding, -1), hint, base_uri, input);
}

/***********************************************************************
 *      CreateXmlReaderInputWithEncodingCodePage (xmllite.@)
 */
HRESULT WINAPI CreateXmlReaderInputWithEncodingCodePage(IUnknown *stream, IMalloc *imalloc,
        UINT codepage, BOOL hint, const WCHAR *base_uri, IXmlReaderInput **input)
{
    TRACE("%p, %p, %u, %d, %s, %p.\n", stream, imalloc, codepage, hint, wine_dbgstr_w(base_uri), input);

    return create_reader_input(stream, imalloc, get_encoding_from_codepage(codepage), hint, base_uri, input);
}
