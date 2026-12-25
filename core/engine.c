/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "document.h"
#include "widgets.h"
#include "html.h"
#include "css.h"
#include "layout.h"
#include "paint.h"
#include "image.h"
#include "svg.h"
#include "net.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include <time.h>
#include <float.h>
#include "forms.h"

extern void w07_release_css_transients(void);
extern void w07_release_layout_transients(void);
#define HTML_CAP (8u*1024u*1024u) /* Explicit bounded Rust document budget. */
#define CSS_CAP (2u*1024u*1024u) /* Rust enforces configured total and per-sheet budget. */
#define IMAGE_CAP (4u*1024u*1024u)
#define IMAGE_TOTAL (6u*1024u*1024u)
#define ENTRIES 240
#define KEY_CAP 2048
#define DATA_IMAGE_KEY_CAP (16u * 1024u)
struct image_entry {
    ns_image img;
    char *key;
    uint64_t ticket;
    gboolean attempted;
    gboolean visible;
    unsigned paint_bands;
    int painted_top, painted_bottom;
    gboolean affects_layout;
    gboolean untracked_paint;
    double expected_width, expected_height;
};
struct ns_image_cache {
    unsigned count;
    size_t key_bytes;
    size_t bytes;
    m13_fetch fetch;
    void *ctx;
    gboolean defer_fixed_images;
    gboolean defer_backgrounds;
    gboolean defer_intrinsic;
    unsigned pending_intrinsic;
    gboolean layout_dirty;
    struct image_entry entries[ENTRIES];
};
#define MAX_RISK_SPANS 256
#define MAX_H 4096
#define BAND_H 128
struct damage_span { int top,bottom; };
struct m41_span { uint16_t left, right, far_left, far_right; };
struct m41_rect { int left, top, right, bottom; };
struct widget_area {const ns_node *owner; int x,y,w,h;};
struct m13_doc {
    struct widget_area *widgets;
    unsigned widget_count, widget_cap;
    gboolean hover_local_background;
    struct m41_rect hover_damage;
    ns_node *dom;
    GHashTable *styles;
    GPtrArray *layout_sheets;
    GPtrArray *hover_compounds;
    GPtrArray *hover_color_selectors;
    gboolean hover_color_safe;
    const ns_node *hovered;
    const ns_node *fragment_target;
    gboolean interactive;
    gboolean container_geometry;
    ns_box *root;
    int width,height,doc_height,doc_width;
    int layout_width,layout_height,scroll_x;
    int zoom;
    gboolean nested_scroll, reset_view;
    ns_node *focused;
    size_t caret;
    char *base;
    gboolean scroll_reuse,profile;
    unsigned risk_count,local_effects,global_effects;
    unsigned recording_band;
    struct damage_span risks[MAX_RISK_SPANS];
    struct cache_band *render_cache;
    size_t cache_bytes, cache_limit;
    int recording_top, recording_bottom, widget_scroll;
    struct ns_image_cache cache;
};
static m13_doc *active;

static void clear_scroll_cache(m13_doc *);
static void invalidate_scroll_image(m13_doc *, const struct image_entry *);

void ns_image_cache_begin_generation(ns_image_cache *c){(void)c;}
void ns_image_cache_collect(ns_image_cache *c){(void)c;}
static ns_image *image_cache_store(struct ns_image_cache *c,
                                   struct image_entry *entry, m13_resource r)
{
    ns_image *im = &entry->img;
    const char *url = entry->key;
    entry->attempted = TRUE;
    if (entry->affects_layout) {
        entry->affects_layout = FALSE;
        c->pending_intrinsic--;
    }
    if (!r.data) return NULL;
    int width=r.width,height=r.height;
    size_t pixels=r.len;
    if(!width&&!height){
        /* ABI sentinel: a bounded encoded inert SVG, not a pixel buffer.
         * Never accept an unbounded decoded output into the image cache. */
        if(r.len>256u*1024u||IMAGE_TOTAL-c->bytes<4)return NULL;
        im->texture=ns_svg_decode_bytes(r.data,r.len,&width,&height);
        if(!im->texture){fprintf(stderr,"M21 SVG REJECT decode %s\n",url);return NULL;}
        pixels=(size_t)width*height*4;
        if(width<1||height<1||width>1024||height>1024||pixels>IMAGE_CAP||pixels>IMAGE_TOTAL-c->bytes){
            ns_texture_unref(im->texture);im->texture=NULL;
            fprintf(stderr,"M21 SVG REJECT cache %s\n",url);return NULL;
        }
        fprintf(stderr,"M21 SVG IMAGE %s %dx%d bytes=%zu\n",url,width,height,pixels);
    }else{
        if(!width||!height||width>4096||height>4096||
           (uint64_t)width*height*4!=r.len||r.len>IMAGE_CAP||
           r.len>IMAGE_TOTAL-c->bytes)return NULL;
        GBytes *b=g_bytes_new_static(r.data,r.len);
        im->texture=ns_texture_new(width,height,NS_TEXTURE_BGRA_PREMULTIPLIED,b,width*4);
        g_bytes_unref(b);
        if(!im->texture)return NULL;
    }
    im->url=entry->key;
    im->natural_width=width;im->natural_height=height;
    im->bytes=pixels;im->loaded=TRUE;c->bytes+=pixels;
    invalidate_scroll_image(active, entry);
    return im;
}
#include "images.inc"

ns_image *
m27_background_image(ns_image_cache *cache, const char *key)
{
    if (cache->defer_backgrounds)
        return m25_image_placeholder(cache, key);
    return image_cache_fetch_now(cache, key);
}
ns_image *m36_object_image(ns_image_cache *cache, const char *url)
{
    return image_cache_fetch_now(cache, url);
}

ns_image *ns_image_cache_insert_encoded(ns_image_cache *c,const char *u,const guchar *d,gsize n){
    (void)d;(void)n;
    return ns_image_cache_peek(c,u);
}
static gboolean rel_has_sheet(const char *rel){
    if(!rel)return FALSE;
    while(*rel){while(*rel&&g_ascii_isspace(*rel))rel++;
        const char *s=rel;while(*rel&&!g_ascii_isspace(*rel))rel++;
        if(rel-s==10&&!g_ascii_strncasecmp(s,"stylesheet",10))return TRUE;}
    return FALSE;
}
/* Reserve the parent's slot before descending; imports precede their owner in
 * cascade order. The path stack detects cycles without suppressing legitimate
 * repeated imports from separate branches. Limits bound both depth and total
 * fetch attempts, even when resources fail. */
#define SHEET_CAP 64
#define IMPORT_DEPTH 8
struct sheet_walk {
    GPtrArray *sheets;
    m13_doc *doc;
    const char *stack[IMPORT_DEPTH+1];
    unsigned slots, attempts;
    unsigned cached_count;
    struct { char *url,*layer; ns_css_stylesheet *sheet; } cached[SHEET_CAP];
    GHashTable *classes,*ids;
    unsigned rules_in,rules_retained,reused;

};
/* A positive class or ID in a selector compound is a necessary condition.
 * Do not infer anything from :is/:not/:has, attribute tests, dynamic pseudo
 * states, type selectors, or container queries. Keep the entire rule if any
 * selector could match. No script mutates this document before next open. */
static gboolean m20_collect_names(struct sheet_walk *w,const ns_node *root,unsigned depth){
    if(!root||depth>64)return FALSE;
    for(const ns_node *n=root;n;){
        if(n->flags&(NS_NODE_XML_DOC|NS_NODE_QUIRKS))return FALSE;
        if(n->kind==NS_NODE_ELEMENT){
            const char *id=ns_element_get_attr(n,"id");
            if(id)g_hash_table_add(w->ids,g_strdup(id));
            guint count=0;const ns_class_token *tokens=ns_node_class_tokens(n,&count);
            for(guint i=0;i<count;i++)
                g_hash_table_add(w->classes,g_strndup(tokens[i].p,tokens[i].len));
        }
        // Include inert template content too: over-inclusion is safe.
        if(n->extra&&n->extra->tpl_content&&
           !m20_collect_names(w,n->extra->tpl_content,depth+1))return FALSE;
        if(n->first_child){n=n->first_child;continue;}
        while(n!=root&&!n->next_sibling)n=n->parent;
        if(n==root)break;n=n->next_sibling;
    }
    return TRUE;
}
static gboolean m20_names(struct sheet_walk *w){
    w->classes=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
    w->ids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
    if(m20_collect_names(w,w->doc->dom,0))return TRUE;
    g_hash_table_destroy(w->classes);g_hash_table_destroy(w->ids);
    w->classes=NULL;w->ids=NULL;return FALSE;
}
static gboolean m20_possible(const struct sheet_walk *w,const ns_css_selector *sel){
    if(!sel||!sel->compounds)return TRUE;
    for(guint i=0;i<sel->compounds->len;i++){
        const ns_css_simple *simple=g_ptr_array_index(sel->compounds,i);
        if(!simple)continue;
        if(simple->id&&!g_hash_table_contains(w->ids,simple->id))return FALSE;
        for(guint j=0;simple->classes&&j<simple->classes->len;j++)
            if(!g_hash_table_contains(w->classes,g_ptr_array_index(simple->classes,j)))return FALSE;
    }
    return TRUE;
}
static void m20_prune(struct sheet_walk *w,ns_css_stylesheet *s){
    if(!s||!s->rules)return;
    guint before=s->rules->len;
    w->rules_in+=before;
    if(w->classes&&w->ids){
        /* Stable compaction; free removed rules via the array's registered
         * destructor, preserving order of surviving rules. Reverse removal
         * avoids shifting long tails when the majority are impossible. */
        for(guint i=before;i>0;i--){
            ns_css_rule *r=g_ptr_array_index(s->rules,i-1);
            if(!r||!r->selectors||!r->selectors->len)continue;
            gboolean possible=FALSE;
            for(guint j=0;j<r->selectors->len;j++)
                if(m20_possible(w,g_ptr_array_index(r->selectors,j))){possible=TRUE;break;}
            if(!possible)g_ptr_array_remove_index(s->rules,i-1);
        }
    }
    w->rules_retained+=s->rules->len;
}
static void add_css(struct sheet_walk *,const char *,size_t,const char *,const char *,const char *,unsigned);
static void fetch_css(struct sheet_walk *w,const char *url,const char *media,const char *layer,unsigned depth){
    if(!url)return;
    if(strlen(url)>KEY_CAP||w->slots>=SHEET_CAP||w->attempts>=SHEET_CAP||depth>IMPORT_DEPTH){
        fprintf(stderr,"M19 CSS SKIP limit slots=%u attempts=%u depth=%u url=%.2048s\n",w->slots,w->attempts,depth,url);return;
    }
    for(unsigned i=0;i<depth;i++)if(w->stack[i]&&!strcmp(w->stack[i],url)){
        fprintf(stderr,"M14 CSS cycle: %s\n",url);return;
    }
    if(media&&*media&&!ns_css_media_query_matches(media)){
        fprintf(stderr,"M19 CSS SKIP media=%s url=%s\n",media,url);return;
    }
    /* Identical non-importing stylesheet references are the same immutable
     * sheet, but retain a slot at EACH original cascade position. Imports are
     * deliberately not reused: their dependent cascade sequence matters. */
    for(unsigned i=0;i<w->cached_count;i++){
        if(!strcmp(w->cached[i].url,url)&&
           ((!layer&&!w->cached[i].layer)||(layer&&w->cached[i].layer&&!strcmp(layer,w->cached[i].layer)))){
            w->slots++;w->reused++;
            g_ptr_array_add(w->sheets,w->cached[i].sheet);
            fprintf(stderr,"M20 CSS REUSE %s\n",url);return;
        }
    }
    w->attempts++;
    m13_resource r={0};
    if(!w->doc->cache.fetch(w->doc->cache.ctx,M13_CSS,url,&r)||!r.data||r.len>CSS_CAP)return;
    /* Own the response base and bytes: recursion can replace Rust scratch. */
    char *base=g_strdup(r.final_url?r.final_url:url);
    for(unsigned i=0;i<depth;i++)if(w->stack[i]&&!strcmp(w->stack[i],base)){
        fprintf(stderr,"M14 CSS redirect cycle: %s\n",base);g_free(base);return;
    }
    char *css=g_strndup((const char*)r.data,r.len);
    unsigned old_len=w->sheets->len;
    add_css(w,css,strlen(css),base,media,layer,depth);
    if(w->sheets->len>old_len&&w->cached_count<SHEET_CAP){
        ns_css_stylesheet *sh=g_ptr_array_index(w->sheets,w->sheets->len-1);
        if(!sh->imports||!sh->imports->len){
            unsigned i=w->cached_count++;
            w->cached[i].url=g_strdup(url);
            w->cached[i].layer=layer?g_strdup(layer):NULL;
            w->cached[i].sheet=sh;
        }
    }
    g_free(css);g_free(base);
}
static void add_css(struct sheet_walk *w,const char *css,size_t len,const char *base,const char *media,const char *layer,unsigned depth){
    if(!css||w->slots>=SHEET_CAP||depth>IMPORT_DEPTH)return;
    if(media&&*media&&!ns_css_media_query_matches(media))return;
    w->slots++;
    /* NULL cache key returns a fresh, owned, lazy author sheet. The existing
     * import parser handles media, supports() and nested layer names. */
    GBytes *bytes=g_bytes_new_static(css,len);
    ns_css_stylesheet *s=ns_css_stylesheet_parse_import_cached(NULL,layer,bytes);
    g_bytes_unref(bytes);
    if(!s){fprintf(stderr,"M19 CSS PARSE FAILED %s bytes=%zu\n",base,len);return;}
    m20_prune(w,s);
    ns_css_stylesheet_resolve_urls(s,base);
    w->stack[depth]=base;
    if(s->imports)for(guint i=0;i<s->imports->len;i++){
        ns_css_import *im=&g_array_index(s->imports,ns_css_import,i);
        char *url=ns_url_resolve(base,im->url);
        fetch_css(w,url,im->media,im->layer_name,depth+1);
        g_free(url);
    }
    w->stack[depth]=NULL;
    g_ptr_array_add(w->sheets,s);
}
static void look_ahead_css(m13_doc *d, const char *base)
{
    if (!g_str_has_prefix(base,"http://") && !g_str_has_prefix(base,"https://"))
        return;
    m13_resource marker = {0};
    if (!d->cache.fetch(d->cache.ctx, 4, base, &marker)) return;
    unsigned links = 0;
    for (ns_node *n = d->dom; n && links < 8;) {
        if (ns_node_is_tag(n,NS_TAG_LINK) &&
            rel_has_sheet(ns_element_get_attr(n,"rel"))) {
            const char *href = ns_element_get_attr(n,"href");
            const char *media = ns_element_get_attr(n,"media");
            if (href && (!media || !*media || ns_css_media_query_matches(media))) {
                char *url = ns_url_resolve(base,href);
                if (url && strlen(url) <= KEY_CAP) {
                    d->cache.fetch(d->cache.ctx, 3, url, &marker);
                    ++links;
                }
                g_free(url);
            }
        }
        if (n->first_child) { n = n->first_child; continue; }
        while (n != d->dom && !n->next_sibling) n = n->parent;
        if (n == d->dom) break;
        n = n->next_sibling;
    }
}

