/*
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

HRESULT tree_device_create(IUnknown *rendering_device, unsigned int version, REFIID iid, void **device);

/* tree.c for compositor.c: visuals by their IDCompositionVisual */
HRESULT tree_visual_create(IUnknown **visual);
void tree_visual_place(IUnknown *visual, float x, float y, float width, float height, float relative_x, float relative_y,
        float relative_width, float relative_height, float opacity, BOOL hidden);
void tree_visual_fill(IUnknown *visual, const D2D_COLOR_F *color);
HRESULT tree_visual_add(IUnknown *parent, IUnknown *child, IUnknown *sibling, BOOL above);
void tree_visual_remove(IUnknown *parent, IUnknown *child);
HRESULT tree_open_shared_target(IUnknown *device, HANDLE handle, IUnknown **target);
