/* Image entries are owned by the live C document. The background worker
 * receives a URL copy and a ticket, never a DOM, box or cache pointer. */
static struct image_entry *
image_cache_entry(struct ns_image_cache *cache, const char *url)
{
    if (!cache || !url || !*url) return NULL;
    size_t length = strlen(url);
    size_t limit = g_str_has_prefix(url, "data:image/") ? DATA_IMAGE_KEY_CAP : KEY_CAP;
    if (length > limit) return NULL;
    for (unsigned i = 0; i < cache->count; i++)
        if (strcmp(cache->entries[i].key, url) == 0)
            return &cache->entries[i];
    if (cache->count == ENTRIES ||
        length + 1 > ENTRIES * (KEY_CAP + 1u) - cache->key_bytes)
        return NULL;
    struct image_entry *entry = &cache->entries[cache->count++];
    entry->key = g_strdup(url);
    cache->key_bytes += length + 1;
    return entry;
}

static ns_image *
image_cache_fetch_now(ns_image_cache *cache, const char *url)
{
    struct image_entry *entry = image_cache_entry(cache, url);
    if (!entry)
        return NULL;
    if (entry->attempted)
        return entry->img.loaded ? &entry->img : NULL;
    m13_resource resource = {0};
    if (!cache->fetch(cache->ctx, M13_IMAGE, url, &resource))
        resource.data = NULL;
    return image_cache_store(cache, entry, resource);
}

ns_image *
m30_intrinsic_image(ns_image_cache *cache, const char *url, double width, double height)
{
    if (!cache || !cache->defer_intrinsic || !url || g_str_has_prefix(url, "data:"))
        return image_cache_fetch_now(cache, url);
    struct image_entry *entry = image_cache_entry(cache, url);
    if (!entry) return NULL;
    if (entry->attempted) return entry->img.loaded ? &entry->img : NULL;
    if (!entry->affects_layout) {
        entry->affects_layout = TRUE;
        entry->expected_width = width;
        entry->expected_height = height;
        cache->pending_intrinsic++;
    } else if (entry->expected_width != width || entry->expected_height != height) {
        entry->expected_width = entry->expected_height = 0;
    }
    return &entry->img;
}

ns_image *
ns_image_cache_peek(ns_image_cache *cache, const char *url)
{
    return m30_intrinsic_image(cache, url, 0, 0);
}

ns_image *
m30_css_texture(ns_image_cache *cache, const char *url)
{
    if (!cache || !cache->defer_intrinsic || !url || g_str_has_prefix(url, "data:"))
        return image_cache_fetch_now(cache, url);
    struct image_entry *entry = image_cache_entry(cache, url);
    if (!entry) return NULL;
    if (entry->attempted) return entry->img.loaded ? &entry->img : NULL;
    entry->untracked_paint = TRUE;
    return &entry->img;
}

ns_image *
m25_image_placeholder(ns_image_cache *cache, const char *url)
{
    if (!cache->defer_fixed_images || !url || g_str_has_prefix(url, "data:"))
        return ns_image_cache_peek(cache, url);
    /* Keep relative keys usable. Stele resolves every request against the
     * document URL and applies the same policy as the synchronous fetch. */
    struct image_entry *entry = image_cache_entry(cache, url);
    return entry && (!entry->attempted || entry->img.loaded) ? &entry->img : NULL;
}

void
m25_image_visible(const ns_image *image)
{
    if (!image || image->loaded || !active || !active->cache.defer_fixed_images)
        return;
    for (unsigned i = 0; i < active->cache.count; i++) {
        struct image_entry *entry = &active->cache.entries[i];
        if (&entry->img == image) {
            entry->visible = !entry->attempted;
            if (entry->visible) {
                entry->paint_bands |= active->recording_band;
                // Remember every document band in which the placeholder was
                // painted, even after it has left the current viewport.
                if (active->recording_band) {
                    if (entry->painted_top == entry->painted_bottom)
                        entry->painted_top = active->recording_top;
                    else
                        entry->painted_top = MIN(entry->painted_top, active->recording_top);
                    entry->painted_bottom = MAX(entry->painted_bottom, active->recording_bottom);
                }
            }
            return;
        }
    }
}

static int
m25_prepare_paint(m13_doc *document, int scroll, int previous)
{
    if (!document->cache.defer_fixed_images || scroll == previous)
        return previous;
    /* A shifted strip can retain visible placeholders that the painter does
     * not visit. Only force a full repaint if it needs to rediscover them. */
    for (unsigned i = 0; i < document->cache.count; i++) {
        struct image_entry *entry = &document->cache.entries[i];
        if (entry->visible) {
            entry->visible = FALSE;
            entry->paint_bands = 0;
            previous = -1;
        }
    }
    return previous;
}

uint64_t
m25_next_image(m13_doc *document, const char **url)
{
    static uint64_t next_ticket;
    if (!document || document != active)
        return 0;
    for (unsigned pass = 0; pass < 2; pass++) {
        for (unsigned i = 0; i < document->cache.count; i++) {
            struct image_entry *entry = &document->cache.entries[i];
            if (entry->attempted || entry->ticket ||
                !(pass == 0 ? entry->visible : entry->affects_layout || entry->untracked_paint))
                continue;
            entry->ticket = ++next_ticket;
            *url = entry->key;
            return entry->ticket;
        }
    }
    return 0;
}

int
m25_finish_image(m13_doc *document, uint64_t ticket, const m13_resource *resource)
{
    if (!document || document != active || !ticket)
        return 0;
    for (unsigned i = 0; i < document->cache.count; i++) {
        struct image_entry *entry = &document->cache.entries[i];
        if (entry->ticket != ticket || entry->attempted)
            continue;
        gboolean visible = entry->visible;
        gboolean relayout = entry->affects_layout;
        entry->visible = FALSE;
        m13_resource response = resource ? *resource : (m13_resource){0};
        ns_image *stored = image_cache_store(&document->cache, entry, response);
        gboolean changed_size = relayout &&
            (!stored || stored->natural_width != entry->expected_width ||
                        stored->natural_height != entry->expected_height);
        if (changed_size) document->cache.layout_dirty = TRUE;
        // Visible replaced elements get their true size on arrival.
        // Offscreen size changes can share the next layout.
        if (document->cache.layout_dirty &&
            ((changed_size && visible) || (relayout && !document->cache.pending_intrinsic)))
            return -2;
        if (entry->untracked_paint && stored) return -1;
        if (!visible || !stored)
            return 0;
        if (!document->scroll_reuse || !entry->paint_bands)
            return -1;
        return (int)entry->paint_bands;
    }
    return 0;
}