static void collect(m13_doc *d,GPtrArray *sheets,const char *base){
    look_ahead_css(d, base);
    struct sheet_walk walk={.sheets=sheets,.doc=d};
    /* Include inert template classes conservatively. Quirks and XML
     * documents disable this optimization rather than guessing case rules. */
    gboolean safe=!getenv("M20_NO_PRUNE")&&m20_names(&walk);
    for(ns_node *n=d->dom;n;){
        if(ns_node_is_tag(n,NS_TAG_LINK)&&rel_has_sheet(ns_element_get_attr(n,"rel"))){
            const char *href=ns_element_get_attr(n,"href");
            if(href){char *url=ns_url_resolve(base,href);fetch_css(&walk,url,ns_element_get_attr(n,"media"),NULL,0);g_free(url);}
        }
        if(ns_node_is_tag(n,NS_TAG_STYLE)){
            const char *type=ns_element_get_attr(n,"type");
            if(!type||!*type||!g_ascii_strcasecmp(type,"text/css")){
                const char *css=ns_css_style_element_text_shared(n,NULL);
                if(css)add_css(&walk,css,strlen(css),base,ns_element_get_attr(n,"media"),NULL,0);
            }
        }
        if(n->first_child){n=n->first_child;continue;}
        while(n!=d->dom&&!n->next_sibling)n=n->parent;
        if(n==d->dom)break;n=n->next_sibling;
    }
    m13_resource marker = {0};
    d->cache.fetch(d->cache.ctx, 5, base, &marker);
    fprintf(stderr,"M14 CSS sheets=%u attempts=%u\n",sheets->len,walk.attempts);
    fprintf(stderr,"M20 CSS rules=%u retained=%u reused=%u pruning=%d\n",walk.rules_in,walk.rules_retained,walk.reused,safe);
    if(walk.classes)g_hash_table_destroy(walk.classes);
    if(walk.ids)g_hash_table_destroy(walk.ids);
    for(unsigned i=0;i<walk.cached_count;i++){g_free(walk.cached[i].url);g_free(walk.cached[i].layer);}
}
/* M15: classify only rendered boxes, including inline attributes and
 * atomics. Transform, position:fixed/sticky, masks and unknown filters remain
 * full-page fallbacks. Known local paint effects invalidate their vertical
 * extent, not the rest of the document. Repaint affected 128-row reference
 * bands in full to preserve the exact old group's clip/edge behavior. */
enum { RISK_LOCAL=1, RISK_GLOBAL=2, RISK_FIXED_BG=4, RISK_SUBTREE=8 };
static gboolean is_effect(const ns_css_value *v){
    return v&&!ns_css_keyword_is(v,"none")&&!ns_css_keyword_is(v,"normal");
}
static gboolean color_filter(const ns_css_value *v){
    if(!v||v->kind!=NS_CSS_V_KEYWORD||!v->u.keyword)return FALSE;
    const char *p=v->u.keyword;
    const char *names[]={"grayscale(","invert(","brightness(","contrast(","opacity(","saturate(","sepia(","hue-rotate("};
    while(*p){
        while(g_ascii_isspace(*p))p++;
        if(!*p)return TRUE;
        gboolean found=FALSE;
        for(unsigned i=0;i<sizeof names/sizeof *names;i++){
            size_t n=strlen(names[i]);if(!g_ascii_strncasecmp(p,names[i],n)){p+=n;found=TRUE;break;}
        }
        if(!found)return FALSE;
        /* No nested functional arguments or URL filters in this classifier. */
        while(*p&&*p!=')'){if(*p=='('||*p=='\\')return FALSE;p++;}
        if(!*p)return FALSE;p++;
    }
    return TRUE;
}
static unsigned style_risk(const ns_style *s,double *pad,unsigned depth){
    if(!s)return 0;
    if(depth>8)return RISK_GLOBAL;
    unsigned risk=0;
    const ns_css_value *pos=ns_style_get(s,NS_CSS_POSITION);
    if(ns_css_keyword_is(pos,"fixed")||ns_css_keyword_is(pos,"sticky"))risk|=RISK_GLOBAL;
    for(const ns_css_value *v=ns_style_get(s,NS_CSS_BACKGROUND_ATTACHMENT);v;v=v->next_layer)
        if(ns_css_keyword_is(v,"fixed"))risk|=RISK_LOCAL|RISK_FIXED_BG;
    const unsigned effects[]={NS_CSS_TRANSFORM,NS_CSS_TRANSLATE,NS_CSS_ROTATE,NS_CSS_SCALE,NS_CSS_MASK_IMAGE,NS_CSS_CLIP_PATH,NS_CSS_MIX_BLEND_MODE,NS_CSS_PERSPECTIVE};
    for(unsigned i=0;i<sizeof effects/sizeof *effects;i++)if(is_effect(ns_style_get(s,effects[i])))risk|=RISK_GLOBAL;
    const ns_css_value *filter=ns_style_get(s,NS_CSS_FILTER);
    if(is_effect(filter))risk|=color_filter(filter)?(RISK_LOCAL|RISK_SUBTREE):RISK_GLOBAL;
    const ns_css_value *op=ns_style_get(s,NS_CSS_OPACITY);
    if(op&&ns_css_length_or(op,0)!=1.0)risk|=RISK_LOCAL|RISK_SUBTREE;
    const unsigned shadows[]={NS_CSS_BOX_SHADOW,NS_CSS_TEXT_SHADOW};
    for(unsigned i=0;i<sizeof shadows/sizeof *shadows;i++){
        const ns_css_value *v=ns_style_get(s,shadows[i]);
        if(!is_effect(v))continue;
        if(v->kind!=NS_CSS_V_SHADOW||!v->u.shadow){risk|=RISK_GLOBAL;continue;}
        risk|=RISK_LOCAL;
        const ns_css_shadow_list *sl=v->u.shadow;
        if(sl->n<0||sl->n>NS_CSS_SHADOWS_MAX){risk|=RISK_GLOBAL;continue;}
        for(int j=0;j<sl->n;j++){
            const ns_css_shadow *sh=&sl->s[j];if(sh->inset)continue;
            double reach=fabs(sh->y)+fabs(sh->spread)+4.0*fabs(sh->blur)+16;
            /* The painter consumes the resolved numeric fields. Be conservative
             * about any unresolved relative-length components. */
            for(int k=0;k<4;k++)if(sh->em[k]||sh->rem[k])risk|=RISK_GLOBAL;
            if(!isfinite(reach)||reach>20000)risk|=RISK_GLOBAL;
            else if(reach>*pad)*pad=reach;
        }
    }
    const ns_style *pseudo[]={s->before,s->after,s->first_letter,s->first_line,s->placeholder,s->marker,s->selection,s->backdrop,s->file_selector_button,s->progress_value};
    for(unsigned i=0;i<sizeof pseudo/sizeof *pseudo;i++)if(pseudo[i]){unsigned r=style_risk(pseudo[i],pad,depth+1);if(r&RISK_LOCAL)r|=RISK_SUBTREE;risk|=r;}
    return risk;
}
/* Layout's precomputed paint bounds are intentionally unbounded for animations,
 * transitions or viewport attachment. No animations run here, but the bounds
 * may still be unbounded. For a leaf use its own layout rect; for any other
 * unbounded local group keep the safe full-redraw path. */
static gboolean span_of(const ns_box *b,double dy,double pad,gboolean subtree,int *lo,int *hi){
    double y=b->y,y1=b->y+b->margin.top+ns_box_border_height(b)+b->margin.bottom;
    if(subtree&&isfinite(b->paint_top)&&isfinite(b->paint_bottom)&&fabs(b->paint_top)<DBL_MAX/2&&fabs(b->paint_bottom)<DBL_MAX/2){
        y=fmin(y,b->paint_top);y1=fmax(y1,b->paint_bottom);
    }else if(subtree&&(b->first_child||(b->inline_atomics&&b->inline_atomics->len)))return FALSE;
    y+=dy-pad;y1+=dy+pad;
    if(!isfinite(y)||!isfinite(y1)||y>y1||fabs(y)>1000000||fabs(y1)>1000000)return FALSE;
    *lo=(int)floor(y);*hi=(int)ceil(y1);return TRUE;
}
static gboolean add_risk(m13_doc *d,const ns_box *b,double dy,double pad,gboolean subtree){
    int lo,hi;if(!span_of(b,dy,pad,subtree,&lo,&hi))return FALSE;
    /* Keep a bounded index; coalesce overlapping spans as we insert. */
    for(unsigned i=0;i<d->risk_count;){
        struct damage_span p=d->risks[i];
        if(lo<=p.bottom&&hi>=p.top){
            if(p.top<lo)lo=p.top;if(p.bottom>hi)hi=p.bottom;
            d->risks[i]=d->risks[--d->risk_count];i=0;
        }else i++;
    }
    if(d->risk_count==MAX_RISK_SPANS)return FALSE;
    d->risks[d->risk_count++]=(struct damage_span){lo,hi};return TRUE;
}
/* Inline atoms are translated by the text painter: use their owner box's
 * entire ink extent for risk, never assume the atom's stored x/y is final. */
static gboolean scan_box(m13_doc *d,const ns_box *b,double dy,const ns_box *atomic_owner,double owner_dy,unsigned depth){
    if(!b)return TRUE;
    if(depth>512)return FALSE;
    double pad=16;
    unsigned risk=style_risk(b->style,&pad,0);
    for(guint i=0;b->attrs&&i<b->attrs->len;i++){
        const ns_inline_attr *a=&g_array_index(b->attrs,ns_inline_attr,i);
        unsigned r=style_risk(a->style,&pad,0);if(r&RISK_LOCAL)r|=RISK_SUBTREE;risk|=r;
    }
    if((risk&RISK_FIXED_BG)&&(!b->parent||(b->dom&&(ns_node_is_tag(b->dom,NS_TAG_HTML)||ns_node_is_tag(b->dom,NS_TAG_BODY)))))risk|=RISK_GLOBAL;
    if(risk&RISK_GLOBAL){
        if(d->global_effects++<8)fprintf(stderr,"M15 GLOBAL style tag=%s class=%.100s y=%.0f\n",b->dom&&b->dom->name?b->dom->name:"?",b->dom&&ns_element_get_attr(b->dom,"class")?ns_element_get_attr(b->dom,"class"):"",b->y);
        return FALSE;
    }
    if(risk&RISK_LOCAL){
        const ns_box *owner=atomic_owner?atomic_owner:b;
        double shift=atomic_owner?owner_dy:dy;
        if(!add_risk(d,owner,shift,pad,atomic_owner||(risk&RISK_SUBTREE))){
            fprintf(stderr,"M15 GLOBAL unbounded/local spans tag=%s y=%.0f\n",b->dom&&b->dom->name?b->dom->name:"?",b->y);return FALSE;
        }
        d->local_effects++;
    }
    for(const ns_box *c=b->first_child;c;c=c->next_sibling)
        if(!scan_box(d,c,dy-b->scroll_y,atomic_owner,owner_dy,depth+1))return FALSE;
    for(guint i=0;b->inline_atomics&&i<b->inline_atomics->len;i++){
        const ns_inline_atomic *a=&g_array_index(b->inline_atomics,ns_inline_atomic,i);
        if(!scan_box(d,a->box,dy,atomic_owner?atomic_owner:b,atomic_owner?owner_dy:dy,depth+1))return FALSE;
    }
    return TRUE;
}
static uint64_t now_us(void){
    struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return 0;
    return (uint64_t)t.tv_sec*1000000u+(uint64_t)t.tv_nsec/1000u;
}
static void mark_rows(uint8_t *dirty,int h,int lo,int hi,int bands){
    if(lo<0)lo=0;if(hi>h)hi=h;if(hi<=lo)return;
    if(bands){lo=lo/BAND_H*BAND_H;hi=((hi+BAND_H-1)/BAND_H)*BAND_H;if(hi>h)hi=h;}
    memset(dirty+lo,1,(size_t)(hi-lo));
}
/* The upstream CSS evaluator requires actual container dimensions from the
 * previous layout. Collect only principal boxes, not pseudos sharing a DOM
 * node or anonymous inline runs. Never keep box/style pointers in the map. */
static void m22_container_boxes(const ns_box *b,GHashTable *styles,GHashTable *map,unsigned depth){
    if(!b||depth>512)return;
    if(b->dom&&b->style&&b->style==g_hash_table_lookup(styles,b->dom)){
        const char *type=ns_style_keyword(b->style,NS_CSS_CONTAINER_TYPE);
        if(type&&(!strcmp(type,"inline-size")||!strcmp(type,"size"))&&
           isfinite(b->content_width)&&isfinite(b->content_height)){
            const char *name=ns_style_keyword(b->style,NS_CSS_CONTAINER_NAME);
            const char *wm=ns_style_keyword(b->style,NS_CSS_WRITING_MODE);
            gboolean vertical=wm&&(!strncmp(wm,"vertical",8)||!strncmp(wm,"sideways",8));
            double query_h=(!vertical&&!strcmp(type,"inline-size"))?0.0:b->content_height;
            ns_css_container_map_add(map,b->dom,type,name,b->content_width,query_h,vertical);
        }
    }
    for(const ns_box *c=b->first_child;c;c=c->next_sibling)
        m22_container_boxes(c,styles,map,depth+1);
    for(guint i=0;b->inline_atomics&&i<b->inline_atomics->len;i++)
        m22_container_boxes(g_array_index(b->inline_atomics,ns_inline_atomic,i).box,styles,map,depth+1);
}
/* The static document cannot mutate. Usually one layout suffices; pages with
 * size queries need a bounded re-cascade after actual geometry is available.
 * Release the previous tree before rebuilding to avoid two resident layouts. */
