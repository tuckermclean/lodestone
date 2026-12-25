/* Weststar SDL Browser — decoded-image texture abstraction.
 * Refcounted BGRA pixel buffer with user data, used for decoded images and video frames.
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "texture.h"
#include "gfx.h"

#include <string.h>
#include <stdio.h>
#include <sys/stat.h>

struct ns_texture {
    gint           ref_count;
    int            width;
    int            height;
    gsize          stride;
    guchar        *bgra;
    char          *raster_path;
    void          *user_data;
    GDestroyNotify user_data_destroy;
};

/* Creates a texture holding a copy of height*stride bytes of BGRA pixels; NULL if short. */
ns_texture *
ns_texture_new(int width, int height, ns_texture_format format,
               GBytes *bytes, gsize stride)
{
    (void)format;
    if (width <= 0 || height <= 0 || !bytes) return NULL;

    gsize src_len = 0;
    const guchar *src = g_bytes_get_data(bytes, &src_len);
    if (stride > G_MAXSIZE / (gsize)height) return NULL;
    gsize needed = stride * (gsize)height;
    if (!src || src_len < needed) return NULL;

    ns_texture *t = g_new0(ns_texture, 1);
    t->ref_count = 1;
    t->width = width;
    t->height = height;
    t->stride = stride;
    t->bgra = g_malloc(needed);
    memcpy(t->bgra, src, needed);
    return t;
}

ns_texture *
ns_texture_ref(ns_texture *texture)
{
    if (texture) g_atomic_int_inc(&texture->ref_count);
    return texture;
}

/* Drops a reference; at zero runs the user-data destroy and frees the pixels. */
void
ns_texture_unref(ns_texture *texture)
{
    if (texture && g_atomic_int_dec_and_test(&texture->ref_count)) {
        if (texture->user_data_destroy && texture->user_data)
            texture->user_data_destroy(texture->user_data);
        g_free(texture->bgra);
        g_free(texture->raster_path);
        g_free(texture);
    }
}

void
ns_texture_clear(ns_texture **texture)
{
    if (texture && *texture) {
        ns_texture_unref(*texture);
        *texture = NULL;
    }
}

int
ns_texture_get_width(ns_texture *texture)
{
    return texture ? texture->width : 0;
}

int
ns_texture_get_height(ns_texture *texture)
{
    return texture ? texture->height : 0;
}

/* Copies the texture's rows into dst with the given stride, clipped to the narrower row. */
gboolean c02a_texture_read(ns_texture *,guchar *,gsize);
void
ns_texture_download(ns_texture *texture, guchar *dst, gsize dst_stride)
{
    if (texture && texture->raster_path) { (void)c02a_texture_read(texture,dst,dst_stride); return; }
    if (!texture || !dst) return;
    gsize row = (gsize)texture->width * 4;
    if (row > dst_stride) row = dst_stride;
    if (row > texture->stride) row = texture->stride;
    for (int y = 0; y < texture->height; y++)
        memcpy(dst + (gsize)y * dst_stride,
               texture->bgra + (gsize)y * texture->stride, row);
}

void *
ns_texture_get_user_data(ns_texture *texture)
{
    return texture ? texture->user_data : NULL;
}

/* Attaches user data, destroying any previous different data; destroys data if no texture. */
void
ns_texture_set_user_data(ns_texture *texture, void *data,
                         GDestroyNotify destroy)
{
    if (!texture) {
        if (destroy && data) destroy(data);
        return;
    }
    if (texture->user_data_destroy && texture->user_data &&
        texture->user_data != data)
        texture->user_data_destroy(texture->user_data);
    texture->user_data = data;
    texture->user_data_destroy = destroy;
}

/* Immutable host-decoded raster, metadata only until paint. The path is
 * already confined by the image-cache adapter. Keep the original 4 MiB cap. */
ns_texture *c02a_texture_file(const char *path, int w, int h)
{
    if (w<=0 || h<=0 || w>4096 || h>4096 ||
        (size_t)w*h*4 > 4u*1024u*1024u) return NULL;
    ns_texture *t=g_new0(ns_texture,1);
    t->ref_count=1;t->width=w;t->height=h;t->stride=(gsize)w*4;
    t->raster_path=g_strdup(path);
    return t;
}
gboolean c02a_texture_is_file(ns_texture *t){return t && t->raster_path;}
gboolean c02a_texture_read(ns_texture *t, guchar *dst, gsize dst_stride)
{
    if(!t || !dst)return FALSE;
    if(!t->raster_path){ns_texture_download(t,dst,dst_stride);return TRUE;}
    if(dst_stride<t->stride)return FALSE;
    FILE *f=fopen(t->raster_path,"rb");
    if(!f)return FALSE;
    guint32 dims[2];
    gboolean ok=fread(dims,sizeof(guint32),2,f)==2 &&
        dims[0]==(guint32)t->width && dims[1]==(guint32)t->height;
    for(int y=0;ok && y<t->height;++y)
        ok=fread(dst+(size_t)y*dst_stride,1,t->stride,f)==t->stride;
    if(ok)ok=fgetc(f)==EOF && !ferror(f);
    fclose(f);
    return ok;
}

extern gfx_surface_t *m04b_gfx_map_bgra(const char *, int, int);
gfx_surface_t *m04b_texture_map_surface(ns_texture *t)
{
    if (!t || !t->raster_path) return NULL;
    return m04b_gfx_map_bgra(t->raster_path, t->width, t->height);
}
