/*
 * More built-in effects: their properties, limits and first values
 *
 * Copyright 2026 Christian Kassler, CAD-KAS Kassler Computersoftware GbR, for MyOS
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

/* MyOS (0289): what Windows' own effects say about themselves.  effect.c registers them (D2D_EFFECT_TABLES), effect_draw.c works with the structures. */

struct _3d_transform_properties
{
    UINT32 interpolation_mode;
    UINT32 border_mode;
    float transform_matrix[16];
};

struct atlas_properties
{
    float input_rect[4];
    float input_padding_rect[4];
};

struct bitmap_source_properties
{
    IUnknown *wic_bitmap_source;
    float scale[2];
    UINT32 interpolation_mode;
    BOOL enable_dpicorrection;
    UINT32 alpha_mode;
    UINT32 orientation;
};

struct border_properties
{
    UINT32 edge_mode_x;
    UINT32 edge_mode_y;
};

struct color_management_properties
{
    IUnknown *source_color_context;
    UINT32 source_rendering_intent;
    IUnknown *destination_color_context;
    UINT32 destination_rendering_intent;
    UINT32 alpha_mode;
    UINT32 quality;
};

struct convolve_matrix_properties
{
    float kernel_unit_length[2];
    UINT32 scale_mode;
    UINT32 kernel_size_x;
    UINT32 kernel_size_y;
    struct d2d_effect_blob kernel_matrix;
    float divisor;
    float bias;
    float kernel_offset[2];
    BOOL preserve_alpha;
    UINT32 border_mode;
    BOOL clamp_output;
};

struct discrete_transfer_properties
{
    struct d2d_effect_blob red_table;
    BOOL red_disable;
    struct d2d_effect_blob green_table;
    BOOL green_disable;
    struct d2d_effect_blob blue_table;
    BOOL blue_disable;
    struct d2d_effect_blob alpha_table;
    BOOL alpha_disable;
    BOOL clamp_output;
};

struct displacement_map_properties
{
    float scale;
    UINT32 xchannel_select;
    UINT32 ychannel_select;
};

struct distant_diffuse_properties
{
    float azimuth;
    float elevation;
    float diffuse_constant;
    float surface_scale;
    float color[3];
    float kernel_unit_length[2];
    UINT32 scale_mode;
};

struct distant_specular_properties
{
    float azimuth;
    float elevation;
    float specular_exponent;
    float specular_constant;
    float surface_scale;
    float color[3];
    float kernel_unit_length[2];
    UINT32 scale_mode;
};

struct dpi_compensation_properties
{
    UINT32 interpolation_mode;
    UINT32 border_mode;
    float input_dpi[2];
};

struct gamma_transfer_properties
{
    float red_amplitude;
    float red_exponent;
    float red_offset;
    BOOL red_disable;
    float green_amplitude;
    float green_exponent;
    float green_offset;
    BOOL green_disable;
    float blue_amplitude;
    float blue_exponent;
    float blue_offset;
    BOOL blue_disable;
    float alpha_amplitude;
    float alpha_exponent;
    float alpha_offset;
    BOOL alpha_disable;
    BOOL clamp_output;
};

struct histogram_properties
{
    UINT32 num_bins;
    UINT32 channel_select;
    struct d2d_effect_blob histogram_output;
};

struct linear_transfer_properties
{
    float red_yintercept;
    float red_slope;
    BOOL red_disable;
    float green_yintercept;
    float green_slope;
    BOOL green_disable;
    float blue_yintercept;
    float blue_slope;
    BOOL blue_disable;
    float alpha_yintercept;
    float alpha_slope;
    BOOL alpha_disable;
    BOOL clamp_output;
};

struct luminance_to_alpha_properties
{
    UINT32 nothing;
};

struct morphology_properties
{
    UINT32 mode;
    UINT32 width;
    UINT32 height;
};

struct opacity_metadata_properties
{
    float input_opaque_rect[4];
};

struct point_diffuse_properties
{
    float light_position[3];
    float diffuse_constant;
    float surface_scale;
    float color[3];
    float kernel_unit_length[2];
    UINT32 scale_mode;
};

struct premultiply_properties
{
    UINT32 nothing;
};

struct spot_diffuse_properties
{
    float light_position[3];
    float points_at[3];
    float focus;
    float limiting_cone_angle;
    float diffuse_constant;
    float surface_scale;
    float color[3];
    float kernel_unit_length[2];
    UINT32 scale_mode;
};

struct spot_specular_properties
{
    float light_position[3];
    float points_at[3];
    float focus;
    float limiting_cone_angle;
    float specular_exponent;
    float specular_constant;
    float surface_scale;
    float color[3];
    float kernel_unit_length[2];
    UINT32 scale_mode;
};

struct table_transfer_properties
{
    struct d2d_effect_blob red_table;
    BOOL red_disable;
    struct d2d_effect_blob green_table;
    BOOL green_disable;
    struct d2d_effect_blob blue_table;
    BOOL blue_disable;
    struct d2d_effect_blob alpha_table;
    BOOL alpha_disable;
    BOOL clamp_output;
};

struct tile_properties
{
    float rect[4];
};

struct turbulence_properties
{
    float offset[2];
    float size[2];
    float base_frequency[2];
    UINT32 num_octaves;
    INT32 seed;
    UINT32 noise;
    BOOL stitchable;
};

struct un_premultiply_properties
{
    UINT32 nothing;
};

struct ycbcr_properties
{
    UINT32 chroma_subsampling;
    float transform_matrix[6];
    UINT32 interpolation_mode;
};

struct highlights_shadows_properties
{
    float highlights;
    float shadows;
    float clarity;
    UINT32 input_gamma;
    float mask_blur_radius;
};

#ifdef D2D_EFFECT_TABLES

static const WCHAR _3d_transform_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='3D Transform'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='3D Transform'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='InterpolationMode' type='enum'/>"
    L"<Property name='BorderMode' type='enum'/>"
    L"<Property name='TransformMatrix' type='matrix4x4'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(_3d_transform, interpolation_mode, ENUM)