static void m22_cascade_layout(m13_doc *d,GPtrArray *sheets,int w){
    gboolean candidate=FALSE;
    for(guint i=0;i<sheets->len;i++)
        if(ns_css_stylesheet_has_container_rules(g_ptr_array_index(sheets,i)))candidate=TRUE;
    GHashTable *last=NULL;
    unsigned passes=0;
    uint64_t cascade_time=0, layout_time=0;
    gboolean converged=TRUE;
    ns_css_set_container_map(NULL);
    for(unsigned i=0;i<3;i++){
        ns_css_container_features_begin();
        uint64_t start=d->profile ? now_us() : 0;
        d->styles=ns_css_compute_scoped(d->dom,(const ns_css_stylesheet *const*)sheets->pdata,NULL,sheets->len);
        if(!d->styles)break;
        if(d->profile){ uint64_t t=now_us(); cascade_time+=t-start; start=t; }
        d->root=ns_layout_build(d->dom,d->styles,w,d->focused,d->caret,d->caret,&d->cache,NULL);
        if(d->profile)layout_time+=now_us()-start;
        passes++;
        d->container_geometry = !getenv("M22_NO_CQ") &&
                                (candidate || ns_css_container_units_seen());
        if(!d->root||!d->container_geometry)break;
        GHashTable *next=ns_css_container_map_new();
        m22_container_boxes(d->root,d->styles,next,0);
        unsigned count=g_hash_table_size(next);
        gboolean same=ns_css_container_maps_equal(last,next);
        fprintf(stderr,"M22 CQ pass=%u containers=%u stable=%d\n",passes,count,same);
        if(same||i==2){
            converged=same;
            g_hash_table_destroy(next);
            break;
        }
        ns_css_set_container_map(NULL);
        if(last)g_hash_table_destroy(last);
        last=next;
        ns_css_set_container_map(last);
        d->widget_count=0;
    ns_box_free(d->root);d->root=NULL;
        g_hash_table_destroy(d->styles);d->styles=NULL;
    }
    ns_css_set_container_map(NULL);
    if(last)g_hash_table_destroy(last);
    if(d->profile)fprintf(stderr,"M27 PROFILE cascade_us=%llu layout_us=%llu\n",(unsigned long long)cascade_time,(unsigned long long)layout_time);
    fprintf(stderr,"M22 CASCADE_LAYOUT passes=%u converged=%d\n",passes,converged);
}
/* Opt-in geometry trace. One entry per principal element box, including
 * inline atomics. Stable element-only sibling paths match a DOM snapshot. */
static int m23_path(const ns_node *n,char *out,size_t cap){
    const ns_node *chain[128];unsigned depth=0;
    for(;n;n=n->parent){
        if(n->kind!=NS_NODE_ELEMENT)continue;
        if(depth==128)return 0;
        chain[depth++]=n;
    }
    size_t used=0;
    while(depth){
        n=chain[--depth];unsigned index=1;
        if(n->parent)for(const ns_node *c=n->parent->first_child;c&&c!=n;c=c->next_sibling)
            if(c->kind==NS_NODE_ELEMENT)index++;
        int len=snprintf(out+used,cap-used,"/%s[%u]",n->name?n->name:"?",index);
        if(len<0||(size_t)len>=cap-used)return 0;
        used+=(size_t)len;
    }
    return used>0;
}
static void m23_field(FILE *out,const char *v){
    if(!v)return;
    for(unsigned i=0;v[i]&&i<1200;i++)
        fputc(v[i]=='\t'||v[i]=='\n'||v[i]=='\r'?' ':v[i],out);
}
static void m23_geometry(FILE *out,const ns_box *b,GHashTable *styles,unsigned depth,unsigned *count){
    if(!b||depth>512||*count>=16000)return;
    if(b->dom&&b->dom->kind==NS_NODE_ELEMENT&&b->style&&
       b->style==g_hash_table_lookup(styles,b->dom)&&b->kind!=NS_BOX_INLINE){
        char path[2048];
        if(m23_path(b->dom,path,sizeof path)){
            (*count)++;
            fprintf(out,"%s\t",path);m23_field(out,b->dom->name);
            fputc('\t',out);m23_field(out,ns_element_get_attr(b->dom,"id"));
            fputc('\t',out);m23_field(out,ns_element_get_attr(b->dom,"class"));
            fprintf(out,"\t%.3f\t%.3f\t%.3f\t%.3f",b->x,b->y,ns_box_border_width(b),ns_box_border_height(b));
            const ns_css_prop props[]={NS_CSS_DISPLAY,NS_CSS_POSITION,NS_CSS_GRID_TEMPLATE_COLUMNS,NS_CSS_GRID_TEMPLATE_ROWS,NS_CSS_ASPECT_RATIO,NS_CSS_HEIGHT,NS_CSS_MIN_HEIGHT,NS_CSS_MAX_HEIGHT,NS_CSS_FONT_SIZE,NS_CSS_OVERFLOW_Y};
            for(unsigned j=0;j<sizeof props/sizeof *props;j++){
                const ns_css_value *v=ns_style_get(b->style,props[j]);
                char *value=v?ns_css_value_serialize(v):NULL;
                fputc('\t',out);m23_field(out,value);g_free(value);
            }
            fputc('\n',out);
        }
    }
    for(const ns_box *c=b->first_child;c;c=c->next_sibling)m23_geometry(out,c,styles,depth+1,count);
    for(guint i=0;b->inline_atomics&&i<b->inline_atomics->len;i++)
        m23_geometry(out,g_array_index(b->inline_atomics,ns_inline_atomic,i).box,styles,depth+1,count);
}
/* The html element normally supplies viewport overflow. If both axes are
 * visible, a displayed body supplies it instead. Scrollbar width belongs
 * to the viewport only when specified on the root element. */
enum {
    VIEW_SCROLL_X = 1,
    VIEW_SCROLL_Y = 2,
    VIEW_BAR_X = 4,
    VIEW_BAR_Y = 8,
    VIEW_HAS_HOVER = 16
};

static const ns_node *m37_child_tag(const ns_node *parent, ns_tag tag)
{
    for (const ns_node *n = parent ? parent->first_child : NULL; n; n = n->next_sibling)
        if (ns_node_is_tag(n, tag))
            return n;
    return NULL;
}

static const char *m37_overflow(const ns_style *style, ns_css_prop axis)
{
    const char *value = style ? ns_style_keyword(style, axis) : NULL;
    if (!value && style) value = ns_style_keyword(style, NS_CSS_OVERFLOW);
    return value ? value : "visible";
}

static gboolean m37_user_scrolls(const char *overflow)
{
    return strcmp(overflow, "hidden") != 0 && strcmp(overflow, "clip") != 0;
}

static gboolean m37_has_hover(const m13_doc *d)
{
    return d->hover_compounds && d->hover_compounds->len != 0;
}

unsigned m37_viewport_interaction(const m13_doc *d)
{
    if (!d || !d->styles) return 0;
    const ns_node *html = m37_child_tag(d->dom, NS_TAG_HTML);
    const ns_style *root = html ? g_hash_table_lookup(d->styles, html) : NULL;
    const char *x = m37_overflow(root, NS_CSS_OVERFLOW_X);
    const char *y = m37_overflow(root, NS_CSS_OVERFLOW_Y);
    if (!strcmp(x, "visible") && !strcmp(y, "visible")) {
        const ns_node *body = m37_child_tag(html, NS_TAG_BODY);
        const ns_style *style = body ? g_hash_table_lookup(d->styles, body) : NULL;
        if (style && !ns_display_is_none(ns_css_display_of(style))) {
            x = m37_overflow(style, NS_CSS_OVERFLOW_X);
            y = m37_overflow(style, NS_CSS_OVERFLOW_Y);
        }
    }
    unsigned flags = (m37_user_scrolls(x) ? VIEW_SCROLL_X : 0) |
                     (m37_user_scrolls(y) ? VIEW_SCROLL_Y : 0);
    const char *width = root ? ns_style_keyword(root, NS_CSS_SCROLLBAR_WIDTH) : NULL;
    if (!width || strcmp(width, "none")) {
        if (flags & VIEW_SCROLL_X) flags |= VIEW_BAR_X;
        if (flags & VIEW_SCROLL_Y) flags |= VIEW_BAR_Y;
    }
    if (m37_has_hover(d)) flags |= VIEW_HAS_HOVER;
    return flags;
}

/* A compound containing :hover must match its static type, id and classes
 * on some node whose hover state changes. This precheck avoids a new layout
 * when crossing ordinary text on a page whose hover rules concern links. */
static void m37_hover_selectors(GPtrArray *, const GPtrArray *);

static void m37_hover_compound(GPtrArray *out, const ns_css_simple *compound)
{
    gboolean has_hover = FALSE;
    for (guint i = 0; i < compound->pseudos->len; i++) {
        const ns_css_pseudo_pred *pseudo = &g_array_index(compound->pseudos, ns_css_pseudo_pred, i);
        has_hover |= pseudo->kind == NS_CSS_PC_HOVER;
        m37_hover_selectors(out, pseudo->of_group);
    }
    if (has_hover) g_ptr_array_add(out, (gpointer)compound);
    const GPtrArray *groups[] = {compound->matches_any, compound->matches_none,
                                compound->has_groups};
    for (unsigned i = 0; i < G_N_ELEMENTS(groups); i++)
        for (guint j = 0; groups[i] && j < groups[i]->len; j++)
            m37_hover_selectors(out, g_ptr_array_index(groups[i], j));
}

static void m37_hover_selectors(GPtrArray *out, const GPtrArray *selectors)
{
    for (guint i = 0; selectors && i < selectors->len; i++) {
        const ns_css_selector *selector = g_ptr_array_index(selectors, i);
        for (guint j = 0; j < selector->compounds->len; j++)
            m37_hover_compound(out, g_ptr_array_index(selector->compounds, j));
    }
}

extern void m41_materialize_rule(const ns_css_stylesheet *, ns_css_rule *);
static gboolean m41_local_background_rule(const ns_css_stylesheet *, ns_css_rule *);

static gboolean m42_collect_color_selectors(const ns_css_stylesheet *,
                                            ns_css_rule *, GPtrArray *);

static void m37_prepare_hover(m13_doc *d, const GPtrArray *sheets)
{
    if (!d->interactive) return;
    if (!d->hover_compounds) d->hover_compounds = g_ptr_array_new();
    g_ptr_array_set_size(d->hover_compounds, 0);
    d->hover_local_background = TRUE;
    d->hover_color_safe = TRUE;
    if (!d->hover_color_selectors) d->hover_color_selectors = g_ptr_array_new();
    g_ptr_array_set_size(d->hover_color_selectors, 0);
    for (guint i = 0; i < sheets->len; i++) {
        const ns_css_stylesheet *sheet = g_ptr_array_index(sheets, i);
        if (!ns_css_stylesheet_has_hover_rules(sheet)) continue;
        for (guint j = 0; j < sheet->rules->len; j++) {
            ns_css_rule *rule = g_ptr_array_index(sheet->rules, j);
            guint begin = d->hover_compounds->len;
            m37_hover_selectors(d->hover_compounds, rule->selectors);
            if (d->hover_local_background && begin != d->hover_compounds->len &&
                !m41_local_background_rule(sheet, rule))
                d->hover_local_background = FALSE;
            if (d->hover_color_safe && begin != d->hover_compounds->len &&
                !m42_collect_color_selectors(sheet, rule, d->hover_color_selectors))
                d->hover_color_safe = FALSE;
        }
    }
}

static gboolean m37_hover_relevant(const m13_doc *d, const ns_node *node)
{
    if (node->kind != NS_NODE_ELEMENT || !node->name) return FALSE;
    for (guint i = 0; i < d->hover_compounds->len; i++) {
        const ns_css_simple *compound = g_ptr_array_index(d->hover_compounds, i);
        if (compound->type && strcmp(compound->type, "*") &&
            !strchr(node->name, ':') && !compound->type_has_colon &&
            g_ascii_strcasecmp(compound->type, node->name))
            continue;
        const char *id = compound->id ? ns_element_get_attr(node, "id") : NULL;
        if (compound->id && (!id || strcmp(compound->id, id)))
            continue;
        guint j = 0;
        for (; j < compound->classes->len; j++) {
            const char *cls = g_ptr_array_index(compound->classes, j);
            if (!ns_node_has_class(node, cls, strlen(cls))) break;
        }
        if (j == compound->classes->len) return TRUE;
    }
    return FALSE;
}

static gboolean m37_hover_changed(const m13_doc *d, const ns_node *a, const ns_node *b)
{
    unsigned da = 0, db = 0;
    for (const ns_node *n = a; n; n = n->parent) da++;
    for (const ns_node *n = b; n; n = n->parent) db++;
    while (a != b) {
        if (da >= db && a) {
            if (m37_hover_relevant(d, a)) return TRUE;
            a = a->parent;
            da--;
        } else {
            if (m37_hover_relevant(d, b)) return TRUE;
            b = b->parent;
            db--;
        }
    }
    return FALSE;
}

/* A restyle can rebuild independently scrolling boxes. Remember offsets by
 * their principal DOM element, then clamp them to the new scroll bounds. */
typedef struct {
    double x, y;
} m37_scroll_offset;

static void m37_nested_offsets(m13_doc *d, ns_box *box, GHashTable *saved, gboolean restore)
{
    if (box->dom && box->style && box->style == g_hash_table_lookup(d->styles, box->dom)) {
        if (restore) {
            const m37_scroll_offset *offset = g_hash_table_lookup(saved, box->dom);
            if (offset) {
                box->scroll_x = CLAMP(offset->x, 0, box->scroll_max_x);
                box->scroll_y = CLAMP(offset->y, 0, box->scroll_max_y);
            }
        } else if (box->scroll_x != 0 || box->scroll_y != 0) {
            m37_scroll_offset *offset = g_new(m37_scroll_offset, 1);
            *offset = (m37_scroll_offset){box->scroll_x, box->scroll_y};
            g_hash_table_replace(saved, (gpointer)box->dom, offset);
        }
    }
    for (ns_box *child = box->first_child; child; child = child->next_sibling)
        m37_nested_offsets(d, child, saved, restore);
    for (guint i = 0; box->inline_atomics && i < box->inline_atomics->len; i++) {
        ns_box *child = g_array_index(box->inline_atomics, ns_inline_atomic, i).box;
        if (child) m37_nested_offsets(d, child, saved, restore);
    }
}

static void release_image_sheets(GPtrArray *sheets)
{
    if (!sheets) return;
    for(guint i=0;i<sheets->len;i++){
        ns_css_stylesheet *sh=g_ptr_array_index(sheets,i);
        if(!sh)continue;
        for(guint j=i+1;j<sheets->len;j++)
            if(g_ptr_array_index(sheets,j)==sh)sheets->pdata[j]=NULL;
        ns_css_stylesheet_free(sh);
    }
    g_ptr_array_free(sheets,TRUE);
}

