/* Weststar SDL Browser — gfx: image surfaces and PNG output.
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "gfx-private.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <unistd.h>
#include <string.h>

/* Returned for a failed create, so callers can check the status as with
 * Cairo instead of handling NULL. Never freed. */
gfx_surface_t *
gfx_surface_nil(gfx_status_t status)
{
    static gfx_surface_t nil_memory = { .ref = -1, .status = GFX_STATUS_NO_MEMORY,
                                        .format = GFX_FORMAT_INVALID,
                                        .dev_sx = 1, .dev_sy = 1 };
    static gfx_surface_t nil_size = { .ref = -1, .status = GFX_STATUS_INVALID_SIZE,
                                      .format = GFX_FORMAT_INVALID,
                                      .dev_sx = 1, .dev_sy = 1 };
    static gfx_surface_t nil_format = { .ref = -1, .status = GFX_STATUS_INVALID_FORMAT,
                                        .format = GFX_FORMAT_INVALID,
                                        .dev_sx = 1, .dev_sy = 1 };
    switch (status) {
    case GFX_STATUS_INVALID_SIZE:   return &nil_size;
    case GFX_STATUS_INVALID_FORMAT: return &nil_format;
    default:                        return &nil_memory;
    }
}

static int
bytes_per_pixel(gfx_format_t format)
{
    return format == GFX_FORMAT_A8 ? 1 : 4;
}

int
gfx_format_stride_for_width(gfx_format_t format, int width)
{
    if (format != GFX_FORMAT_ARGB32 && format != GFX_FORMAT_RGB24 &&
        format != GFX_FORMAT_A8)
        return -1;
    if (width < 0 || width > (INT_MAX - 3) / 4)
        return -1;
    return (width * bytes_per_pixel(format) + 3) & ~3;
}

static gfx_surface_t *
surface_new(gfx_format_t format, int width, int height)
{
    gfx_surface_t *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->ref = 1;
    s->format = format;
    s->width = width;
    s->height = height;
    s->dev_sx = s->dev_sy = 1;
    return s;
}

gfx_surface_t *
gfx_image_surface_create(gfx_format_t format, int width, int height)
{
    int stride = gfx_format_stride_for_width(format, width);
    if (stride < 0)
        return gfx_surface_nil(format == GFX_FORMAT_INVALID ?
                               GFX_STATUS_INVALID_FORMAT :
                               GFX_STATUS_INVALID_SIZE);
    if (height < 0 || (height > 0 && (size_t)stride > SIZE_MAX / (size_t)height))
        return gfx_surface_nil(GFX_STATUS_INVALID_SIZE);
    gfx_surface_t *s = surface_new(format, width, height);
    if (!s)
        return gfx_surface_nil(GFX_STATUS_NO_MEMORY);
    s->stride = stride;
    size_t bytes = (size_t)stride * (size_t)height;
    s->data = calloc(bytes ? bytes : 1, 1);
    if (!s->data) {
        free(s);
        return gfx_surface_nil(GFX_STATUS_NO_MEMORY);
    }
    s->owns_data = 1;
    return s;
}

gfx_surface_t *
gfx_image_surface_create_for_data(unsigned char *data, gfx_format_t format,
                                  int width, int height, int stride)
{
    int min_stride = gfx_format_stride_for_width(format, width);
    if (min_stride < 0)
        return gfx_surface_nil(GFX_STATUS_INVALID_FORMAT);
    if (height < 0 || stride < width * bytes_per_pixel(format) ||
        (stride & 3) != 0)
        return gfx_surface_nil(GFX_STATUS_INVALID_SIZE);
    gfx_surface_t *s = surface_new(format, width, height);
    if (!s)
        return gfx_surface_nil(GFX_STATUS_NO_MEMORY);
    s->stride = stride;
    s->data = data;
    return s;
}

gfx_surface_t *
gfx_surface_reference(gfx_surface_t *s)
{
    if (s && s->ref > 0)
        s->ref++;
    return s;
}