EFFECT_PROPERTY_RW(_3d_transform, border_mode, ENUM)
EFFECT_PROPERTY_RW(_3d_transform, transform_matrix, MATRIX_4X4)
static const D2D1_PROPERTY_BINDING _3d_transform_bindings[] =
{
    { L"InterpolationMode", BINDING_RW(_3d_transform, interpolation_mode) },
    { L"BorderMode", BINDING_RW(_3d_transform, border_mode) },
    { L"TransformMatrix", BINDING_RW(_3d_transform, transform_matrix) },
};
static HRESULT __stdcall _3d_transform_factory(IUnknown **effect)
{
    static const struct _3d_transform_properties properties =
    {
        .interpolation_mode = 1,
        .border_mode = 0,
        .transform_matrix = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f},
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR atlas_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Atlas'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Atlas'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='InputRect' type='vector4'/>"
    L"<Property name='InputPaddingRect' type='vector4'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(atlas, input_rect, VECTOR4)
EFFECT_PROPERTY_RW(atlas, input_padding_rect, VECTOR4)
static const D2D1_PROPERTY_BINDING atlas_bindings[] =
{
    { L"InputRect", BINDING_RW(atlas, input_rect) },
    { L"InputPaddingRect", BINDING_RW(atlas, input_padding_rect) },
};
static HRESULT __stdcall atlas_factory(IUnknown **effect)
{
    static const struct atlas_properties properties =
    {
        .input_rect = {0.0f, 0.0f, INFINITY, INFINITY},
        .input_padding_rect = {0.0f, 0.0f, INFINITY, INFINITY},
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR bitmap_source_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Bitmap Source'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Bitmap Source'/><Inputs/>"
    L"<Property name='WicBitmapSource' type='iunknown'/>"
    L"<Property name='Scale' type='vector2'/>"
    L"<Property name='InterpolationMode' type='enum'/>"
    L"<Property name='EnableDPICorrection' type='bool'/>"
    L"<Property name='AlphaMode' type='enum'/>"
    L"<Property name='Orientation' type='enum'/>"
    L"</Effect>";
EFFECT_OBJECT_RW(bitmap_source, wic_bitmap_source)
EFFECT_PROPERTY_LIMITED(bitmap_source, scale, VECTOR2, float, 0.0f, 20.0f)
EFFECT_PROPERTY_RW(bitmap_source, interpolation_mode, ENUM)
EFFECT_PROPERTY_RW(bitmap_source, enable_dpicorrection, BOOL)
EFFECT_PROPERTY_RW(bitmap_source, alpha_mode, ENUM)
EFFECT_PROPERTY_RW(bitmap_source, orientation, ENUM)
static const D2D1_PROPERTY_BINDING bitmap_source_bindings[] =
{
    { L"WicBitmapSource", BINDING_RW(bitmap_source, wic_bitmap_source) },
    { L"Scale", BINDING_RW(bitmap_source, scale) },
    { L"InterpolationMode", BINDING_RW(bitmap_source, interpolation_mode) },
    { L"EnableDPICorrection", BINDING_RW(bitmap_source, enable_dpicorrection) },
    { L"AlphaMode", BINDING_RW(bitmap_source, alpha_mode) },
    { L"Orientation", BINDING_RW(bitmap_source, orientation) },
};
static void bitmap_source_cleanup(void *data)
{
    struct bitmap_source_properties *props = data;

    if (props->wic_bitmap_source) IUnknown_Release(props->wic_bitmap_source);
}
static HRESULT __stdcall bitmap_source_factory(IUnknown **effect)
{
    static const struct bitmap_source_properties properties =
    {
        .scale = {1.0f, 1.0f},
        .interpolation_mode = 1,
        .enable_dpicorrection = 0,
        .alpha_mode = 1,
        .orientation = 1,
    };
    HRESULT hr;

    if (FAILED(hr = d2d_effect_create_impl(effect, &properties, sizeof(properties))))
        return hr;
    d2d_effect_impl_set_cleanup(*effect, bitmap_source_cleanup);
    return S_OK;
}

static const WCHAR border_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Border'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Border'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='EdgeModeX' type='enum'/>"
    L"<Property name='EdgeModeY' type='enum'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(border, edge_mode_x, ENUM)
EFFECT_PROPERTY_RW(border, edge_mode_y, ENUM)
static const D2D1_PROPERTY_BINDING border_bindings[] =
{
    { L"EdgeModeX", BINDING_RW(border, edge_mode_x) },
    { L"EdgeModeY", BINDING_RW(border, edge_mode_y) },
};
static HRESULT __stdcall border_factory(IUnknown **effect)
{
    static const struct border_properties properties =
    {
        .edge_mode_x = 0,
        .edge_mode_y = 0,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR color_management_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Color Management'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Color Management'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='SourceColorContext' type='colorcontext'/>"
    L"<Property name='SourceRenderingIntent' type='enum'/>"
    L"<Property name='DestinationColorContext' type='colorcontext'/>"
    L"<Property name='DestinationRenderingIntent' type='enum'/>"
    L"<Property name='AlphaMode' type='enum'/>"
    L"<Property name='Quality' type='enum'/>"
    L"</Effect>";
EFFECT_OBJECT_RW(color_management, source_color_context)
EFFECT_PROPERTY_RW(color_management, source_rendering_intent, ENUM)
EFFECT_OBJECT_RW(color_management, destination_color_context)
EFFECT_PROPERTY_RW(color_management, destination_rendering_intent, ENUM)
EFFECT_PROPERTY_RW(color_management, alpha_mode, ENUM)
EFFECT_PROPERTY_RW(color_management, quality, ENUM)
static const D2D1_PROPERTY_BINDING color_management_bindings[] =
{
    { L"SourceColorContext", BINDING_RW(color_management, source_color_context) },
    { L"SourceRenderingIntent", BINDING_RW(color_management, source_rendering_intent) },
    { L"DestinationColorContext", BINDING_RW(color_management, destination_color_context) },
    { L"DestinationRenderingIntent", BINDING_RW(color_management, destination_rendering_intent) },
    { L"AlphaMode", BINDING_RW(color_management, alpha_mode) },
    { L"Quality", BINDING_RW(color_management, quality) },
};
static void color_management_cleanup(void *data)
{
    struct color_management_properties *props = data;

    if (props->source_color_context) IUnknown_Release(props->source_color_context);
    if (props->destination_color_context) IUnknown_Release(props->destination_color_context);
}
static HRESULT __stdcall color_management_factory(IUnknown **effect)
{
    static const struct color_management_properties properties =
    {
        .source_rendering_intent = 0,
        .destination_rendering_intent = 0,
        .alpha_mode = 1,
        .quality = 1,
    };
    HRESULT hr;

    if (FAILED(hr = d2d_effect_create_impl(effect, &properties, sizeof(properties))))
        return hr;
    d2d_effect_impl_set_cleanup(*effect, color_management_cleanup);
    return S_OK;
}

static const WCHAR convolve_matrix_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Convolve Matrix'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Convolve Matrix'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='KernelUnitLength' type='vector2'/>"
    L"<Property name='ScaleMode' type='enum'/>"
    L"<Property name='KernelSizeX' type='uint32'/>"
    L"<Property name='KernelSizeY' type='uint32'/>"
    L"<Property name='KernelMatrix' type='blob'/>"
    L"<Property name='Divisor' type='float'/>"
    L"<Property name='Bias' type='float'/>"
    L"<Property name='KernelOffset' type='vector2'/>"
    L"<Property name='PreserveAlpha' type='bool'/>"
    L"<Property name='BorderMode' type='enum'/>"
    L"<Property name='ClampOutput' type='bool'/>"
    L"</Effect>";
EFFECT_PROPERTY_LIMITED(convolve_matrix, kernel_unit_length, VECTOR2, float, 0.01f, 100.0f)
EFFECT_PROPERTY_RW(convolve_matrix, scale_mode, ENUM)
EFFECT_PROPERTY_LIMITED(convolve_matrix, kernel_size_x, UINT32, UINT32, 1, 100)
EFFECT_PROPERTY_LIMITED(convolve_matrix, kernel_size_y, UINT32, UINT32, 1, 100)
EFFECT_BLOB_RW(convolve_matrix, kernel_matrix)
EFFECT_PROPERTY_RW(convolve_matrix, divisor, FLOAT)
EFFECT_PROPERTY_RW(convolve_matrix, bias, FLOAT)
EFFECT_PROPERTY_LIMITED(convolve_matrix, kernel_offset, VECTOR2, float, -50.0f, 50.0f)
EFFECT_PROPERTY_RW(convolve_matrix, preserve_alpha, BOOL)
EFFECT_PROPERTY_RW(convolve_matrix, border_mode, ENUM)
EFFECT_PROPERTY_RW(convolve_matrix, clamp_output, BOOL)
static const D2D1_PROPERTY_BINDING convolve_matrix_bindings[] =
{
    { L"KernelUnitLength", BINDING_RW(convolve_matrix, kernel_unit_length) },
    { L"ScaleMode", BINDING_RW(convolve_matrix, scale_mode) },
    { L"KernelSizeX", BINDING_RW(convolve_matrix, kernel_size_x) },
    { L"KernelSizeY", BINDING_RW(convolve_matrix, kernel_size_y) },
    { L"KernelMatrix", BINDING_RW(convolve_matrix, kernel_matrix) },
    { L"Divisor", BINDING_RW(convolve_matrix, divisor) },
    { L"Bias", BINDING_RW(convolve_matrix, bias) },
    { L"KernelOffset", BINDING_RW(convolve_matrix, kernel_offset) },
    { L"PreserveAlpha", BINDING_RW(convolve_matrix, preserve_alpha) },
    { L"BorderMode", BINDING_RW(convolve_matrix, border_mode) },
    { L"ClampOutput", BINDING_RW(convolve_matrix, clamp_output) },
};
static void convolve_matrix_cleanup(void *data)
{
    struct convolve_matrix_properties *props = data;

    free(props->kernel_matrix.data);
}
static HRESULT __stdcall convolve_matrix_factory(IUnknown **effect)
{
    static const struct convolve_matrix_properties properties =
    {
        .kernel_unit_length = {1.0f, 1.0f},
        .scale_mode = 1,
        .kernel_size_x = 3,
        .kernel_size_y = 3,
        .divisor = 1.0f,
        .bias = 0.0f,
        .kernel_offset = {0.0f, 0.0f},
        .preserve_alpha = 0,
        .border_mode = 0,
        .clamp_output = 0,
    };
    static const float kernel_matrix[] = {0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    HRESULT hr;

    if (FAILED(hr = d2d_effect_create_impl(effect, &properties, sizeof(properties))))
        return hr;
    d2d_effect_impl_set_cleanup(*effect, convolve_matrix_cleanup);
    convolve_matrix_kernel_matrix_set(*effect, (const BYTE *)kernel_matrix, sizeof(kernel_matrix));
    return S_OK;
}

static const WCHAR discrete_transfer_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Discrete Transfer'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Discrete Transfer'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='RedTable' type='blob'/>"
    L"<Property name='RedDisable' type='bool'/>"
    L"<Property name='GreenTable' type='blob'/>"
    L"<Property name='GreenDisable' type='bool'/>"
    L"<Property name='BlueTable' type='blob'/>"
    L"<Property name='BlueDisable' type='bool'/>"
    L"<Property name='AlphaTable' type='blob'/>"
    L"<Property name='AlphaDisable' type='bool'/>"
    L"<Property name='ClampOutput' type='bool'/>"
    L"</Effect>";
EFFECT_BLOB_RW(discrete_transfer, red_table)
EFFECT_PROPERTY_RW(discrete_transfer, red_disable, BOOL)
EFFECT_BLOB_RW(discrete_transfer, green_table)
EFFECT_PROPERTY_RW(discrete_transfer, green_disable, BOOL)
EFFECT_BLOB_RW(discrete_transfer, blue_table)
EFFECT_PROPERTY_RW(discrete_transfer, blue_disable, BOOL)
EFFECT_BLOB_RW(discrete_transfer, alpha_table)
EFFECT_PROPERTY_RW(discrete_transfer, alpha_disable, BOOL)
EFFECT_PROPERTY_RW(discrete_transfer, clamp_output, BOOL)
static const D2D1_PROPERTY_BINDING discrete_transfer_bindings[] =
{
    { L"RedTable", BINDING_RW(discrete_transfer, red_table) },
    { L"RedDisable", BINDING_RW(discrete_transfer, red_disable) },
    { L"GreenTable", BINDING_RW(discrete_transfer, green_table) },
    { L"GreenDisable", BINDING_RW(discrete_transfer, green_disable) },
    { L"BlueTable", BINDING_RW(discrete_transfer, blue_table) },
    { L"BlueDisable", BINDING_RW(discrete_transfer, blue_disable) },
    { L"AlphaTable", BINDING_RW(discrete_transfer, alpha_table) },
    { L"AlphaDisable", BINDING_RW(discrete_transfer, alpha_disable) },
    { L"ClampOutput", BINDING_RW(discrete_transfer, clamp_output) },
};
static void discrete_transfer_cleanup(void *data)
{
    struct discrete_transfer_properties *props = data;

    free(props->red_table.data);
    free(props->green_table.data);
    free(props->blue_table.data);
    free(props->alpha_table.data);
}
static HRESULT __stdcall discrete_transfer_factory(IUnknown **effect)
{
    static const struct discrete_transfer_properties properties =
    {
        .red_disable = 0,
        .green_disable = 0,
        .blue_disable = 0,
        .alpha_disable = 0,
        .clamp_output = 0,
    };
    static const float red_table[] = {0.0f, 1.0f};
    static const float green_table[] = {0.0f, 1.0f};
    static const float blue_table[] = {0.0f, 1.0f};
    static const float alpha_table[] = {0.0f, 1.0f};
    HRESULT hr;

    if (FAILED(hr = d2d_effect_create_impl(effect, &properties, sizeof(properties))))
        return hr;
    d2d_effect_impl_set_cleanup(*effect, discrete_transfer_cleanup);
    discrete_transfer_red_table_set(*effect, (const BYTE *)red_table, sizeof(red_table));
    discrete_transfer_green_table_set(*effect, (const BYTE *)green_table, sizeof(green_table));
    discrete_transfer_blue_table_set(*effect, (const BYTE *)blue_table, sizeof(blue_table));
    discrete_transfer_alpha_table_set(*effect, (const BYTE *)alpha_table, sizeof(alpha_table));
    return S_OK;
}

static const WCHAR displacement_map_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Displacement Map'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Displacement Map'/><Inputs><Input name='Destination'/><Input name='Source'/></Inputs>"
    L"<Property name='Scale' type='float'/>"
    L"<Property name='XChannelSelect' type='enum'/>"
    L"<Property name='YChannelSelect' type='enum'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(displacement_map, scale, FLOAT)
EFFECT_PROPERTY_RW(displacement_map, xchannel_select, ENUM)
EFFECT_PROPERTY_RW(displacement_map, ychannel_select, ENUM)
static const D2D1_PROPERTY_BINDING displacement_map_bindings[] =
{
    { L"Scale", BINDING_RW(displacement_map, scale) },
    { L"XChannelSelect", BINDING_RW(displacement_map, xchannel_select) },
    { L"YChannelSelect", BINDING_RW(displacement_map, ychannel_select) },
};
static HRESULT __stdcall displacement_map_factory(IUnknown **effect)
{
    static const struct displacement_map_properties properties =
    {
        .scale = 0.0f,
        .xchannel_select = 3,
        .ychannel_select = 3,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR distant_diffuse_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Distant-Diffuse Lighting'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Distant-Diffuse Lighting'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='Azimuth' type='float'/>"
    L"<Property name='Elevation' type='float'/>"
    L"<Property name='DiffuseConstant' type='float'/>"
    L"<Property name='SurfaceScale' type='float'/>"
    L"<Property name='Color' type='vector3'/>"
    L"<Property name='KernelUnitLength' type='vector2'/>"
    L"<Property name='ScaleMode' type='enum'/>"
    L"</Effect>";
EFFECT_PROPERTY_LIMITED(distant_diffuse, azimuth, FLOAT, float, 0.0f, 360.0f)
EFFECT_PROPERTY_LIMITED(distant_diffuse, elevation, FLOAT, float, 0.0f, 360.0f)
EFFECT_PROPERTY_LIMITED(distant_diffuse, diffuse_constant, FLOAT, float, 0.0f, 10000.0f)
EFFECT_PROPERTY_LIMITED(distant_diffuse, surface_scale, FLOAT, float, -10000.0f, 10000.0f)
EFFECT_PROPERTY_RW(distant_diffuse, color, VECTOR3)
EFFECT_PROPERTY_LIMITED(distant_diffuse, kernel_unit_length, VECTOR2, float, 0.01f, 100.0f)
EFFECT_PROPERTY_RW(distant_diffuse, scale_mode, ENUM)
static const D2D1_PROPERTY_BINDING distant_diffuse_bindings[] =
{
    { L"Azimuth", BINDING_RW(distant_diffuse, azimuth) },
    { L"Elevation", BINDING_RW(distant_diffuse, elevation) },
    { L"DiffuseConstant", BINDING_RW(distant_diffuse, diffuse_constant) },
    { L"SurfaceScale", BINDING_RW(distant_diffuse, surface_scale) },
    { L"Color", BINDING_RW(distant_diffuse, color) },
    { L"KernelUnitLength", BINDING_RW(distant_diffuse, kernel_unit_length) },
    { L"ScaleMode", BINDING_RW(distant_diffuse, scale_mode) },
};
static HRESULT __stdcall distant_diffuse_factory(IUnknown **effect)
{
    static const struct distant_diffuse_properties properties =
    {
        .azimuth = 0.0f,
        .elevation = 0.0f,
        .diffuse_constant = 1.0f,
        .surface_scale = 1.0f,
        .color = {1.0f, 1.0f, 1.0f},
        .kernel_unit_length = {1.0f, 1.0f},
        .scale_mode = 1,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR distant_specular_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Distant-Specular Lighting'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Distant-Specular Lighting'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='Azimuth' type='float'/>"
    L"<Property name='Elevation' type='float'/>"
    L"<Property name='SpecularExponent' type='float'/>"
    L"<Property name='SpecularConstant' type='float'/>"
    L"<Property name='SurfaceScale' type='float'/>"
    L"<Property name='Color' type='vector3'/>"
    L"<Property name='KernelUnitLength' type='vector2'/>"
    L"<Property name='ScaleMode' type='enum'/>"
    L"</Effect>";
EFFECT_PROPERTY_LIMITED(distant_specular, azimuth, FLOAT, float, 0.0f, 360.0f)
EFFECT_PROPERTY_LIMITED(distant_specular, elevation, FLOAT, float, 0.0f, 360.0f)
EFFECT_PROPERTY_LIMITED(distant_specular, specular_exponent, FLOAT, float, -10000.0f, 10000.0f)
EFFECT_PROPERTY_LIMITED(distant_specular, specular_constant, FLOAT, float, 0.0f, 10000.0f)
EFFECT_PROPERTY_LIMITED(distant_specular, surface_scale, FLOAT, float, -10000.0f, 10000.0f)
EFFECT_PROPERTY_RW(distant_specular, color, VECTOR3)
EFFECT_PROPERTY_LIMITED(distant_specular, kernel_unit_length, VECTOR2, float, 0.01f, 100.0f)
EFFECT_PROPERTY_RW(distant_specular, scale_mode, ENUM)
static const D2D1_PROPERTY_BINDING distant_specular_bindings[] =
{
    { L"Azimuth", BINDING_RW(distant_specular, azimuth) },
    { L"Elevation", BINDING_RW(distant_specular, elevation) },
    { L"SpecularExponent", BINDING_RW(distant_specular, specular_exponent) },
    { L"SpecularConstant", BINDING_RW(distant_specular, specular_constant) },
    { L"SurfaceScale", BINDING_RW(distant_specular, surface_scale) },
    { L"Color", BINDING_RW(distant_specular, color) },
    { L"KernelUnitLength", BINDING_RW(distant_specular, kernel_unit_length) },
    { L"ScaleMode", BINDING_RW(distant_specular, scale_mode) },
};
static HRESULT __stdcall distant_specular_factory(IUnknown **effect)
{
    static const struct distant_specular_properties properties =
    {
        .azimuth = 0.0f,
        .elevation = 0.0f,
        .specular_exponent = 1.0f,
        .specular_constant = 1.0f,
        .surface_scale = 1.0f,
        .color = {1.0f, 1.0f, 1.0f},
        .kernel_unit_length = {1.0f, 1.0f},
        .scale_mode = 1,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR dpi_compensation_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='DPI Compensation'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='DPI Compensation'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='InterpolationMode' type='enum'/>"
    L"<Property name='BorderMode' type='enum'/>"
    L"<Property name='InputDpi' type='vector2'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(dpi_compensation, interpolation_mode, ENUM)
EFFECT_PROPERTY_RW(dpi_compensation, border_mode, ENUM)
EFFECT_PROPERTY_RW(dpi_compensation, input_dpi, VECTOR2)
static const D2D1_PROPERTY_BINDING dpi_compensation_bindings[] =
{
    { L"InterpolationMode", BINDING_RW(dpi_compensation, interpolation_mode) },
    { L"BorderMode", BINDING_RW(dpi_compensation, border_mode) },
    { L"InputDpi", BINDING_RW(dpi_compensation, input_dpi) },
};
static HRESULT __stdcall dpi_compensation_factory(IUnknown **effect)
{
    static const struct dpi_compensation_properties properties =
    {
        .interpolation_mode = 1,
        .border_mode = 0,
        .input_dpi = {96.0f, 96.0f},
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR gamma_transfer_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Gamma Transfer'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Gamma Transfer'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='RedAmplitude' type='float'/>"
    L"<Property name='RedExponent' type='float'/>"
    L"<Property name='RedOffset' type='float'/>"
    L"<Property name='RedDisable' type='bool'/>"
    L"<Property name='GreenAmplitude' type='float'/>"
    L"<Property name='GreenExponent' type='float'/>"
    L"<Property name='GreenOffset' type='float'/>"
    L"<Property name='GreenDisable' type='bool'/>"
    L"<Property name='BlueAmplitude' type='float'/>"
    L"<Property name='BlueExponent' type='float'/>"
    L"<Property name='BlueOffset' type='float'/>"
    L"<Property name='BlueDisable' type='bool'/>"
    L"<Property name='AlphaAmplitude' type='float'/>"
    L"<Property name='AlphaExponent' type='float'/>"
    L"<Property name='AlphaOffset' type='float'/>"
    L"<Property name='AlphaDisable' type='bool'/>"
    L"<Property name='ClampOutput' type='bool'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(gamma_transfer, red_amplitude, FLOAT)
EFFECT_PROPERTY_RW(gamma_transfer, red_exponent, FLOAT)
EFFECT_PROPERTY_RW(gamma_transfer, red_offset, FLOAT)
EFFECT_PROPERTY_RW(gamma_transfer, red_disable, BOOL)
EFFECT_PROPERTY_RW(gamma_transfer, green_amplitude, FLOAT)
EFFECT_PROPERTY_RW(gamma_transfer, green_exponent, FLOAT)
EFFECT_PROPERTY_RW(gamma_transfer, green_offset, FLOAT)
EFFECT_PROPERTY_RW(gamma_transfer, green_disable, BOOL)
EFFECT_PROPERTY_RW(gamma_transfer, blue_amplitude, FLOAT)
EFFECT_PROPERTY_RW(gamma_transfer, blue_exponent, FLOAT)
EFFECT_PROPERTY_RW(gamma_transfer, blue_offset, FLOAT)
EFFECT_PROPERTY_RW(gamma_transfer, blue_disable, BOOL)
EFFECT_PROPERTY_RW(gamma_transfer, alpha_amplitude, FLOAT)
EFFECT_PROPERTY_RW(gamma_transfer, alpha_exponent, FLOAT)
EFFECT_PROPERTY_RW(gamma_transfer, alpha_offset, FLOAT)
EFFECT_PROPERTY_RW(gamma_transfer, alpha_disable, BOOL)
EFFECT_PROPERTY_RW(gamma_transfer, clamp_output, BOOL)
static const D2D1_PROPERTY_BINDING gamma_transfer_bindings[] =
{
    { L"RedAmplitude", BINDING_RW(gamma_transfer, red_amplitude) },
    { L"RedExponent", BINDING_RW(gamma_transfer, red_exponent) },
    { L"RedOffset", BINDING_RW(gamma_transfer, red_offset) },
    { L"RedDisable", BINDING_RW(gamma_transfer, red_disable) },
    { L"GreenAmplitude", BINDING_RW(gamma_transfer, green_amplitude) },
    { L"GreenExponent", BINDING_RW(gamma_transfer, green_exponent) },
    { L"GreenOffset", BINDING_RW(gamma_transfer, green_offset) },
    { L"GreenDisable", BINDING_RW(gamma_transfer, green_disable) },
    { L"BlueAmplitude", BINDING_RW(gamma_transfer, blue_amplitude) },
    { L"BlueExponent", BINDING_RW(gamma_transfer, blue_exponent) },
    { L"BlueOffset", BINDING_RW(gamma_transfer, blue_offset) },
    { L"BlueDisable", BINDING_RW(gamma_transfer, blue_disable) },
    { L"AlphaAmplitude", BINDING_RW(gamma_transfer, alpha_amplitude) },
    { L"AlphaExponent", BINDING_RW(gamma_transfer, alpha_exponent) },
    { L"AlphaOffset", BINDING_RW(gamma_transfer, alpha_offset) },
    { L"AlphaDisable", BINDING_RW(gamma_transfer, alpha_disable) },
    { L"ClampOutput", BINDING_RW(gamma_transfer, clamp_output) },
};
static HRESULT __stdcall gamma_transfer_factory(IUnknown **effect)
{
    static const struct gamma_transfer_properties properties =
    {
        .red_amplitude = 1.0f,
        .red_exponent = 1.0f,
        .red_offset = 0.0f,
        .red_disable = 0,
        .green_amplitude = 1.0f,
        .green_exponent = 1.0f,
        .green_offset = 0.0f,
        .green_disable = 0,
        .blue_amplitude = 1.0f,
        .blue_exponent = 1.0f,
        .blue_offset = 0.0f,
        .blue_disable = 0,
        .alpha_amplitude = 1.0f,
        .alpha_exponent = 1.0f,
        .alpha_offset = 0.0f,
        .alpha_disable = 0,
        .clamp_output = 0,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR histogram_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Histogram'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Histogram'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='NumBins' type='uint32'/>"
    L"<Property name='ChannelSelect' type='enum'/>"
    L"<Property name='HistogramOutput' type='blob'/>"
    L"</Effect>";
EFFECT_PROPERTY_LIMITED(histogram, num_bins, UINT32, UINT32, 2, 1024)
EFFECT_PROPERTY_RW(histogram, channel_select, ENUM)
EFFECT_BLOB_GET(histogram, histogram_output)
static const D2D1_PROPERTY_BINDING histogram_bindings[] =
{
    { L"NumBins", BINDING_RW(histogram, num_bins) },
    { L"ChannelSelect", BINDING_RW(histogram, channel_select) },
    { L"HistogramOutput", NULL, histogram_histogram_output_get },
};
static void histogram_cleanup(void *data)
{
    struct histogram_properties *props = data;

    free(props->histogram_output.data);
}
static HRESULT __stdcall histogram_factory(IUnknown **effect)
{
    static const struct histogram_properties properties =
    {
        .num_bins = 256,
        .channel_select = 0,
    };
    HRESULT hr;

    if (FAILED(hr = d2d_effect_create_impl(effect, &properties, sizeof(properties))))
        return hr;
    d2d_effect_impl_set_cleanup(*effect, histogram_cleanup);
    return S_OK;
}

static const WCHAR linear_transfer_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Linear Transfer'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Linear Transfer'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='RedYIntercept' type='float'/>"
    L"<Property name='RedSlope' type='float'/>"
    L"<Property name='RedDisable' type='bool'/>"
    L"<Property name='GreenYIntercept' type='float'/>"
    L"<Property name='GreenSlope' type='float'/>"
    L"<Property name='GreenDisable' type='bool'/>"
    L"<Property name='BlueYIntercept' type='float'/>"
    L"<Property name='BlueSlope' type='float'/>"
    L"<Property name='BlueDisable' type='bool'/>"
    L"<Property name='AlphaYIntercept' type='float'/>"
    L"<Property name='AlphaSlope' type='float'/>"
    L"<Property name='AlphaDisable' type='bool'/>"
    L"<Property name='ClampOutput' type='bool'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(linear_transfer, red_yintercept, FLOAT)
EFFECT_PROPERTY_RW(linear_transfer, red_slope, FLOAT)
EFFECT_PROPERTY_RW(linear_transfer, red_disable, BOOL)
EFFECT_PROPERTY_RW(linear_transfer, green_yintercept, FLOAT)
EFFECT_PROPERTY_RW(linear_transfer, green_slope, FLOAT)
EFFECT_PROPERTY_RW(linear_transfer, green_disable, BOOL)
EFFECT_PROPERTY_RW(linear_transfer, blue_yintercept, FLOAT)
EFFECT_PROPERTY_RW(linear_transfer, blue_slope, FLOAT)
EFFECT_PROPERTY_RW(linear_transfer, blue_disable, BOOL)
EFFECT_PROPERTY_RW(linear_transfer, alpha_yintercept, FLOAT)
EFFECT_PROPERTY_RW(linear_transfer, alpha_slope, FLOAT)
EFFECT_PROPERTY_RW(linear_transfer, alpha_disable, BOOL)
EFFECT_PROPERTY_RW(linear_transfer, clamp_output, BOOL)
static const D2D1_PROPERTY_BINDING linear_transfer_bindings[] =
{
    { L"RedYIntercept", BINDING_RW(linear_transfer, red_yintercept) },
    { L"RedSlope", BINDING_RW(linear_transfer, red_slope) },
    { L"RedDisable", BINDING_RW(linear_transfer, red_disable) },
    { L"GreenYIntercept", BINDING_RW(linear_transfer, green_yintercept) },
    { L"GreenSlope", BINDING_RW(linear_transfer, green_slope) },
    { L"GreenDisable", BINDING_RW(linear_transfer, green_disable) },
    { L"BlueYIntercept", BINDING_RW(linear_transfer, blue_yintercept) },
    { L"BlueSlope", BINDING_RW(linear_transfer, blue_slope) },
    { L"BlueDisable", BINDING_RW(linear_transfer, blue_disable) },
    { L"AlphaYIntercept", BINDING_RW(linear_transfer, alpha_yintercept) },
    { L"AlphaSlope", BINDING_RW(linear_transfer, alpha_slope) },
    { L"AlphaDisable", BINDING_RW(linear_transfer, alpha_disable) },
    { L"ClampOutput", BINDING_RW(linear_transfer, clamp_output) },
};
static HRESULT __stdcall linear_transfer_factory(IUnknown **effect)
{
    static const struct linear_transfer_properties properties =
    {
        .red_yintercept = 0.0f,
        .red_slope = 1.0f,
        .red_disable = 0,
        .green_yintercept = 0.0f,
        .green_slope = 1.0f,
        .green_disable = 0,
        .blue_yintercept = 0.0f,
        .blue_slope = 1.0f,
        .blue_disable = 0,
        .alpha_yintercept = 0.0f,
        .alpha_slope = 1.0f,
        .alpha_disable = 0,
        .clamp_output = 0,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR luminance_to_alpha_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Luminance to Alpha'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Luminance to Alpha'/><Inputs><Input name='Source'/></Inputs>"
    L"</Effect>";
static HRESULT __stdcall luminance_to_alpha_factory(IUnknown **effect)
{
    static const struct luminance_to_alpha_properties properties =
    {
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR morphology_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Morphology'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Morphology'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='Mode' type='enum'/>"
    L"<Property name='Width' type='uint32'/>"
    L"<Property name='Height' type='uint32'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(morphology, mode, ENUM)
EFFECT_PROPERTY_LIMITED(morphology, width, UINT32, UINT32, 1, 100)
EFFECT_PROPERTY_LIMITED(morphology, height, UINT32, UINT32, 1, 100)
static const D2D1_PROPERTY_BINDING morphology_bindings[] =
{
    { L"Mode", BINDING_RW(morphology, mode) },
    { L"Width", BINDING_RW(morphology, width) },
    { L"Height", BINDING_RW(morphology, height) },
};
static HRESULT __stdcall morphology_factory(IUnknown **effect)
{
    static const struct morphology_properties properties =
    {
        .mode = 0,
        .width = 1,
        .height = 1,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR opacity_metadata_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Opacity Metadata'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Opacity Metadata'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='InputOpaqueRect' type='vector4'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(opacity_metadata, input_opaque_rect, VECTOR4)
static const D2D1_PROPERTY_BINDING opacity_metadata_bindings[] =
{
    { L"InputOpaqueRect", BINDING_RW(opacity_metadata, input_opaque_rect) },
};
static HRESULT __stdcall opacity_metadata_factory(IUnknown **effect)
{
    static const struct opacity_metadata_properties properties =
    {
        .input_opaque_rect = {-INFINITY, -INFINITY, INFINITY, INFINITY},
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR point_diffuse_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Point-Diffuse Lighting'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Point-Diffuse Lighting'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='LightPosition' type='vector3'/>"
    L"<Property name='DiffuseConstant' type='float'/>"
    L"<Property name='SurfaceScale' type='float'/>"
    L"<Property name='Color' type='vector3'/>"
    L"<Property name='KernelUnitLength' type='vector2'/>"
    L"<Property name='ScaleMode' type='enum'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(point_diffuse, light_position, VECTOR3)
EFFECT_PROPERTY_LIMITED(point_diffuse, diffuse_constant, FLOAT, float, 0.0f, 10000.0f)
EFFECT_PROPERTY_LIMITED(point_diffuse, surface_scale, FLOAT, float, -10000.0f, 10000.0f)
EFFECT_PROPERTY_RW(point_diffuse, color, VECTOR3)
EFFECT_PROPERTY_LIMITED(point_diffuse, kernel_unit_length, VECTOR2, float, 0.01f, 100.0f)
EFFECT_PROPERTY_RW(point_diffuse, scale_mode, ENUM)
static const D2D1_PROPERTY_BINDING point_diffuse_bindings[] =
{
    { L"LightPosition", BINDING_RW(point_diffuse, light_position) },
    { L"DiffuseConstant", BINDING_RW(point_diffuse, diffuse_constant) },
    { L"SurfaceScale", BINDING_RW(point_diffuse, surface_scale) },
    { L"Color", BINDING_RW(point_diffuse, color) },
    { L"KernelUnitLength", BINDING_RW(point_diffuse, kernel_unit_length) },
    { L"ScaleMode", BINDING_RW(point_diffuse, scale_mode) },
};
static HRESULT __stdcall point_diffuse_factory(IUnknown **effect)
{
    static const struct point_diffuse_properties properties =
    {
        .light_position = {0.0f, 0.0f, 0.0f},
        .diffuse_constant = 1.0f,
        .surface_scale = 1.0f,
        .color = {1.0f, 1.0f, 1.0f},
        .kernel_unit_length = {1.0f, 1.0f},
        .scale_mode = 1,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR premultiply_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Premultiply'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Premultiply'/><Inputs><Input name='Source'/></Inputs>"
    L"</Effect>";
static HRESULT __stdcall premultiply_factory(IUnknown **effect)
{
    static const struct premultiply_properties properties =
    {
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR spot_diffuse_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Spot-Diffuse Lighting'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Spot-Diffuse Lighting'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='LightPosition' type='vector3'/>"
    L"<Property name='PointsAt' type='vector3'/>"
    L"<Property name='Focus' type='float'/>"
    L"<Property name='LimitingConeAngle' type='float'/>"
    L"<Property name='DiffuseConstant' type='float'/>"
    L"<Property name='SurfaceScale' type='float'/>"
    L"<Property name='Color' type='vector3'/>"
    L"<Property name='KernelUnitLength' type='vector2'/>"
    L"<Property name='ScaleMode' type='enum'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(spot_diffuse, light_position, VECTOR3)
EFFECT_PROPERTY_RW(spot_diffuse, points_at, VECTOR3)
EFFECT_PROPERTY_LIMITED(spot_diffuse, focus, FLOAT, float, -10000.0f, 10000.0f)
EFFECT_PROPERTY_LIMITED(spot_diffuse, limiting_cone_angle, FLOAT, float, -90.0f, 90.0f)
EFFECT_PROPERTY_LIMITED(spot_diffuse, diffuse_constant, FLOAT, float, 0.0f, 10000.0f)
EFFECT_PROPERTY_LIMITED(spot_diffuse, surface_scale, FLOAT, float, -10000.0f, 10000.0f)
EFFECT_PROPERTY_RW(spot_diffuse, color, VECTOR3)
EFFECT_PROPERTY_LIMITED(spot_diffuse, kernel_unit_length, VECTOR2, float, 0.01f, 100.0f)
EFFECT_PROPERTY_RW(spot_diffuse, scale_mode, ENUM)
static const D2D1_PROPERTY_BINDING spot_diffuse_bindings[] =
{
    { L"LightPosition", BINDING_RW(spot_diffuse, light_position) },
    { L"PointsAt", BINDING_RW(spot_diffuse, points_at) },
    { L"Focus", BINDING_RW(spot_diffuse, focus) },
    { L"LimitingConeAngle", BINDING_RW(spot_diffuse, limiting_cone_angle) },
    { L"DiffuseConstant", BINDING_RW(spot_diffuse, diffuse_constant) },
    { L"SurfaceScale", BINDING_RW(spot_diffuse, surface_scale) },
    { L"Color", BINDING_RW(spot_diffuse, color) },
    { L"KernelUnitLength", BINDING_RW(spot_diffuse, kernel_unit_length) },
    { L"ScaleMode", BINDING_RW(spot_diffuse, scale_mode) },
};
static HRESULT __stdcall spot_diffuse_factory(IUnknown **effect)
{
    static const struct spot_diffuse_properties properties =
    {
        .light_position = {0.0f, 0.0f, 0.0f},
        .points_at = {0.0f, 0.0f, 0.0f},
        .focus = 1.0f,
        .limiting_cone_angle = 90.0f,
        .diffuse_constant = 1.0f,
        .surface_scale = 1.0f,
        .color = {1.0f, 1.0f, 1.0f},
        .kernel_unit_length = {1.0f, 1.0f},
        .scale_mode = 1,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR spot_specular_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Spot-Specular Lighting'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Spot-Specular Lighting'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='LightPosition' type='vector3'/>"
    L"<Property name='PointsAt' type='vector3'/>"
    L"<Property name='Focus' type='float'/>"
    L"<Property name='LimitingConeAngle' type='float'/>"
    L"<Property name='SpecularExponent' type='float'/>"
    L"<Property name='SpecularConstant' type='float'/>"
    L"<Property name='SurfaceScale' type='float'/>"
    L"<Property name='Color' type='vector3'/>"
    L"<Property name='KernelUnitLength' type='vector2'/>"
    L"<Property name='ScaleMode' type='enum'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(spot_specular, light_position, VECTOR3)
EFFECT_PROPERTY_RW(spot_specular, points_at, VECTOR3)
EFFECT_PROPERTY_LIMITED(spot_specular, focus, FLOAT, float, -10000.0f, 10000.0f)
EFFECT_PROPERTY_LIMITED(spot_specular, limiting_cone_angle, FLOAT, float, -90.0f, 90.0f)
EFFECT_PROPERTY_LIMITED(spot_specular, specular_exponent, FLOAT, float, -10000.0f, 10000.0f)
EFFECT_PROPERTY_LIMITED(spot_specular, specular_constant, FLOAT, float, 0.0f, 10000.0f)
EFFECT_PROPERTY_LIMITED(spot_specular, surface_scale, FLOAT, float, -10000.0f, 10000.0f)
EFFECT_PROPERTY_RW(spot_specular, color, VECTOR3)
EFFECT_PROPERTY_LIMITED(spot_specular, kernel_unit_length, VECTOR2, float, 0.01f, 100.0f)
EFFECT_PROPERTY_RW(spot_specular, scale_mode, ENUM)
static const D2D1_PROPERTY_BINDING spot_specular_bindings[] =
{
    { L"LightPosition", BINDING_RW(spot_specular, light_position) },
    { L"PointsAt", BINDING_RW(spot_specular, points_at) },
    { L"Focus", BINDING_RW(spot_specular, focus) },
    { L"LimitingConeAngle", BINDING_RW(spot_specular, limiting_cone_angle) },
    { L"SpecularExponent", BINDING_RW(spot_specular, specular_exponent) },
    { L"SpecularConstant", BINDING_RW(spot_specular, specular_constant) },
    { L"SurfaceScale", BINDING_RW(spot_specular, surface_scale) },
    { L"Color", BINDING_RW(spot_specular, color) },
    { L"KernelUnitLength", BINDING_RW(spot_specular, kernel_unit_length) },
    { L"ScaleMode", BINDING_RW(spot_specular, scale_mode) },
};
static HRESULT __stdcall spot_specular_factory(IUnknown **effect)
{
    static const struct spot_specular_properties properties =
    {
        .light_position = {0.0f, 0.0f, 0.0f},
        .points_at = {0.0f, 0.0f, 0.0f},
        .focus = 1.0f,
        .limiting_cone_angle = 90.0f,
        .specular_exponent = 1.0f,
        .specular_constant = 1.0f,
        .surface_scale = 1.0f,
        .color = {1.0f, 1.0f, 1.0f},
        .kernel_unit_length = {1.0f, 1.0f},
        .scale_mode = 1,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR table_transfer_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Table Transfer'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Table Transfer'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='RedTable' type='blob'/>"
    L"<Property name='RedDisable' type='bool'/>"
    L"<Property name='GreenTable' type='blob'/>"
    L"<Property name='GreenDisable' type='bool'/>"
    L"<Property name='BlueTable' type='blob'/>"
    L"<Property name='BlueDisable' type='bool'/>"
    L"<Property name='AlphaTable' type='blob'/>"
    L"<Property name='AlphaDisable' type='bool'/>"
    L"<Property name='ClampOutput' type='bool'/>"
    L"</Effect>";
EFFECT_BLOB_RW(table_transfer, red_table)
EFFECT_PROPERTY_RW(table_transfer, red_disable, BOOL)
EFFECT_BLOB_RW(table_transfer, green_table)
EFFECT_PROPERTY_RW(table_transfer, green_disable, BOOL)
EFFECT_BLOB_RW(table_transfer, blue_table)
EFFECT_PROPERTY_RW(table_transfer, blue_disable, BOOL)
EFFECT_BLOB_RW(table_transfer, alpha_table)
EFFECT_PROPERTY_RW(table_transfer, alpha_disable, BOOL)
EFFECT_PROPERTY_RW(table_transfer, clamp_output, BOOL)
static const D2D1_PROPERTY_BINDING table_transfer_bindings[] =
{
    { L"RedTable", BINDING_RW(table_transfer, red_table) },
    { L"RedDisable", BINDING_RW(table_transfer, red_disable) },
    { L"GreenTable", BINDING_RW(table_transfer, green_table) },
    { L"GreenDisable", BINDING_RW(table_transfer, green_disable) },
    { L"BlueTable", BINDING_RW(table_transfer, blue_table) },
    { L"BlueDisable", BINDING_RW(table_transfer, blue_disable) },
    { L"AlphaTable", BINDING_RW(table_transfer, alpha_table) },
    { L"AlphaDisable", BINDING_RW(table_transfer, alpha_disable) },
    { L"ClampOutput", BINDING_RW(table_transfer, clamp_output) },
};
static void table_transfer_cleanup(void *data)
{
    struct table_transfer_properties *props = data;

    free(props->red_table.data);
    free(props->green_table.data);
    free(props->blue_table.data);
    free(props->alpha_table.data);
}
static HRESULT __stdcall table_transfer_factory(IUnknown **effect)
{
    static const struct table_transfer_properties properties =
    {
        .red_disable = 0,
        .green_disable = 0,
        .blue_disable = 0,
        .alpha_disable = 0,
        .clamp_output = 0,
    };
    static const float red_table[] = {0.0f, 1.0f};
    static const float green_table[] = {0.0f, 1.0f};
    static const float blue_table[] = {0.0f, 1.0f};
    static const float alpha_table[] = {0.0f, 1.0f};
    HRESULT hr;

    if (FAILED(hr = d2d_effect_create_impl(effect, &properties, sizeof(properties))))
        return hr;
    d2d_effect_impl_set_cleanup(*effect, table_transfer_cleanup);
    table_transfer_red_table_set(*effect, (const BYTE *)red_table, sizeof(red_table));
    table_transfer_green_table_set(*effect, (const BYTE *)green_table, sizeof(green_table));
    table_transfer_blue_table_set(*effect, (const BYTE *)blue_table, sizeof(blue_table));
    table_transfer_alpha_table_set(*effect, (const BYTE *)alpha_table, sizeof(alpha_table));
    return S_OK;
}

static const WCHAR tile_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Tile'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Tile'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='Rect' type='vector4'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(tile, rect, VECTOR4)
static const D2D1_PROPERTY_BINDING tile_bindings[] =
{
    { L"Rect", BINDING_RW(tile, rect) },
};
static HRESULT __stdcall tile_factory(IUnknown **effect)
{
    static const struct tile_properties properties =
    {
        .rect = {0.0f, 0.0f, 100.0f, 100.0f},
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR turbulence_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Turbulence'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Turbulence'/><Inputs/>"
    L"<Property name='Offset' type='vector2'/>"
    L"<Property name='Size' type='vector2'/>"
    L"<Property name='BaseFrequency' type='vector2'/>"
    L"<Property name='NumOctaves' type='uint32'/>"
    L"<Property name='Seed' type='int32'/>"
    L"<Property name='Noise' type='enum'/>"
    L"<Property name='Stitchable' type='bool'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(turbulence, offset, VECTOR2)
EFFECT_PROPERTY_LIMITED(turbulence, size, VECTOR2, float, 0.0f, FLT_MAX)
EFFECT_PROPERTY_LIMITED(turbulence, base_frequency, VECTOR2, float, 0.0f, 1000.0f)
EFFECT_PROPERTY_LIMITED(turbulence, num_octaves, UINT32, UINT32, 1, 15)
EFFECT_PROPERTY_LIMITED(turbulence, seed, INT32, INT32, -10000, 10000)
EFFECT_PROPERTY_RW(turbulence, noise, ENUM)
EFFECT_PROPERTY_RW(turbulence, stitchable, BOOL)
static const D2D1_PROPERTY_BINDING turbulence_bindings[] =
{
    { L"Offset", BINDING_RW(turbulence, offset) },
    { L"Size", BINDING_RW(turbulence, size) },
    { L"BaseFrequency", BINDING_RW(turbulence, base_frequency) },
    { L"NumOctaves", BINDING_RW(turbulence, num_octaves) },
    { L"Seed", BINDING_RW(turbulence, seed) },
    { L"Noise", BINDING_RW(turbulence, noise) },
    { L"Stitchable", BINDING_RW(turbulence, stitchable) },
};
static HRESULT __stdcall turbulence_factory(IUnknown **effect)
{
    static const struct turbulence_properties properties =
    {
        .offset = {0.0f, 0.0f},
        .size = {512.0f, 512.0f},
        .base_frequency = {0.01f, 0.01f},
        .num_octaves = 1,
        .seed = 0,
        .noise = 0,
        .stitchable = 0,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR un_premultiply_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='UnPremultiply'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='UnPremultiply'/><Inputs><Input name='Source'/></Inputs>"
    L"</Effect>";
static HRESULT __stdcall un_premultiply_factory(IUnknown **effect)
{
    static const struct un_premultiply_properties properties =
    {
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR ycbcr_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='YCbCr'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='YCbCr'/><Inputs><Input name='Destination'/><Input name='Source'/></Inputs>"
    L"<Property name='ChromaSubsampling' type='enum'/>"
    L"<Property name='TransformMatrix' type='matrix3x2'/>"
    L"<Property name='InterpolationMode' type='enum'/>"
    L"</Effect>";
EFFECT_PROPERTY_RW(ycbcr, chroma_subsampling, ENUM)
EFFECT_PROPERTY_RW(ycbcr, transform_matrix, MATRIX_3X2)
EFFECT_PROPERTY_RW(ycbcr, interpolation_mode, ENUM)
static const D2D1_PROPERTY_BINDING ycbcr_bindings[] =
{
    { L"ChromaSubsampling", BINDING_RW(ycbcr, chroma_subsampling) },
    { L"TransformMatrix", BINDING_RW(ycbcr, transform_matrix) },
    { L"InterpolationMode", BINDING_RW(ycbcr, interpolation_mode) },
};
static HRESULT __stdcall ycbcr_factory(IUnknown **effect)
{
    static const struct ycbcr_properties properties =
    {
        .chroma_subsampling = 0,
        .transform_matrix = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
        .interpolation_mode = 1,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

static const WCHAR highlights_shadows_description[] =
    L"<?xml version='1.0'?><Effect><Property name='DisplayName' type='string' value='Highlights and Shadows'/><Property name='Author' type='string' value='MyOS'/>"
    L"<Property name='Category' type='string' value='MyOS'/><Property name='Description' type='string' value='Highlights and Shadows'/><Inputs><Input name='Source'/></Inputs>"
    L"<Property name='Highlights' type='float'/>"
    L"<Property name='Shadows' type='float'/>"
    L"<Property name='Clarity' type='float'/>"
    L"<Property name='InputGamma' type='enum'/>"
    L"<Property name='MaskBlurRadius' type='float'/>"
    L"</Effect>";
EFFECT_PROPERTY_LIMITED(highlights_shadows, highlights, FLOAT, float, -1.0f, 1.0f)
EFFECT_PROPERTY_LIMITED(highlights_shadows, shadows, FLOAT, float, -1.0f, 1.0f)
EFFECT_PROPERTY_LIMITED(highlights_shadows, clarity, FLOAT, float, -1.0f, 1.0f)
EFFECT_PROPERTY_RW(highlights_shadows, input_gamma, ENUM)
EFFECT_PROPERTY_LIMITED(highlights_shadows, mask_blur_radius, FLOAT, float, 0.0f, 10.0f)
static const D2D1_PROPERTY_BINDING highlights_shadows_bindings[] =
{
    { L"Highlights", BINDING_RW(highlights_shadows, highlights) },
    { L"Shadows", BINDING_RW(highlights_shadows, shadows) },
    { L"Clarity", BINDING_RW(highlights_shadows, clarity) },
    { L"InputGamma", BINDING_RW(highlights_shadows, input_gamma) },
    { L"MaskBlurRadius", BINDING_RW(highlights_shadows, mask_blur_radius) },
};
static HRESULT __stdcall highlights_shadows_factory(IUnknown **effect)
{
    static const struct highlights_shadows_properties properties =
    {
        .highlights = 0.0f,
        .shadows = 0.0f,
        .clarity = 0.0f,
        .input_gamma = 1,
        .mask_blur_radius = 1.25f,
    };
    return d2d_effect_create_impl(effect, &properties, sizeof(properties));
}

#define D2D_MORE_EFFECTS(entry) \
        entry(&CLSID_D2D13DTransform, X2(_3d_transform)) \
        entry(&CLSID_D2D1Atlas, X2(atlas)) \
        entry(&CLSID_D2D1BitmapSource, X2(bitmap_source)) \
        entry(&CLSID_D2D1Border, X2(border)) \
        entry(&CLSID_D2D1ColorManagement, X2(color_management)) \
        entry(&CLSID_D2D1ConvolveMatrix, X2(convolve_matrix)) \
        entry(&CLSID_D2D1DiscreteTransfer, X2(discrete_transfer)) \
        entry(&CLSID_D2D1DisplacementMap, X2(displacement_map)) \
        entry(&CLSID_D2D1DistantDiffuse, X2(distant_diffuse)) \
        entry(&CLSID_D2D1DistantSpecular, X2(distant_specular)) \
        entry(&CLSID_D2D1DpiCompensation, X2(dpi_compensation)) \
        entry(&CLSID_D2D1GammaTransfer, X2(gamma_transfer)) \
        entry(&CLSID_D2D1Histogram, X2(histogram)) \
        entry(&CLSID_D2D1LinearTransfer, X2(linear_transfer)) \
        entry(&CLSID_D2D1LuminanceToAlpha, X(luminance_to_alpha)) \
        entry(&CLSID_D2D1Morphology, X2(morphology)) \
        entry(&CLSID_D2D1OpacityMetadata, X2(opacity_metadata)) \
        entry(&CLSID_D2D1PointDiffuse, X2(point_diffuse)) \
        entry(&CLSID_D2D1Premultiply, X(premultiply)) \
        entry(&CLSID_D2D1SpotDiffuse, X2(spot_diffuse)) \
        entry(&CLSID_D2D1SpotSpecular, X2(spot_specular)) \
        entry(&CLSID_D2D1TableTransfer, X2(table_transfer)) \
        entry(&CLSID_D2D1Tile, X2(tile)) \
        entry(&CLSID_D2D1Turbulence, X2(turbulence)) \
        entry(&CLSID_D2D1UnPremultiply, X(un_premultiply)) \
        entry(&CLSID_D2D1YCbCr, X2(ycbcr)) \
        entry(&CLSID_D2D1HighlightsShadows, X2(highlights_shadows)) \

#endif