static void refresh_image_geometry(m13_doc *d)
{
    d->risk_count = d->local_effects = d->global_effects = 0;
    d->scroll_reuse=scan_box(d,d->root,0,NULL,0,0);
    fprintf(stderr,"M15 plan reuse=%d spans=%u local=%u global=%u\n",d->scroll_reuse,d->risk_count,d->local_effects,d->global_effects);
    for(unsigned i=0;i<d->risk_count&&i<32;i++)fprintf(stderr,"M15 span %d %d\n",d->risks[i].top,d->risks[i].bottom);
    extern double m32_layout_right(const ns_box *, double, gboolean *);
    d->nested_scroll = FALSE;
    double right = m32_layout_right(d->root, d->layout_width, &d->nested_scroll);
    double bottom = ns_box_max_bottom(d->root, d->layout_height);
    d->doc_width = right <= d->layout_width + 0.5 ? d->width :
        (int)fmin(1000000, fmax(d->width, ceil(right)));
    d->doc_height = bottom <= d->layout_height + 0.5 ? d->height :
        (int)fmin(1000000, fmax(d->height, ceil(bottom)));
    const char *trace=getenv("M23_LAYOUT_TRACE");
    if(trace&&*trace){
        FILE *out=fopen(trace,"w");
        if(out){
            fprintf(out,"path\ttag\tid\tclass\tx\ty\tw\th\tdisplay\tposition\tgrid-template-columns\tgrid-template-rows\taspect-ratio\theight\tmin-height\tmax-height\tfont-size\toverflow-y\n");
            unsigned count=0;m23_geometry(out,d->root,d->styles,0,&count);
            fclose(out);fprintf(stderr,"M23 TRACE boxes=%u\n",count);
        }else fprintf(stderr,"M23 TRACE failed\n");
    }
    w07_release_layout_transients();w07_release_css_transients();
}

static int m37_relayout(m13_doc *d, gboolean restyle)
{
    if (!d || d != active || !d->root) return 0;
    d->cache.layout_dirty = FALSE;
    clear_scroll_cache(d);
    d->widget_count=0;
    ns_box_free(d->root);
    d->root = NULL;
    if (d->layout_sheets && (restyle || d->container_geometry)) {
        g_hash_table_destroy(d->styles);
        d->styles = NULL;
        ns_css_relayout_enter();
        ns_css_style_element_cache_begin();
        m22_cascade_layout(d, d->layout_sheets, d->layout_width);
        ns_css_relayout_leave();
        if (!d->cache.pending_intrinsic && !m37_has_hover(d)) {
            release_image_sheets(d->layout_sheets);
            d->layout_sheets = NULL;
        }
    } else {
        d->root = ns_layout_build(d->dom, d->styles, d->layout_width, d->focused, d->caret, d->caret, &d->cache, NULL);
    }
    if (!d->root || !d->styles) return 0;
    for (unsigned i = 0; i < d->cache.count; i++) {
        d->cache.entries[i].visible = FALSE;
        d->cache.entries[i].paint_bands = 0;
        d->cache.entries[i].painted_top = d->cache.entries[i].painted_bottom = 0;
    }
    refresh_image_geometry(d);
    return 1;
}

int m30_relayout_images(m13_doc *d)
{
    return m37_relayout(d, FALSE);
}

static gboolean view_size_fits(int w, int h)
{
    return w > 0 && w <= 32767 && h > 0 && h <= MAX_H &&
           (uint64_t)w * h <= 3840 * 2160;
}

static void set_view_size(m13_doc *d, int w, int h, int zoom)
{
    d->width = w;
    d->height = h;
    extern void m35_set_reading_scale(int);
    d->zoom = zoom;
    d->layout_width = w;
    d->layout_height = h;
    m35_set_reading_scale(zoom);
}

m13_doc *m32_open(const uint8_t *html,size_t len,int w,int h,const char *base,m13_fetch fetch,void *ctx,int defer_fixed_images,int zoom,int interactive){
    if(active||!html||len>HTML_CAP||!view_size_fits(w,h)||!fetch||!base||zoom<50||zoom>200)return NULL;
    m13_doc *d=calloc(1,sizeof *d);
    if(!d)return NULL;
    d->cache.defer_fixed_images = defer_fixed_images &&
        (g_str_has_prefix(base, "https://") || g_str_has_prefix(base, "http://") ||
         g_str_has_prefix(base, "file://"));
    d->profile=getenv("M15_PROFILE")!=NULL;
    uint64_t opened=d->profile ? now_us() : 0;
    d->cache.defer_backgrounds = d->cache.defer_fixed_images &&
        getenv("M27_EAGER_BACKGROUNDS") == NULL;
    d->cache.defer_intrinsic = d->cache.defer_fixed_images &&
        getenv("M30_EAGER_INTRINSIC") == NULL;
    active=d;set_view_size(d,w,h,zoom);d->cache.fetch=fetch;d->cache.ctx=ctx;
    d->base=g_strdup(base);
    d->interactive = interactive;
    char *source=malloc(len+1);
    if(!source)goto fail;
    memcpy(source,html,len);source[len]=0;
    d->dom=ns_html_parse_with_scripting(source,len,FALSE);
    free(source);
    if(!d->dom)goto fail;
    ns_node_own_strings_deep(d->dom);ns_node_attach_backing(d->dom,NULL,NULL);
    ns_css_set_viewport(d->layout_width,d->layout_height);ns_paint_register_font_oracle();
    ns_css_relayout_enter();ns_css_set_doc_base(base);ns_css_style_element_cache_begin();
    GPtrArray *sheets=g_ptr_array_new();collect(d,sheets,base);
    if(d->profile)fprintf(stderr,"M27 PROFILE html_and_sheets_us=%llu\n",(unsigned long long)(now_us()-opened));
    m22_cascade_layout(d,sheets,d->layout_width);
    ns_css_relayout_leave();
    m37_prepare_hover(d, sheets);
    if (m37_has_hover(d) || (d->container_geometry && d->cache.pending_intrinsic))
        d->layout_sheets = sheets;
    else release_image_sheets(sheets);
    w07_release_css_transients();
    if(!d->styles||!d->root)goto fail;
    if(getenv("M21_LAYOUT_DIAG")){
        unsigned count=0;
        for(const ns_node *n=d->dom;n&&count<24;){
            if(ns_node_is_tag(n,NS_TAG_MAIN)||ns_node_is_tag(n,NS_TAG_H1)||
               ns_node_is_tag(n,NS_TAG_H2)||ns_node_is_tag(n,NS_TAG_HEADER)){
                const ns_style *st=g_hash_table_lookup(d->styles,n);
                const ns_box *box=ns_box_find(d->root,n);
                const char *disp=st?ns_style_keyword(st,NS_CSS_DISPLAY):NULL;
                const char *vis=st?ns_style_keyword(st,NS_CSS_VISIBILITY):NULL;
                const ns_css_value *op=st?ns_style_get(st,NS_CSS_OPACITY):NULL;
                const char *id=ns_element_get_attr(n,"id"),*cl=ns_element_get_attr(n,"class");
                fprintf(stderr,"M21 LAYOUT %s id=%.80s class=%.120s display=%s visibility=%s opacity=%g box=%d x=%.1f y=%.1f w=%.1f h=%.1f\n",
                       n->name?n->name:"?",id?id:"",cl?cl:"",disp?disp:"?",vis?vis:"?",op&&op->kind==NS_CSS_V_LENGTH?op->u.length.v:1.0,
                       box!=NULL,box?box->x:0,box?box->y:0,box?box->content_width:0,box?box->content_height:0);
                count++;
            }
            if(n->first_child){n=n->first_child;continue;}
            while(n!=d->dom&&!n->next_sibling)n=n->parent;
            if(n==d->dom)break;n=n->next_sibling;
        }
    }
    d->profile=getenv("M15_PROFILE")!=NULL;
    refresh_image_geometry(d);
    return d;
fail:
    m13_close(d);return NULL;
}
m13_doc *m25_open(const uint8_t *html,size_t len,int w,int h,const char *base,m13_fetch fetch,void *ctx,int defer_fixed_images){
    return m32_open(html,len,w,h,base,fetch,ctx,defer_fixed_images,100,FALSE);
}

int m32_width(const m13_doc *d){return d?d->doc_width:0;}
int m32_nested(const m13_doc *d){return d && d->nested_scroll;}

/* Keep a document position, identified by its DOM owner and inline text,
 * through a full rebuild of the box tree. Fixed and sticky chrome can
 * cover the top of the viewport without becoming the reading position. */
typedef struct {
    const ns_box *box;
    const ns_node *owner;
    double x, y, score, position, fraction;
    gsize byte;
    guint text_hash;
    gboolean text;
    gboolean ambiguous;
} reading_anchor;

typedef struct {
    double left, top, right, bottom;
    double x, y;
} reading_view;

static gboolean reading_anchor_walkable(const ns_box *box)
{
    const ns_css_value *position = box->style ?
        ns_style_get(box->style, NS_CSS_POSITION) : NULL;
    if (ns_css_keyword_is(position, "fixed") || ns_css_keyword_is(position, "sticky"))
        return FALSE;
    /* Independently scrolling subtrees have separate reading positions. */
    return !box->scrolls || (!box->scroll_max_y && !box->scroll_max_x) ||
           !box->parent || ns_node_is_tag(box->dom, NS_TAG_BODY) ||
           ns_node_is_tag(box->dom, NS_TAG_HTML);
}

static void reading_walk(const ns_box *box, const ns_node *owner, double dx, double dy,
                         const reading_view *view, reading_anchor *anchor, unsigned depth)
{
    if (!box || depth > 512 || !reading_anchor_walkable(box)) return;
    if (box->dom) owner = box->dom;
    gboolean text = box->kind == NS_BOX_INLINE && box->text && *box->text &&
                    !box->vertical_wm;
    gboolean image = box->kind == NS_BOX_IMAGE || box->kind == NS_BOX_SVG;
    if (!view || box->paint_bottom <= box->paint_top ||
        (box->paint_bottom + dy > view->top && box->paint_top + dy < view->bottom)) {
        if (owner && (text || image) && ns_paint_box_paints_itself(box)) {
            double x = box->x + dx, y = box->y + dy;
            if (image) {
                x += box->margin.left + box->border.left + box->padding.left;
                y += box->margin.top + box->border.top + box->padding.top;
            }
            if (view) {
                double right = x + box->content_width, bottom = y + box->content_height;
                if (x < right && y < bottom &&
                    x < view->right && right > view->left &&
                    y < view->bottom && bottom > view->top) {
                    double px = CLAMP(view->x, x, right);
                    double py = CLAMP(view->y, y, bottom);
                    double score = fabs(py - view->y) + fabs(px - view->x) / 4 +
                                   (text ? 0 : 24);
                    if (score < anchor->score) {
                        anchor->box = box;
                        anchor->owner = owner;
                        anchor->x = x;
                        anchor->y = y;
                        anchor->score = score;
                        anchor->text = text;
                    }
                }
            } else if (owner == anchor->owner && text == anchor->text &&
                       (!text || g_str_hash(box->text) == anchor->text_hash)) {
                if (anchor->box) anchor->ambiguous = TRUE;
                anchor->box = box;
                anchor->y = y;
            }
        }
        double cx = dx - box->scroll_x, cy = dy - box->scroll_y;
        for (const ns_box *child = box->first_child; child; child = child->next_sibling)
            reading_walk(child, owner, cx, cy, view, anchor, depth + 1);
        for (guint i = 0; box->inline_atomics && i < box->inline_atomics->len; ++i) {
            const ns_inline_atomic *a = &g_array_index(box->inline_atomics, ns_inline_atomic, i);
            if (a->box)
                reading_walk(a->box, owner, cx + box->x + a->owner_offset_x - a->box->x,
                             cy + box->y + a->owner_offset_y - a->box->y,
                             view, anchor, depth + 1);
        }
    }
}

static gboolean reading_line_y(const ns_box *box, gsize byte, double *y)
{
    if (byte >= strlen(box->text)) return FALSE;
    return ns_paint_inline_range_extents(box, byte, 1, NULL, y, NULL, NULL);
}

static reading_anchor reading_capture(const m13_doc *d, int scroll)
{
    reading_anchor anchor = {.score = INFINITY};
    if (scroll <= 0 || !d->root) return anchor;
    double top_band = MIN(96, d->height);
    reading_view view = {d->scroll_x, scroll, d->scroll_x + d->width,
                         scroll + top_band, d->scroll_x + d->width / 2.0,
                         scroll + MIN(24, top_band / 2)};
    reading_walk(d->root, NULL, 0, 0, &view, &anchor, 0);
    if (!anchor.box) return anchor;

    const ns_box *box = anchor.box;
    double py = CLAMP(view.y - anchor.y, 0, MAX(0, box->content_height - 1));
    if (anchor.text) {
        double line_y;
        double px = CLAMP(MAX(view.left, anchor.x) + 2 - anchor.x, 0, MAX(0, box->content_width - 1));
        if (!ns_paint_inline_xy_to_byte(box, px, py, &anchor.byte) ||
            !reading_line_y(box, anchor.byte, &line_y)) {
            anchor.owner = NULL;
        } else {
            anchor.text_hash = g_str_hash(box->text);
            anchor.position = anchor.y + line_y;
        }
    } else {
        anchor.position = anchor.y + py;
        anchor.fraction = py / box->content_height;
    }
    anchor.box = NULL;
    return anchor;
}

static int reading_restore(const m13_doc *d, reading_anchor anchor, int scroll)
{
    int limit = MAX(0, d->doc_height - d->height);
    if (!anchor.owner) return MIN(scroll, limit);
    reading_walk(d->root, NULL, 0, 0, NULL, &anchor, 0);
    if (!anchor.box || anchor.ambiguous) return MIN(scroll, limit);
    double offset;
    if (anchor.text) {
        if (!reading_line_y(anchor.box, anchor.byte, &offset))
            return MIN(scroll, limit);
    } else {
        offset = anchor.fraction * anchor.box->content_height;
    }
    double result = scroll + anchor.y + offset - anchor.position;
    return isfinite(result) ? (int)CLAMP(floor(result + 0.5), 0, limit) : MIN(scroll, limit);
}

static int m38_fragment_position(m13_doc *, const ns_node *);