void
gfx_surface_destroy(gfx_surface_t *s)
{
    if (!s || s->ref <= 0)
        return;
    if (--s->ref > 0)
        return;
    if (s->owns_data == 2)
        munmap(s->data - 8, (size_t)s->stride * s->height + 8);
    else if (s->owns_data)
        free(s->data);
    free(s);
}

gfx_status_t
gfx_surface_status(const gfx_surface_t *s)
{
    return s ? s->status : GFX_STATUS_NO_MEMORY;
}

unsigned char *
gfx_image_surface_get_data(gfx_surface_t *s)
{
    return s ? s->data : NULL;
}

int
gfx_image_surface_get_width(const gfx_surface_t *s)
{
    return s ? s->width : 0;
}

int
gfx_image_surface_get_height(const gfx_surface_t *s)
{
    return s ? s->height : 0;
}

int
gfx_image_surface_get_stride(const gfx_surface_t *s)
{
    return s ? s->stride : 0;
}

void
gfx_surface_flush(gfx_surface_t *s)
{
    (void)s;
}

void
gfx_surface_mark_dirty(gfx_surface_t *s)
{
    if (s && s->ref > 0)
        s->opacity = 0;
}

int
gfx_surface_is_opaque(gfx_surface_t *s)
{
    if (!s || !s->data)
        return 0;
    if (s->format == GFX_FORMAT_RGB24)
        return 1;
    if (s->format != GFX_FORMAT_ARGB32)
        return 0;
    if (s->opacity == 0) {
        int opaque = 1;
        for (int y = 0; y < s->height && opaque; y++) {
            const uint32_t *row = (const uint32_t *)(const void *)
                (s->data + (size_t)y * (size_t)s->stride);
            for (int x = 0; x < s->width; x++)
                if ((row[x] >> 24) != 0xff) {
                    opaque = 0;
                    break;
                }
        }
        if (s->ref > 0)
            s->opacity = opaque ? 1 : 2;
        return opaque;
    }
    return s->opacity == 1;
}

void
gfx_surface_set_device_offset(gfx_surface_t *s, double x, double y)
{
    if (!s || s->ref <= 0)
        return;
    s->dev_x = x;
    s->dev_y = y;
}

void
gfx_surface_get_device_offset(const gfx_surface_t *s, double *x, double *y)
{
    if (x) *x = s ? s->dev_x : 0;
    if (y) *y = s ? s->dev_y : 0;
}

void
gfx_surface_set_device_scale(gfx_surface_t *s, double sx, double sy)
{
    if (!s || s->ref <= 0 || sx == 0 || sy == 0)
        return;
    s->dev_sx = sx;
    s->dev_sy = sy;
}

void
gfx_surface_get_device_scale(const gfx_surface_t *s, double *sx, double *sy)
{
    if (sx) *sx = s ? s->dev_sx : 1;
    if (sy) *sy = s ? s->dev_sy : 1;
}


/* Read-only, immutable C02a replay file: little-endian width, height,
 * followed by premultiplied BGRA. i486 is little-endian. File-backed pages
 * can be reclaimed without swap. This is a source surface, never a target. */
gfx_surface_t *
m04b_gfx_map_bgra(const char *path, int width, int height)
{
    if (!path || width <= 0 || height <= 0 || width > 4096 || height > 4096)
        return NULL;
    size_t payload = (size_t)width * height * 4;
    if (payload > 4u * 1024u * 1024u) return NULL;
    size_t len = payload + 8;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size != (off_t)len) {
        close(fd); return NULL;
    }
    unsigned char *base = mmap(NULL, len, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (base == MAP_FAILED) return NULL;
    uint32_t dims[2];
    memcpy(dims, base, 8);
    if (dims[0] != (uint32_t)width || dims[1] != (uint32_t)height) {
        munmap(base, len); return NULL;
    }
    gfx_surface_t *surf = gfx_image_surface_create_for_data(base + 8,
        GFX_FORMAT_ARGB32, width, height, width * 4);
    if (gfx_surface_status(surf) != GFX_STATUS_SUCCESS) {
        gfx_surface_destroy(surf); munmap(base, len); return NULL;
    }
    surf->owns_data = 2;
    return surf;
}