int m32_resize(m13_doc *d, int w, int h, int zoom, int *scroll)
{
    if (!d || d != active || !view_size_fits(w,h) || zoom < 50 || zoom > 200)
        return 0;
    const ns_node *fragment = d->fragment_target;
    if (fragment && m38_fragment_position(d, fragment) != *scroll)
        fragment = NULL;
    reading_anchor anchor = {0};
    if (!fragment && d->zoom != zoom) anchor = reading_capture(d, *scroll);
    clear_scroll_cache(d);
    set_view_size(d,w,h,zoom);
    ns_css_set_viewport(d->layout_width,d->layout_height);
    if (d->hover_compounds) g_ptr_array_set_size(d->hover_compounds, 0);
    release_image_sheets(d->layout_sheets);
    GPtrArray *sheets = g_ptr_array_new();
    collect(d,sheets,d->base);
    d->layout_sheets = sheets;
    m37_prepare_hover(d, sheets);
    if (!m37_relayout(d, TRUE)) return 0;
    int aligned = fragment ? m38_fragment_position(d, fragment) : -1;
    *scroll = aligned >= 0 ? aligned : reading_restore(d, anchor, *scroll);
    return 1;
}

int m32_pan(m13_doc *d, int x)
{
    if (!d || d != active) return 0;
    x = CLAMP(x, 0, d->doc_width - d->width);
    if (x != d->scroll_x) {
        d->scroll_x = x;
        clear_scroll_cache(d);
        d->reset_view = TRUE;
    }
    return x;
}

int m13_height(const m13_doc *d){return d?d->doc_height:0;}
static int clamp_scroll(m13_doc *d,int scroll){
    if(scroll<0)return 0;
    return scroll>d->doc_height-d->height?d->doc_height-d->height:scroll;
}
static gboolean can_shift_pixels(const m13_doc *d, int scroll, int previous)
{
    return d->scroll_reuse && previous >= 0 && previous <= d->doc_height - d->height &&
           abs(scroll - previous) < d->height;
}

int m29_can_preview(const m13_doc *d)
{
    return d && d == active && d->scroll_reuse;
}

/* Called only after the completed band's temporary surface is destroyed.
 * Callback borrows RGB for this call, cannot reenter the engine.
 * Return 0 to stop notifications, not painting. */
typedef int (*m18_band_fn)(void *,const uint8_t *,size_t,int,int);
typedef int (*m29_keep_fn)(void *);
static m29_keep_fn keep_painting;
static void *keep_context;

gboolean m29_paint_continue(void)
{
    return !keep_painting || keep_painting(keep_context);
}

/* Only valid, document-anchored RGB rows enter the cache. A bitmap lets us
 * keep useful rows from a partially painted band without charging metadata
 * to every row of a long document. The current viewport owns its own RGB. */
#define CACHE_BAND_ROWS 32
struct cache_band {
    struct cache_band *next;
    int top;
    uint32_t valid;
    uint8_t pixels[];
};

static void remove_cache_band(m13_doc *d, struct cache_band **link)
{
    struct cache_band *band = *link;
    *link = band->next;
    free(band);
    d->cache_bytes -= sizeof(*band) + (size_t)d->width * 3 * CACHE_BAND_ROWS;
}

static void clear_scroll_cache(m13_doc *d)
{
    while (d->render_cache) remove_cache_band(d, &d->render_cache);
}

static int cache_distance(const m13_doc *d, int top, int scroll)
{
    return MAX(0, MAX(scroll - (top + CACHE_BAND_ROWS), top - (scroll + d->height)));
}

/* Bands are ordered from most to least recently used. Evict the most
 * distant band first, breaking ties with recency. */
static struct cache_band **cache_victim(m13_doc *d, int scroll)
{
    struct cache_band **victim = NULL;
    int distance = -1;
    for (struct cache_band **link = &d->render_cache; *link; link = &(*link)->next) {
        int candidate = cache_distance(d, (*link)->top, scroll);
        if (candidate >= distance) {
            distance = candidate;
            victim = link;
        }
    }
    return victim;
}

size_t m33_cache_budget(m13_doc *d, size_t limit, int scroll)
{
    if (!d) return 0;
    d->cache_limit = limit;
    while (d->cache_bytes > limit) remove_cache_band(d, cache_victim(d, scroll));
    return d->cache_bytes;
}

static struct cache_band *cached_band(m13_doc *d, int top, size_t stride,
                                      int scroll, gboolean create)
{
    for (struct cache_band **link = &d->render_cache; *link; link = &(*link)->next) {
        struct cache_band *band = *link;
        if (band->top == top) {
            *link = band->next;
            band->next = d->render_cache;
            d->render_cache = band;
            return band;
        }
    }
    size_t bytes = sizeof(struct cache_band) + stride * CACHE_BAND_ROWS;
    if (!create || bytes > d->cache_limit) return NULL;
    if (d->cache_bytes + bytes > d->cache_limit) {
        struct cache_band **victim = cache_victim(d, scroll);
        if (!victim || cache_distance(d, top, scroll) >
                       cache_distance(d, (*victim)->top, scroll))
            return NULL;
        remove_cache_band(d, victim);
    }
    struct cache_band *band = malloc(bytes);
    if (!band) return NULL;
    band->top = top;
    band->valid = 0;
    band->next = d->render_cache;
    d->render_cache = band;
    d->cache_bytes += bytes;
    return band;
}

static void invalidate_scroll_image(m13_doc *d, const struct image_entry *entry)
{
    if (!d || !d->render_cache) return;
    if (entry->untracked_paint) {
        clear_scroll_cache(d);
        return;
    }
    int top = entry->painted_top, bottom = entry->painted_bottom;
    if (bottom <= top) return;
    for (struct cache_band **link = &d->render_cache; *link;) {
        const struct cache_band *band = *link;
        if (band->top < bottom && band->top + CACHE_BAND_ROWS > top)
            remove_cache_band(d, link);
        else
            link = &(*link)->next;
    }
}

static gboolean cacheable_rows(const m13_doc *d, int scroll, uint8_t *unsafe_rows)
{
    // Never let cached pixels hide a pending image request. The renderer
    // must rediscover placeholders each time they intersect the viewport.
    for (unsigned i = 0; i < d->cache.count; ++i) {
        const struct image_entry *entry = &d->cache.entries[i];
        if (entry->attempted) continue;
        if (entry->untracked_paint) return FALSE;
        mark_rows(unsafe_rows, d->height, entry->painted_top - scroll, entry->painted_bottom - scroll, 0);
    }
    for (unsigned i = 0; i < d->risk_count; ++i)
        mark_rows(unsafe_rows, d->height, d->risks[i].top - scroll, d->risks[i].bottom - scroll, 1);
    return TRUE;
}

static void remember_scroll_rows(m13_doc *d, int prior, int scroll, int top, int end,
                                 const uint8_t *rgb, const uint8_t *dirty, size_t stride)
{
    if (!d->cache_limit) return;
    uint8_t unsafe_rows[MAX_H] = {0};
    if (!cacheable_rows(d, prior, unsafe_rows)) return;
    while (top < end) {
        int absolute = prior + top;
        int offset = absolute % CACHE_BAND_ROWS;
        int stop = MIN(end, top + CACHE_BAND_ROWS - offset);
        struct cache_band *band = NULL;
        for (int y = top; y < stop; ++y) {
            if (dirty[y] || unsafe_rows[y]) continue;
            if (!band) band = cached_band(d, absolute - offset, stride, scroll, TRUE);
            if (!band) break;
            int slot = offset + y - top;
            memcpy(band->pixels + slot * stride, rgb + y * stride, stride);
            band->valid |= 1u << slot;
        }
        top = stop;
    }
}

static int restore_scroll_rows(m13_doc *d, int scroll, uint8_t *rgb,
                               uint8_t *dirty, uint8_t *restored, size_t stride)
{
    if (!d->render_cache) return 0;
    uint8_t unsafe_rows[MAX_H] = {0};
    if (!cacheable_rows(d, scroll, unsafe_rows)) return 0;
    int count = 0;
    for (int y = 0; y < d->height;) {
        int row = scroll + y;
        int offset = row % CACHE_BAND_ROWS;
        int end = MIN(d->height, y + CACHE_BAND_ROWS - offset);
        struct cache_band *band = cached_band(d, row - offset, stride, scroll, FALSE);
        if (band) {
            for (int i = y; i < end; ++i) {
                int slot = offset + i - y;
                if (dirty[i] && !unsafe_rows[i] && (band->valid & (1u << slot))) {
                    memcpy(rgb + i * stride, band->pixels + slot * stride, stride);
                    dirty[i] = 0;
                    restored[i] = 1;
                    ++count;
                }
            }
        }
        y = end;
    }
    return count;
}

static int paint(m13_doc *d,int scroll,int previous,uint8_t *rgb,size_t len,
                 int *paint_rows,m18_band_fn band,void *ctx,int image_damage,m29_keep_fn keep,uint8_t *pending,
                 struct m41_span *pixels,const struct m41_rect *clip){
    if(!d||d!=active||!rgb||len!=(size_t)d->width*d->height*3)return -1;
    scroll=clamp_scroll(d,scroll);
    int prior_view = previous;
    previous = m25_prepare_paint(d, scroll, previous);
    uint8_t scratch_dirty[MAX_H] = {0};
    // An interactive caller keeps this mask with the RGB viewport. A row is
    // clean only after the relevant paint band completed.
    uint8_t *dirty = pending ? pending : scratch_dirty;
    uint64_t t0=d->profile?now_us():0, prep=0,setup=0,raster=0,pack=0,cleanup=0;
    unsigned passes=0;
    int h=d->height;
    const size_t stride = (size_t)d->width * 3;
    int left = clip ? clip->left : 0;
    int right = clip ? clip->right : d->width;
    uint8_t restored_rows[MAX_H] = {0};
    if (pending && d->scroll_reuse && prior_view >= 0 && scroll != prior_view &&
        !d->reset_view && !image_damage && d->cache_limit) {
        int delta = CLAMP(scroll - prior_view, -h, h);
        // Protect bands in the destination while admitting departing rows.
        remember_scroll_rows(d, prior_view, scroll, delta < 0 ? h + delta : 0,
                             delta > 0 ? delta : h, rgb, dirty, stride);
    }
    if (d->reset_view) {
        previous = prior_view = -1;
        d->reset_view = FALSE;
        for (unsigned i = 0; i < d->cache.count; i++) {
            d->cache.entries[i].visible = FALSE;
            d->cache.entries[i].paint_bands = 0;
        }
        image_damage = -1;
    }
    if (image_damage != 0) {
        if (image_damage < 0) {
            mark_rows(dirty, h, clip ? clip->top : 0, clip ? clip->bottom : h, 0);
        } else {
            unsigned bands = (unsigned)image_damage;
            unsigned expanded;
            do {
                expanded = bands;
                for (unsigned i = 0; i < d->risk_count; i++) {
                    int lo = d->risks[i].top - scroll, hi = d->risks[i].bottom - scroll;
                    if (lo < 0) lo = 0;
                    if (hi > h) hi = h;
                    if (hi <= lo) continue;
                    unsigned span = 0;
                    for (int index = lo / BAND_H; index <= (hi - 1) / BAND_H; index++)
                        span |= 1u << index;
                    if (span & bands) expanded |= span;
                }
                if (expanded == bands) break;
                bands = expanded;
            } while (TRUE);
            for (int top = 0; top < h; top += BAND_H)
                if (bands & (1u << (top / BAND_H)))
                    mark_rows(dirty, h, top, top + BAND_H, 0);
        }
    } else if(previous>=0&&previous<=d->doc_height-h&&scroll==previous){
        /* Resume any rows left dirty by an interrupted paint at this position. */
    } else if(can_shift_pixels(d, scroll, prior_view)){
        int delta=scroll-prior_view;
        if (previous < 0) {
            mark_rows(dirty, h, 0, h, 0);
        } else if(delta>0){
            memmove(rgb,rgb+(size_t)delta*stride,(size_t)(h-delta)*stride);
            memmove(dirty, dirty + delta, (size_t)(h - delta));
            mark_rows(dirty,h,h-delta,h,0);
        }else{
            memmove(rgb+(size_t)(-delta)*stride,rgb,(size_t)(h+delta)*stride);
            memmove(dirty - delta, dirty, (size_t)(h + delta));
            mark_rows(dirty,h,0,-delta,0);
        }
        /* Local content is anchored to the document, including the clip of
         * fixed backgrounds on ordinary (non-root) elements. Shifted old ink
         * and new ink have the same document span. Reference-band repaint also
         * avoids changed group boundaries for effects. */
        for(unsigned i=0;i<d->risk_count;i++)mark_rows(dirty,h,d->risks[i].top-scroll,d->risks[i].bottom-scroll,1);
    }else mark_rows(dirty,h,0,h,0);
    int restored = 0;
    if (pending && d->scroll_reuse && !image_damage && scroll != prior_view) {
        restored = restore_scroll_rows(d, scroll, rgb, dirty, restored_rows, stride);
        for (unsigned i = 0; i < d->risk_count; ++i)
            mark_rows(dirty,h,d->risks[i].top-scroll,d->risks[i].bottom-scroll,1);
    }
    int painted=0;for(int i=0;i<h;i++)painted+=dirty[i]!=0;
    if(paint_rows)*paint_rows=painted;
    if(d->profile)prep=now_us()-t0;
    if (restored && d->profile)
        fprintf(stderr,"M31 SCROLL_CACHE y=%d rows=%d\n", scroll, restored);
    // Include restored rows in the completed frame's damage, even when
    // an entirely cached viewport requires zero raster work.
    for (int top = 0; band && top < h;) {
        if (!restored_rows[top] || dirty[top]) { ++top; continue; }
        int end = top + 1;
        while (end < h && restored_rows[end] && !dirty[end]) ++end;
        if (!band(ctx, rgb, len, top, end - top)) return -2;
        top = end;
    }
    ns_paint_set_js(NULL);ns_paint_set_anim(NULL);
    const gboolean short_first_band = (band || pixels) && previous < 0 && !d->risk_count &&
                                      !d->local_effects && !d->global_effects;
    for(int top=0;top<h;){
        if (keep && !keep(ctx)) return -2;
        if(!dirty[top]){top++;continue;}
        int end=(short_first_band && top==0) ? 64 : ((top/BAND_H)+1)*BAND_H;
        if(end>h)end=h;
        int last=top+1;while(last<end&&dirty[last])last++;
        int rows=last-top;
        uint64_t t=d->profile?now_us():0;
        passes++;
        gfx_surface_t *s=gfx_image_surface_create(GFX_FORMAT_ARGB32,right-left,rows);
        if(gfx_surface_status(s)!=GFX_STATUS_SUCCESS){gfx_surface_destroy(s);return -1;}
        gfx_surface_set_device_offset(s,-left,-top);
        gfx_t *g=gfx_create(s);
        if(gfx_status(g)!=GFX_STATUS_SUCCESS){gfx_destroy(g);gfx_surface_destroy(s);return -1;}
        gfx_set_source_rgb(g,1,1,1);gfx_paint(g);
        ns_paint_set_device_viewport(0,0,d->width,d->height);
        gfx_translate(g,-d->scroll_x,-scroll);
        if(d->profile){setup+=now_us()-t;t=now_us();}
        d->recording_band = 1u << (top / BAND_H);
        d->widget_scroll=scroll;
        d->recording_top = scroll + top;
        d->recording_bottom = scroll + last;
        keep_painting = keep;
        keep_context = ctx;
        ns_paint(g,d->root,NULL);
        keep_painting = NULL;
        keep_context = NULL;
        d->recording_band = 0;
        if (keep && !keep(ctx)) {
            gfx_destroy(g);
            gfx_surface_destroy(s);
            return -2;
        }
        if(d->profile){raster+=now_us()-t;t=now_us();}
        if(gfx_status(g)!=GFX_STATUS_SUCCESS){gfx_destroy(g);gfx_surface_destroy(s);return -1;}
        gfx_surface_flush(s);const uint8_t *p=gfx_image_surface_get_data(s);
        int stride=gfx_image_surface_get_stride(s);
        for(int y=0;y<rows;y++) {
            uint8_t *out = rgb + ((size_t)(top+y)*d->width+left)*3;
            const uint8_t *in = p + (size_t)y*stride;
            if (!pixels) {
                for (int x=left; x<right; x++, in+=4, out+=3) {
                    uint32_t v;
                    memcpy(&v, in, 4);
                    out[0]=v>>16; out[1]=v>>8; out[2]=v;
                }
                continue;
            }
            struct m41_span span = {0};
            int gap = 4, gap_left = 0, gap_right = 0;
            for (int x=left; x<right; x++, in+=4, out+=3) {
                uint32_t v;
                memcpy(&v, in, 4);
                uint8_t r=v>>16, g=v>>8, b=v;
                if (out[0]==r && out[1]==g && out[2]==b) continue;
                if (!span.right) {
                    span.left = x;
                } else if (x - span.right > gap) {
                    gap = x - span.right;
                    gap_left = span.right;
                    gap_right = x;
                }
                span.right = x+1;
                out[0]=r; out[1]=g; out[2]=b;
            }
            if (gap_right) {
                span.far_left = gap_right;
                span.far_right = span.right;
                span.right = gap_left;
            }
            pixels[top+y] = span;
        }
        if(d->profile){pack+=now_us()-t;t=now_us();}
        gfx_destroy(g);gfx_surface_destroy(s);
        if(d->profile)cleanup+=now_us()-t;
        if (band && !band(ctx,rgb,len,top,rows)) {
            if (keep) return -2;
            band = NULL;
        }
        memset(dirty + top, 0, (size_t)rows);
        top=last;
    }
    if(d->profile)fprintf(stderr,"M15 PROFILE scroll=%d rows=%d passes=%u prep_us=%llu setup_us=%llu raster_us=%llu pack_us=%llu cleanup_us=%llu\n",scroll,painted,passes,(unsigned long long)prep,(unsigned long long)setup,(unsigned long long)raster,(unsigned long long)pack,(unsigned long long)cleanup);
    return scroll;
}
int m18_paint(m13_doc *d,int scroll,int previous,uint8_t *rgb,size_t len,
              int *paint_rows,m18_band_fn band,void *ctx){
    return paint(d,scroll,previous,rgb,len,paint_rows,band,ctx,0,NULL,NULL,NULL,NULL);
}

int m29_paint(m13_doc *d,int scroll,int previous,uint8_t *rgb,size_t len,
              int *paint_rows,m18_band_fn band,void *ctx,int damage,m29_keep_fn keep,uint8_t *pending)
{
    if (d && d == active) d->hover_damage = (struct m41_rect){0};
    return paint(d,scroll,previous,rgb,len,paint_rows,band,ctx,damage,keep,pending,NULL,NULL);
}

extern void m41_gfx_fast_edges(int);

void m41_set_fast_paint(m13_doc *d, int enabled)
{
    m41_gfx_fast_edges(enabled);
    if (d && d == active) {
        clear_scroll_cache(d);
        d->reset_view = TRUE;
    }
}

int m41_paint_pixels(m13_doc *d,int scroll,int prior,uint8_t *rgb,size_t len,int image_damage,
                     m29_keep_fn keep,void *ctx,uint8_t *pending,struct m41_span *pixels)
{
    if (!d || d != active) return -1;
    struct m41_rect box = d->hover_damage;
    d->hover_damage = (struct m41_rect){0};
    const struct m41_rect *clip = (prior==scroll && !image_damage && box.right > box.left) ? &box : NULL;
    if (d->profile)
        fprintf(stderr, "M41 RASTER width=%d height=%d local=%d\n",
                clip ? box.right-box.left : d->width,
                clip ? box.bottom-box.top : d->height,
                clip && (box.left != 0 || box.right != d->width));
    if (d->profile && clip && box.left == 0 && box.right == d->width)
        fprintf(stderr, "M42 BANDS top=%d bottom=%d\n", box.top, box.bottom);
    return paint(d,scroll,prior,rgb,len,NULL,NULL,ctx,image_damage,keep,pending,pixels,clip);
}

int m13_paint(m13_doc *d,int scroll,int previous,uint8_t *rgb,size_t len,int *paint_rows){
    return m18_paint(d,scroll,previous,rgb,len,paint_rows,NULL,NULL);
}
int m13_hit(m13_doc *d,int scroll,int x,int y,char *out,size_t cap){
    if(!d||d!=active||x<0||y<0||x>=d->width||y>=d->height||!out||cap==0)return -1;
    scroll=clamp_scroll(d,scroll);
    ns_box_set_hit_viewport(d->scroll_x,scroll);
    /* Use the actual DOM target (including atomic images and block boxes)
     * rather than only the text range. Do not click through unrelated layers. */
    const ns_node *target=ns_box_hit_dom(d->root,x+d->scroll_x,y+scroll);
    const char *href=NULL;
    for(const ns_node *n=target;n;n=n->parent)
        if(ns_node_is_tag(n,NS_TAG_A)){
            href=ns_element_get_attr(n,"href");
            if(href)break;
        }
    if(href&&!*href)href="#";
    if(!href||!*href){out[0]=0;return 0;}
    size_t n=strlen(href);
    if(n>=cap)return -1;
    memcpy(out,href,n+1);return (int)n;
}
/* Locate both ordinary boxes and inline atomic boxes in document coordinates. */
static int m19_find_box_y(const ns_box *b,const ns_node *n,double dy,double *out,unsigned depth){
    if(!b||depth>1024)return 0;
    if(b->dom==n){*out=b->y+b->margin.top+dy;return 1;}
    dy-=b->scroll_y;
    for(const ns_box *c=b->first_child;c;c=c->next_sibling)
        if(m19_find_box_y(c,n,dy,out,depth+1))return 1;
    for(guint i=0;b->inline_atomics&&i<b->inline_atomics->len;i++){
        const ns_inline_atomic *a=&g_array_index(b->inline_atomics,ns_inline_atomic,i);
        if(a->box&&m19_find_box_y(a->box,n,dy+b->y+a->owner_offset_y-a->box->y,out,depth+1))return 1;
    }
    return 0;
}
int m19_fragment(m13_doc *d,const char *id){
    if(!d||d!=active||!id)return -1;
    d->fragment_target = NULL;
    if(!*id)return 0;
    const ns_node *named=NULL,*target=NULL;
    for(const ns_node *n=d->dom;n;){
        const char *v=n->kind==NS_NODE_ELEMENT?ns_element_get_attr(n,"id"):NULL;
        if(v&&!strcmp(v,id)){target=n;break;}
        if(!named&&ns_node_is_tag(n,NS_TAG_A)){
            v=ns_element_get_attr(n,"name");
            if(v&&!strcmp(v,id))named=n;
        }
        if(n->first_child){n=n->first_child;continue;}
        while(n!=d->dom&&!n->next_sibling)n=n->parent;
        if(n==d->dom)break;n=n->next_sibling;
    }
    if(!target)target=named;
    if(!target)return !g_ascii_strcasecmp(id,"top")?0:-1;
    int position = m38_fragment_position(d, target);
    if (position >= 0) d->fragment_target = target;
    return position;
}

static int m38_fragment_position(m13_doc *d, const ns_node *target)
{
    double y=0;
    if(!m19_find_box_y(d->root,target,0,&y,0)&&
       !ns_box_inline_rect_for_dom(d->root,target,NULL,&y,NULL,NULL)){
        /* Empty legacy named anchors may have no distinct box; use parent. */
        if(!target->parent||!m19_find_box_y(d->root,target->parent,0,&y,0))return -1;
    }
    return isfinite(y)?clamp_scroll(d,(int)fmax(0,fmin(d->doc_height,y))):-1;
}
void m13_close(m13_doc *d){
    if(!d||d!=active)return;
    if(d->root)ns_box_free(d->root);
    if(d->styles)g_hash_table_destroy(d->styles);
    ns_css_set_hover_node(NULL);
    if(d->hover_compounds)g_ptr_array_free(d->hover_compounds, TRUE);
    if(d->hover_color_selectors)g_ptr_array_free(d->hover_color_selectors, TRUE);
    if(d->dom)ns_node_free(d->dom);
    release_image_sheets(d->layout_sheets);
    ns_css_set_doc_base(NULL);
    ns_css_stylesheet_cache_drop();
    for(unsigned i=0;i<d->cache.count;i++){
        ns_texture_unref(d->cache.entries[i].img.texture);
        g_free(d->cache.entries[i].key);
    }
    clear_scroll_cache(d);
    g_free(d->base);
    free(d->widgets);active=NULL;free(d);
}

/* Browser-only input over the existing DOM, layout hit tests and form collector. */

static void m32_hit_point(m13_doc *d, int scroll, int x, int y, double *px, double *py)
{
    scroll = clamp_scroll(d, scroll);
    ns_box_set_hit_viewport(d->scroll_x, scroll);
    *px = x + d->scroll_x;
    *py = y + scroll;
}

/* Local background changes can be bounded before and after relayout.
 * Other rules still use the reference painter, with pixel comparison
 * during packing so only the resulting damage is uploaded. */
static gboolean
m41_local_background_rule(const ns_css_stylesheet *sheet, ns_css_rule *rule)
{
    if (rule->scopes && rule->scopes->len) return FALSE;
    for (guint i = 0; i < rule->selectors->len; i++) {
        const ns_css_selector *selector = g_ptr_array_index(rule->selectors, i);
        if (selector->compounds->len != 1 || selector->pseudo_element != NS_CSS_PE_NONE)
            return FALSE;
        const ns_css_simple *simple = g_ptr_array_index(selector->compounds, 0);
        if (simple->matches_any || simple->matches_none || simple->has_groups)
            return FALSE;
        for (guint j = 0; j < simple->pseudos->len; j++)
            if (g_array_index(simple->pseudos, ns_css_pseudo_pred, j).of_group)
                return FALSE;
    }
    m41_materialize_rule(sheet, rule);
    if ((rule->vars && g_hash_table_size(rule->vars)) ||
        (rule->pending && rule->pending->len))
        return FALSE;
    for (guint i = 0; rule->decls && i < rule->decls->len; i++)
        if (g_array_index(rule->decls, ns_css_decl, i).prop != NS_CSS_BACKGROUND_COLOR)
            return FALSE;
    return TRUE;
}

static void
m41_union(struct m41_rect *out, struct m41_rect box)
{
    if (box.right <= box.left || box.bottom <= box.top) return;
    if (out->right <= out->left) {
        *out = box;
        return;
    }
    out->left = MIN(out->left, box.left);
    out->top = MIN(out->top, box.top);
    out->right = MAX(out->right, box.right);
    out->bottom = MAX(out->bottom, box.bottom);
}

static gboolean
m41_block_bounds(const m13_doc *d, const ns_box *box, const ns_node *node,
                 int scroll, gboolean atomic, gboolean *found, struct m41_rect *out)
{
    if (box->dom == node) {
        /* Multiple fragments, descendants that can inherit the color and
         * independent coordinate spaces use the ordinary repaint. */
        if (*found || atomic || box->kind != NS_BOX_BLOCK || box->first_child ||
            box->inline_atomics || box->style != g_hash_table_lookup(d->styles, node) ||
            !box->parent || ns_node_is_tag(node, NS_TAG_HTML) ||
            ns_node_is_tag(node, NS_TAG_BODY) || ns_node_is_tag(node, NS_TAG_FIELDSET))
            return FALSE;
        double x = box->x + box->margin.left - d->scroll_x;
        double y = box->y + box->margin.top - scroll;
        double r = x + ns_box_border_width(box);
        double b = y + ns_box_border_height(box);
        if (!isfinite(x) || !isfinite(y) || !isfinite(r) || !isfinite(b))
            return FALSE;
        m41_union(out, (struct m41_rect){
            CLAMP(floor(x) - 1, 0, d->width), CLAMP(floor(y) - 1, 0, d->height),
            CLAMP(ceil(r) + 1, 0, d->width), CLAMP(ceil(b) + 1, 0, d->height)
        });
        *found = TRUE;
    }
    for (const ns_box *child = box->first_child; child; child = child->next_sibling)
        if (!m41_block_bounds(d, child, node, scroll, atomic, found, out))
            return FALSE;
    for (guint i = 0; box->inline_atomics && i < box->inline_atomics->len; i++) {
        const ns_box *child = g_array_index(box->inline_atomics, ns_inline_atomic, i).box;
        if (child && !m41_block_bounds(d, child, node, scroll, TRUE, found, out))
            return FALSE;
    }
    return TRUE;
}

static gboolean
m41_independent_box(const ns_style *s)
{
    if (!s) return TRUE;
    return !is_effect(ns_style_get(s, NS_CSS_BACKGROUND_IMAGE));
}

static gboolean
m41_hover_bounds(const m13_doc *d, int scroll, const ns_node *a, const ns_node *b,
                 struct m41_rect *bounds)
{
    if (!d->hover_local_background || d->nested_scroll || d->risk_count ||
        d->global_effects || d->local_effects || d->container_geometry)
        return FALSE;
    /* Avoid changing group or texture extents during a partial raster. */
    if (d->cache.count) return FALSE;
    GHashTableIter iter;
    gpointer value;
    g_hash_table_iter_init(&iter, d->styles);
    while (g_hash_table_iter_next(&iter, NULL, &value)) {
        const ns_style *s = value;
        if (!m41_independent_box(s) || !m41_independent_box(s->before) ||
            !m41_independent_box(s->after) || !m41_independent_box(s->first_line) ||
            !m41_independent_box(s->first_letter))
            return FALSE;
    }
    unsigned da = 0, db = 0;
    for (const ns_node *n = a; n; n = n->parent) da++;
    for (const ns_node *n = b; n; n = n->parent) db++;
    while (a != b) {
        const ns_node *node;
        if (da >= db && a) {
            node = a;
            a = a->parent;
            da--;
        } else {
            node = b;
            b = b->parent;
            db--;
        }
        if (!m37_hover_relevant(d, node)) continue;
        gboolean found = FALSE;
        if (!m41_block_bounds(d, d->root, node, scroll, FALSE, &found, bounds) || !found)
            return FALSE;
    }
    return TRUE;
}

#define M42_MAX_TARGETS 24

struct m42_targets {
    const ns_node *nodes[M42_MAX_TARGETS];
    unsigned count;
};

static const ns_node *m32_next_node(const m13_doc *, const ns_node *);

static gboolean
m42_collect_color_selectors(const ns_css_stylesheet *sheet, ns_css_rule *rule, GPtrArray *out)
{
    if (sheet->host_scope || (rule->scopes && rule->scopes->len)) return FALSE;
    m41_materialize_rule(sheet, rule);
    if ((rule->vars && g_hash_table_size(rule->vars)) ||
        (rule->pending && rule->pending->len))
        return FALSE;
    for (guint i = 0; rule->decls && i < rule->decls->len; i++) {
        switch (g_array_index(rule->decls, ns_css_decl, i).prop) {
        case NS_CSS_BACKGROUND_COLOR:
        case NS_CSS_BORDER_TOP_COLOR:
        case NS_CSS_BORDER_RIGHT_COLOR:
        case NS_CSS_BORDER_BOTTOM_COLOR:
        case NS_CSS_BORDER_LEFT_COLOR:
        case NS_CSS_OUTLINE_COLOR:
        case NS_CSS_COLOR:
        case NS_CSS_TEXT_DECORATION_COLOR:
            break;
        default:
            return FALSE;
        }
    }
    for (guint i = 0; i < rule->selectors->len; i++) {
        const ns_css_selector *sel = g_ptr_array_index(rule->selectors, i);
        if (sel->pseudo_element != NS_CSS_PE_NONE &&
            sel->pseudo_element != NS_CSS_PE_BEFORE && sel->pseudo_element != NS_CSS_PE_AFTER)
            return FALSE;
        gboolean hover = FALSE;
        for (guint j = 0; j < sel->compounds->len; j++) {
            const ns_css_simple *simple = g_ptr_array_index(sel->compounds, j);
            if (simple->matches_any || simple->matches_none || simple->has_groups) return FALSE;
            for (guint k = 0; k < simple->pseudos->len; k++) {
                const ns_css_pseudo_pred *p = &g_array_index(simple->pseudos, ns_css_pseudo_pred, k);
                if (p->of_group || p->kind == NS_CSS_PC_SCOPE) return FALSE;
                hover |= p->kind == NS_CSS_PC_HOVER;
            }
        }
        if (hover) {
            if (out->len == 32) return FALSE;
            g_ptr_array_add(out, (gpointer)sel);
        }
    }
    return TRUE;
}

/* Consider both states, including selectors whose subject is a sibling
 * or descendant of the box under the pointer. For generated content the
 * subject's subtree includes its ::before and ::after boxes. */
static gboolean
m42_hover_targets(const m13_doc *d, const ns_node *old, const ns_node *target,
                  struct m42_targets *out)
{
    if (!d->hover_color_safe || !d->hover_color_selectors->len) return FALSE;
    for (const ns_node *node = d->dom; node; node = m32_next_node(d, node)) {
        if (node->kind != NS_NODE_ELEMENT) continue;
        for (guint i = 0; i < d->hover_color_selectors->len; i++) {
            ns_css_selector sel = *(const ns_css_selector *)g_ptr_array_index(d->hover_color_selectors, i);
            sel.pseudo_element = NS_CSS_PE_NONE;
            ns_css_set_hover_node(old);
            gboolean before = ns_css_selector_matches(&sel, node);
            ns_css_set_hover_node(target);
            if (before == ns_css_selector_matches(&sel, node)) continue;
            if (out->count == M42_MAX_TARGETS || ns_node_is_tag(node, NS_TAG_HTML) ||
                ns_node_is_tag(node, NS_TAG_BODY))
                return FALSE;
            out->nodes[out->count++] = node;
            break;
        }
    }
    return out->count != 0;
}

static gboolean
m42_settled_bounds(const m13_doc *d)
{
    if (d->nested_scroll || d->container_geometry) return FALSE;
    for (unsigned i = 0; i < d->cache.count; i++)
        if (!d->cache.entries[i].attempted) return FALSE;
    return TRUE;
}

static gboolean
m42_in_targets(const struct m42_targets *targets, const ns_node *node)
{
    for (const ns_node *n = node; n; n = n->parent)
        for (unsigned i = 0; i < targets->count; i++)
            if (targets->nodes[i] == n) return TRUE;
    return FALSE;
}

struct m42_extent {
    double top, bottom;
};

/* A native field is painted by its owning inline run. Include the
 * entire run, including glyph overhang, rise and control chrome. */
static double
m42_inline_pad(const ns_box *b)
{
    double em = ns_css_length_or(b->style ? ns_style_get(b->style, NS_CSS_FONT_SIZE) : NULL, 16);
    double rise = 0, control = 0;
    for (guint i = 0; b->attrs && i < b->attrs->len; i++) {
        const ns_inline_attr *attr = &g_array_index(b->attrs, ns_inline_attr, i);
        if (attr->kind == NS_INLINE_FONT_SIZE)
            em = MAX(em, attr->font_size_px);
        if (attr->kind == NS_INLINE_RISE)
            rise = MAX(rise, fabs(attr->rise_px));
        if (ns_inline_attr_has_control(attr->kind) && attr->control)
            control = MAX(control, attr->control->box_h);
    }
    return 2 * em + rise + control;
}

static gboolean
m42_paint_extent(const ns_box *b, const struct m42_targets *targets, double dy,
                 gboolean enclosed, gboolean unsupported, unsigned depth, struct m42_extent *out)
{
    if (depth > 512) return FALSE;
    double pad = 1;
    unsigned risk = style_risk(b->style, &pad, 0);
    unsupported |= (risk & RISK_GLOBAL) != 0;
    gboolean affected = enclosed || m42_in_targets(targets, b->dom);
    gboolean inline_affected = FALSE;
    for (guint i = 0; b->attrs && i < b->attrs->len; i++) {
        const ns_inline_attr *a = &g_array_index(b->attrs, ns_inline_attr, i);
        if (affected || m42_in_targets(targets, a->dom)) {
            inline_affected = TRUE;
            if (style_risk(a->style, &pad, 0) & RISK_GLOBAL)
                unsupported = TRUE;
        }
    }
    if (affected || inline_affected) {
        if (unsupported) return FALSE;
        if (b->style) {
            double outline = ns_css_length_or(ns_style_get(b->style, NS_CSS_OUTLINE_WIDTH), 0);
            double offset = ns_css_length_or(ns_style_get(b->style, NS_CSS_OUTLINE_OFFSET), 0);
            pad = MAX(pad, 1 + outline + fabs(offset));
        }
        if (b->kind == NS_BOX_INLINE) pad += m42_inline_pad(b);
        double y = b->y + dy + b->margin.top;
        double bottom = y + ns_box_border_height(b);
        if (!isfinite(y - pad) || !isfinite(bottom + pad) || y > bottom)
            return FALSE;
        out->top = MIN(out->top, y - pad);
        out->bottom = MAX(out->bottom, bottom + pad);
    }
    dy -= b->scroll_y;
    for (const ns_box *child = b->first_child; child; child = child->next_sibling)
        if (!m42_paint_extent(child, targets, dy, affected, unsupported, depth + 1, out))
            return FALSE;
    for (guint i = 0; b->inline_atomics && i < b->inline_atomics->len; i++) {
        const ns_inline_atomic *a = &g_array_index(b->inline_atomics, ns_inline_atomic, i);
        if (a->box && !m42_paint_extent(a->box, targets, dy + b->y + a->owner_offset_y - a->box->y,
                                       affected, unsupported, depth + 1, out))
            return FALSE;
    }
    return TRUE;
}

static gboolean
m42_reference_bounds(const m13_doc *d, const struct m42_targets *targets,
                     int scroll, struct m41_rect *bounds)
{
    if (!m42_settled_bounds(d)) return FALSE;
    struct m42_extent ext = {INFINITY, -INFINITY};
    if (!m42_paint_extent(d->root, targets, 0, FALSE, FALSE, 0, &ext) || ext.top > ext.bottom)
        return FALSE;
    /* Filter groups, gradients and fixed backgrounds elsewhere on the
     * page keep the full painter's original width and band boundaries. */
    int top = (int)CLAMP(floor(ext.top - scroll), 0, d->height);
    int bottom = (int)CLAMP(ceil(ext.bottom - scroll), 0, d->height);
    if (top < bottom)
        m41_union(bounds, (struct m41_rect){0, top / BAND_H * BAND_H, d->width,
                  MIN(d->height, ((bottom + BAND_H - 1) / BAND_H) * BAND_H)});
    return TRUE;
}

static const char *
m42_native_field_run(const ns_box *b, const ns_node *node, unsigned depth)
{
    if (depth > 512) return NULL;
    for (guint i = 0; b->attrs && i < b->attrs->len; i++) {
        const ns_inline_attr *a = &g_array_index(b->attrs, ns_inline_attr, i);
        if (a->dom == node && (a->kind == NS_INLINE_INPUT_FIELD ||
                               a->kind == NS_INLINE_INPUT_FIELD_FOCUSED))
            return b->text;
    }
    for (const ns_box *child = b->first_child; child; child = child->next_sibling) {
        const char *text = m42_native_field_run(child, node, depth + 1);
        if (text) return text;
    }
    for (guint i = 0; b->inline_atomics && i < b->inline_atomics->len; i++) {
        const ns_inline_atomic *a = &g_array_index(b->inline_atomics, ns_inline_atomic, i);
        const char *text = a->box ? m42_native_field_run(a->box, node, depth + 1) : NULL;
        if (text) return text;
    }
    return NULL;
}

void m32_edit(m13_doc *, ns_node *, const char *, size_t);

void
m42_focus(m13_doc *d, int scroll, ns_node *node, size_t caret)
{
    if (!d || !d->root) return;
    struct m42_targets targets = {0};
    if (d->focused) targets.nodes[targets.count++] = d->focused;
    if (node && node != d->focused) targets.nodes[targets.count++] = node;
    struct m41_rect bounds = {0};
    char *before[2] = {0};
    gboolean local = targets.count && m42_reference_bounds(d, &targets, scroll, &bounds);
    for (unsigned i = 0; local && i < targets.count; i++) {
        const ns_node *field = targets.nodes[i];
        const char *text = ns_node_is_tag(field, NS_TAG_INPUT)
            ? m42_native_field_run(d->root, field, 0) : NULL;
        if (!text) local = FALSE;
        else before[i] = g_strdup(text);
    }

    d->hover_damage = (struct m41_rect){0};
    m32_edit(d, node, NULL, caret);
    /* Focusing can scroll a long value within the input. Require the
     * painted run's text to stay stable before reusing other bands. */
    for (unsigned i = 0; local && d->root && i < targets.count; i++)
        local = g_strcmp0(before[i], m42_native_field_run(d->root, targets.nodes[i], 0)) == 0;
    if (local && d->root && m42_reference_bounds(d, &targets, scroll, &bounds))
        d->hover_damage = bounds;
    for (unsigned i = 0; i < targets.count; i++) g_free(before[i]);
}

int m37_hover(m13_doc *d, int scroll, int x, int y)
{
    if (!d || d != active || !d->root || !m37_has_hover(d)) return 0;
    const ns_node *target = NULL;
    if (x >= 0 && y >= 0 && x < d->width && y < d->height) {
        double px, py;
        m32_hit_point(d, scroll, x, y, &px, &py);
        target = ns_box_hit_dom(d->root, px, py);
    }
    if (target == d->hovered) return 0;
    const ns_node *old = d->hovered;
    d->hovered = target;
    ns_css_set_hover_node(target);
    if (!m37_hover_changed(d, old, target)) return 0;
    d->hover_damage = (struct m41_rect){0};
    struct m41_rect bounds = {0};
    gboolean local = m41_hover_bounds(d, scroll, old, target, &bounds);
    struct m42_targets targets = {0};
    gboolean bounded = !local && m42_hover_targets(d, old, target, &targets) &&
                       m42_reference_bounds(d, &targets, scroll, &bounds);
    GHashTable *offsets = NULL;
    if (d->nested_scroll) {
        offsets = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
        m37_nested_offsets(d, d->root, offsets, FALSE);
    }
    int changed = m37_relayout(d, TRUE);
    if (offsets) {
        if (changed && g_hash_table_size(offsets))
            m37_nested_offsets(d, d->root, offsets, TRUE);
        g_hash_table_destroy(offsets);
    }
    if (changed) {
        d->reset_view = TRUE;
        if ((local && m41_hover_bounds(d, scroll, old, target, &bounds)) ||
            (bounded && m42_reference_bounds(d, &targets, scroll, &bounds)))
            d->hover_damage = bounds;
    }
    return changed;
}

static gboolean m32_nested_box(const ns_box *box)
{
    return box && box->parent && !ns_node_is_tag(box->dom, NS_TAG_HTML) &&
           !ns_node_is_tag(box->dom, NS_TAG_BODY);
}

static gboolean m32_set_block_scroll(m13_doc *d, ns_box *box, double x, double y)
{
    double old_x = box->scroll_x, old_y = box->scroll_y;
    box->scroll_x = CLAMP(x, 0, box->scroll_max_x);
    box->scroll_y = CLAMP(y, 0, box->scroll_max_y);
    if (old_x == box->scroll_x && old_y == box->scroll_y) return FALSE;
    ns_box_scroll_snap_from(box, old_x, old_y);
    clear_scroll_cache(d);
    d->reset_view = TRUE;
    return TRUE;
}

int m32_scroll_block(m13_doc *d, int scroll, int x, int y, int dx, int dy)
{
    if (!d || !d->nested_scroll || x < 0 || y < 0) return 0;
    double px, py;
    m32_hit_point(d, scroll, x, y, &px, &py);
    ns_box *box = ns_box_hit_scrollable(d->root, px, py);
    if (!m32_nested_box(box)) return 0;
    return m32_set_block_scroll(d, box, box->scroll_x + dx,
                               box->scroll_y + dy);
}

/* Match the nested scrollbar geometry in paint_tree. */
static double m32_track_click(double point, double track, double port,
                               double max, double current)
{
    double thumb = CLAMP(track * port / (port + max), MIN(16.0, track), track);
    double travel = track - thumb;
    if (travel <= 0.0) return current;
    double start = travel * current / max;
    if (point >= start && point <= start + thumb) return current;
    return (point - thumb / 2.0) * max / travel;
}

int m32_block_bar(m13_doc *d, int scroll, int x, int y)
{
    if (!d || !d->nested_scroll) return 0;
    double px, py, lx, ly;
    m32_hit_point(d, scroll, x, y, &px, &py);
    ns_box *box = ns_box_hit_scrollbar(d->root, px, py, &lx, &ly);
    if (!m32_nested_box(box)) return 0;
    const char *width = box->style ? ns_style_keyword(box->style, NS_CSS_SCROLLBAR_WIDTH) : NULL;
    if (width && !strcmp(width, "none")) return 0;
    double size = width && !strcmp(width, "thin") ? 5.0 : 8.0;
    double w = box->content_width + box->padding.left + box->padding.right;
    double h = box->content_height + box->padding.top + box->padding.bottom;
    lx -= box->x + box->margin.left + box->border.left + 1.0;
    ly -= box->y + box->margin.top + box->border.top + 1.0;
    if (box->scroll_max_y > 0 && h > 16 && ly >= 0 && ly < h - 2 &&
        lx >= w - size - 2 && lx < w - 2) {
        double target = m32_track_click(ly, h - 2, h, box->scroll_max_y, box->scroll_y);
        return 1 + m32_set_block_scroll(d, box, box->scroll_x, target);
    }
    double track = w - 2 - (box->scroll_max_y > 0 ? size : 0);
    if (box->scroll_max_x > 0 && w > 16 && lx >= 0 && lx < track &&
        ly >= h - size - 2 && ly < h - 2) {
        double target = m32_track_click(lx, track, w, box->scroll_max_x, box->scroll_x);
        return 1 + m32_set_block_scroll(d, box, target, box->scroll_y);
    }
    return 0;
}

static gboolean m32_editable(const ns_node *node)
{
    return ns_node_is_text_input(node) && !ns_element_effectively_disabled(node) &&
           !ns_element_get_attr(node, "readonly");
}

static const ns_node *m32_next_node(const m13_doc *d, const ns_node *node)
{
    if (node->first_child) return node->first_child;
    while (node != d->dom && !node->next_sibling) node = node->parent;
    return node == d->dom ? NULL : node->next_sibling;
}

static const ns_node *m32_hit_control(m13_doc *d, int scroll, int x, int y)
{
    double px, py;
    m32_hit_point(d, scroll, x, y, &px, &py);
    for (const ns_node *n = ns_box_hit_dom(d->root, px, py); n; n = n->parent)
        if (ns_node_is_tag(n, NS_TAG_INPUT) || ns_node_is_tag(n, NS_TAG_TEXTAREA) ||
            ns_node_is_tag(n, NS_TAG_BUTTON) || ns_node_is_tag(n, NS_TAG_LABEL)) {
            if (!ns_node_is_tag(n, NS_TAG_LABEL)) return n;
            const char *id = ns_element_get_attr(n, "for");
            if (id && *id) return ns_node_find_by_id(d->dom, id);
            for (const ns_node *c = n->first_child; c; c = c->next_sibling)
                if (m32_editable(c)) return c;
        }
    return NULL;
}

const ns_node *m32_control(m13_doc *d, int scroll, int x, int y)
{
    return d ? m32_hit_control(d, scroll, x, y) : NULL;
}

int m32_control_kind(const ns_node *node)
{
    if (!node || ns_element_effectively_disabled(node)) return 0;
    if (ns_node_is_tag(node,NS_TAG_SELECT)) return 4;
    if (m32_editable(node)) return 1;
    if (ns_form_is_submit_trigger(node)) return 2;
    const char *type = ns_element_get_attr(node, "type");
    if (type && !g_ascii_strcasecmp(type, "checkbox")) return 3;
    if (type && !g_ascii_strcasecmp(type, "radio")) return 5;
    return 0;
}

const char *m32_value(const ns_node *node)
{
    return node ? ns_node_editable_value(node) : NULL;
}

void m32_edit(m13_doc *d, ns_node *node, const char *value, size_t caret)
{
    if (!d || !d->root) return;
    d->focused = node;
    d->caret = caret;
    if (node && value) ns_node_set_editable_value(node, value);
    m30_relayout_images(d);
    d->reset_view = TRUE;
}

const ns_node *m32_tab(m13_doc *d, const ns_node *node, int reverse)
{
    if (!d) return NULL;
    const ns_node *prior = NULL, *first = NULL;
    gboolean after = !node;
    for (const ns_node *n = d->dom; n; n = m32_next_node(d, n)) {
        if (n == node) {
            if (reverse && prior) return prior;
            after = TRUE;
            continue;
        }
        if (!m32_control_kind(n) || (!ns_box_find(d->root,n) &&
            !ns_box_inline_rect_for_dom(d->root,n,NULL,NULL,NULL,NULL)))
            continue;
        if (!first) first = n;
        if (!reverse && after) return n;
        prior = n;
    }
    return reverse ? prior : first;
}

void m32_check(m13_doc *d, ns_node *node)
{
    if (!d || m32_control_kind(node) != 3) return;
    ns_element_set_attr(node, "data-nd-checked", ns_input_is_checked(node) ? "0" : "1");
    m32_edit(d, NULL, NULL, 0);
}

/* The offline form collector uses UTF-8 in the already UTF-8 document. */
static void m32_encode_field(GString *out, const char *text)
{
    for (const unsigned char *p = (const unsigned char *)text; p && *p; ++p) {
        unsigned char c = *p;
        if (g_ascii_isalnum(c) || c == '*' || c == '-' || c == '.' || c == '_')
            g_string_append_c(out, c);
        else if (c == ' ')
            g_string_append_c(out, '+');
        else {
            static const char hex[] = "0123456789ABCDEF";
            char escaped[] = { '%', hex[c >> 4], hex[c & 15] };
            g_string_append_len(out, escaped, sizeof escaped);
        }
    }
}

void ns_form_urlencoded_append_pair(GString *out, gboolean *first,
                                    const char *name, const char *value)
{
    if (!*first) g_string_append_c(out, '&');
    *first = FALSE;
    m32_encode_field(out, name);
    g_string_append_c(out, '=');
    m32_encode_field(out, value);
}

typedef void (*m32_form_callback)(void *, int, const char *, const char *, size_t);

int m32_submit(m13_doc *d, const ns_node *node, m32_form_callback save, void *ctx)
{
    if (!d || !node || !save) return 0;
    const ns_node *form = ns_form_owner(node, d->dom);
    if (!form) return 0;
    const ns_node *submitter = ns_form_is_submit_trigger(node) ? node : NULL;
    if (!submitter) {
        for (const ns_node *n = d->dom; n; n = m32_next_node(d,n)) {
            if (ns_form_is_submit_trigger(n) && ns_form_owner(n,d->dom) == form) {
                if (ns_element_effectively_disabled(n)) return 0;
                submitter = n;
                break;
            }
        }
    }
    if (!ns_element_get_attr(form, "novalidate") &&
        !(submitter && ns_element_get_attr(submitter, "formnovalidate")) &&
        ns_form_first_invalid(form, d->dom, d->dom))
        return -1;

    const char *method = submitter ? ns_element_get_attr(submitter, "formmethod") : NULL;
    if (!method) method = ns_element_get_attr(form, "method");
    gboolean post = method && !g_ascii_strcasecmp(method, "post");
    const char *enctype = submitter ? ns_element_get_attr(submitter, "formenctype") : NULL;
    if (!enctype) enctype = ns_element_get_attr(form, "enctype");
    if (post && enctype && g_ascii_strcasecmp(enctype, "application/x-www-form-urlencoded"))
        return -2;
    const char *action = submitter ? ns_element_get_attr(submitter, "formaction") : NULL;
    if (!action) action = ns_element_get_attr(form, "action");
    GString *query = g_string_new(NULL);
    gboolean first = TRUE;
    ns_form_collect_inputs(form, d->dom, d->dom, query, &first, submitter);
    gboolean fits = query->len <= 65536;
    if (fits) save(ctx, post, action ? action : "", query->str, query->len);
    g_string_free(query, TRUE);
    return fits ? 1 : -2;
}

/* Coordinates use the same glyph positions and padding as the painter.
 * Remember document space so scrolling via cached strips retains hit geometry. */
void lode_place_widget(gfx_t *cr,const ns_node *node,double x,double y,double w,double h) {
    m13_doc *d=active;
    if (!d || !node || !(w>0 && h>0 && w<32768 && h<32768)) return;
    gfx_user_to_device(cr,&x,&y);
    if (!(fabs(x)<1e8 && fabs(y)<1e8)) return;
    unsigned i=0;
    for(;i<d->widget_count;i++) if(d->widgets[i].owner==node)break;
    if (i==d->widget_count) {
        if(i>=2048) return;
        if(i==d->widget_cap){
            unsigned cap=i?i*2:16;
            struct widget_area *next=realloc(d->widgets,sizeof *next * cap);
            if(!next)return;
            d->widgets=next;
            d->widget_cap=cap;
        }
        d->widget_count++;
    }
    d->widgets[i]=(struct widget_area){node,(int)floor(x)+d->scroll_x,
        (int)floor(y)+d->widget_scroll,
        (int)ceil(w),(int)ceil(h)};
}

/* Presentation stays in Rust. Return scalar geometry, never a layout pointer. */
int lode_control_rect(m13_doc *d,const ns_node *n,int scroll,int *out) {
    if(!d || d!=active || !n || !out) return 0;
    for(unsigned i=0;i<d->widget_count;i++) {
        const struct widget_area *a=&d->widgets[i];
        if(a->owner!=n)continue;
        out[0]=a->x-d->scroll_x; out[1]=a->y-scroll;
        out[2]=a->w;out[3]=a->h;
        return 1;
    }
    double x,y,w,h;
    if(!ns_box_inline_rect_for_dom(d->root,n,&x,&y,&w,&h) || w<=0 || h<=0) {
        const ns_box *b=ns_box_find(d->root,n);
        if(!b)return 0;
        x=b->x+b->margin.left;
        y=b->y+b->margin.top;
        w=b->content_width+b->padding.left+b->padding.right+b->border.left+b->border.right;
        h=b->content_height+b->padding.top+b->padding.bottom+b->border.top+b->border.bottom;
    }

    if(!(w>0 && h>0 && w<=32767 && h<=32767 &&
         fabs(x)<1e8 && fabs(y)<1e8)) return 0;
    out[0]=(int)floor(x)-d->scroll_x;
    out[1]=(int)floor(y)-scroll;
    out[2]=(int)ceil(w);
    out[3]=(int)ceil(h);
    return 1;
}

const char *lode_attr(const ns_node *n,const char *key) {
    return ns_element_get_attr(n,key);
}

const char *lode_label(const ns_node *n) {
    const char *s=ns_element_get_attr(n,"value");
    if(!s && n->first_child)s=n->first_child->text;
    return s?s:"Submit";
}

int lode_checked(const ns_node *n) {return ns_input_is_checked(n);}

const ns_node *lode_next(m13_doc *d,const ns_node *n) {
    if(!d || d!=active) return NULL;
    for(n=n?m32_next_node(d,n):d->dom;n;n=m32_next_node(d,n)){
        if(ns_node_is_tag(n,NS_TAG_INPUT)||ns_node_is_tag(n,NS_TAG_BUTTON)||ns_node_is_tag(n,NS_TAG_SELECT)||
           ns_node_is_tag(n,NS_TAG_TEXTAREA)) {
            const char *type=ns_element_get_attr(n,"type");
            if(!type || g_ascii_strcasecmp(type,"hidden"))return n;
        }
    }
    return NULL;
}

/* Borrow option nodes only while this DOM is live. The host owns their labels. */
typedef void (*lode_option_fn)(void *,const ns_node *,const char *,int);
void lode_options(const ns_node *select,lode_option_fn pass,void *ctx) {
    if (!select || !pass || !ns_node_is_tag(select,NS_TAG_SELECT)) return;
    const ns_node *current=ns_select_chosen_option(select);
    GPtrArray *items=g_ptr_array_new();
    ns_select_collect_options(select,items);
    for(unsigned i=0;i<items->len;i++){
        const ns_node *n=g_ptr_array_index(items,i);
        if(!n || ns_element_effectively_disabled(n)) continue;
        char *name=ns_option_label_dup(n);
        pass(ctx,n,name?name:"",current==n);
        g_free(name);
    }
    g_ptr_array_free(items,TRUE);
}

void lode_choose(m13_doc *d,ns_node *select,const ns_node *option) {
    if(!d || d!=active || !option || !ns_node_is_tag(select,NS_TAG_SELECT)) return;
    ns_select_set_selected_option(select,option);
    m32_edit(d,NULL,NULL,0);
}

/* Radio group identity is form owner and nonempty name. */
void lode_radio(m13_doc *d,ns_node *node) {
    if(!d || d!=active || m32_control_kind(node)!=5) return;
    const char *name=ns_element_get_attr(node,"name");
    if (name && *name) {
        const ns_node *owner=ns_form_owner(node,d->dom);
        for(ns_node *other=d->dom;other;other=(ns_node*)m32_next_node(d,other)) {
            if(other==node || !ns_node_is_tag(other,NS_TAG_INPUT))continue;
            const char *type=ns_element_get_attr(other,"type");
            const char *key=ns_element_get_attr(other,"name");
            if(type && !g_ascii_strcasecmp(type,"radio") && key && !strcmp(name,key) &&
               ns_form_owner(other,d->dom)==owner)
                ns_element_set_attr(other,"data-nd-checked","0");
        }
    }
    ns_element_set_attr(node,"data-nd-checked","1");
    m32_edit(d,NULL,NULL,0);
}
