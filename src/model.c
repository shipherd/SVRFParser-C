#include "internal.h"
#include <assert.h>

typedef union { void *ptr; long double number; size_t size; uint64_t bits; } ArenaAlignment;
struct Page { Page *next; size_t used, cap; ArenaAlignment alignment; unsigned char data[]; };
#define NODE(id, ...) static const char *const fields_##id[] = {__VA_ARGS__};
#include "nodes.inc"
#undef NODE
#define NODE(id, ...) #id,
const char *const kind_names[] = {
#include "nodes.inc"
};
#undef NODE
#define NODE(id, ...) fields_##id,
const char *const *const field_names[] = {
#include "nodes.inc"
};
#undef NODE
#define NODE(id, ...) sizeof(fields_##id)/sizeof(*fields_##id),
const size_t field_counts[] = {
#include "nodes.inc"
};
#undef NODE

void *alloc_mem(Doc *d, size_t size) {
    const size_t align = _Alignof(ArenaAlignment);
    size_t cap;
    Page *page = d->pages;
    if (size > SIZE_MAX - align) longjmp(d->failure, SVRF_NO_MEMORY);
    size = ((size ? size : 1) + align - 1) / align * align;
    if (!page || size > page->cap - page->used) {
        cap = size > 32768 ? size : 32768;
        if (cap > SIZE_MAX - sizeof(*page)) longjmp(d->failure, SVRF_NO_MEMORY);
        page = malloc(sizeof(*page) + cap);
        if (!page) longjmp(d->failure, SVRF_NO_MEMORY);
        page->next = d->pages;
        page->used = 0;
        page->cap = cap;
        d->pages = page;
    }
    page->used += size;
    return page->data + (page->used - size);
}
void *alloc_array(Doc *d, size_t n, size_t elem) {
    if (n > SIZE_MAX / elem) longjmp(d->failure, SVRF_NO_MEMORY);
    return alloc_mem(d, n * elem);
}
size_t doubled(Doc *d, size_t cap, size_t elem) {
    if (cap > SIZE_MAX / elem / 2) longjmp(d->failure, SVRF_NO_MEMORY);
    return cap ? cap * 2 : 8;
}
Mark arena_mark(Doc *d) { Mark m = {d->pages, d->pages ? d->pages->used : 0}; return m; }
void arena_reset(Doc *d, Mark m) {
    while (d->pages != m.page) {
        Page *p = d->pages;
        d->pages = p->next;
        free(p);
    }
    if (d->pages) d->pages->used = m.used;
}
Temp *temp_new(Doc *d) {
    Temp *t = calloc(1, sizeof(*t));
    if (!t) longjmp(d->failure, SVRF_NO_MEMORY);
    t->next = d->temps;
    return d->temps = t;
}
void temp_resize(Doc *d, Temp *t, size_t bytes) {
    void *newdata = realloc(t->data, bytes);
    if (!newdata) longjmp(d->failure, SVRF_NO_MEMORY);
    t->data = newdata;
}
void temp_drop(Doc *d, Temp *t) {
    Temp **slot = &d->temps;
    while (*slot != t) slot = &(*slot)->next;
    *slot = t->next;
    free(t->data);
    free(t);
}
Str lit(const char *s) { Str r = {s, strlen(s)}; return r; }
Str sub(Str s, size_t a, size_t b) { assert(a <= b && b <= s.size); s.data += a; s.size = b-a; return s; }
int equal(Str a, Str b) { return a.size == b.size && (!a.size || !memcmp(a.data,b.data,a.size)); }
int equals(Str a, const char *b) { return equal(a,lit(b)); }
Str upper(Doc *d, Str s) {
    size_t i;
    for (i=0;i<s.size;i++) if (s.data[i]>='a' && s.data[i]<='z') break;
    if (i<s.size) {
        char *v = alloc_mem(d,s.size);
        memcpy(v,s.data,s.size);
        for (;i<s.size;i++) if (v[i]>='a' && v[i]<='z') v[i]=(char)(v[i]-'a'+'A');
        s.data=v;
    }
    return s;
}
Str join(Doc *d, Str a, Str b) {
    Str s;
    char *p;
    if (!a.size) return b;
    if (!b.size) return a;
    if (a.size > SIZE_MAX-b.size) longjmp(d->failure,SVRF_NO_MEMORY);
    s.size=a.size+b.size;
    s.data=p=alloc_mem(d,s.size);
    memcpy(p,a.data,a.size);
    memcpy(p+a.size,b.data,b.size);
    return s;
}
static V *atom(Doc *d, svrf_type type, Str s,int quoted) {
    Atom *v=alloc_mem(d,sizeof(*v)); v->v.type=type; v->s=s; v->quoted=quoted; return &v->v;
}
V *strv(Doc *d, Str s) { return atom(d,SVRF_STRING,s,0); }
V *quotedv(Doc *d, Str s) { return atom(d,SVRF_STRING,s,1); }
V *numv(Doc *d, Str s) { return atom(d,SVRF_NUMBER,s,0); }
static V bools[]={ {SVRF_BOOL}, {SVRF_BOOL} };
V *boolv(int value) { return &bools[!!value]; }
V *list(Doc *d) {
    List *v=alloc_mem(d,sizeof(*v)); memset(v,0,sizeof(*v)); v->v.type=SVRF_ARRAY; return &v->v;
}
void add(Doc *d, V *array, V *item) {
    List *v=(List *)array;
    assert(array && array->type==SVRF_ARRAY);
    if (v->n==v->cap) {
        size_t cap=v->cap ? doubled(d,v->cap,sizeof(V *)) : 2;
        V **items=alloc_array(d,cap,sizeof(*items));
        if (v->n) memcpy(items,v->items,v->n*sizeof(*items));
        v->items=items; v->cap=cap;
    }
    v->items[v->n++]=item;
}
V *node(Doc *d, Kind kind, Span span) {
    size_t size=sizeof(Node)+field_counts[kind]*sizeof(V *);
    Node *v=alloc_mem(d,size);
    memset(v,0,size); v->v.type=SVRF_NODE; v->kind=kind; v->span=span; return &v->v;
}
static size_t index_of(Kind k,const char *key) {
    size_t i;
    for (i=0;i<field_counts[k];i++) if (!strcmp(key,field_names[k][i])) break;
    return i;
}
void field(V *n,const char *key,V *val) {
    Node *v=(Node *)n;
    size_t i=index_of(v->kind,key);
    assert(i<field_counts[v->kind]); v->fields[i]=val;
}
V *get(V *n,const char *key) { return (V *)svrf_field(n,key); }
V *array_field(Doc *d,V *n,const char *key) { V *a=list(d); field(n,key,a); return a; }
int is_node(const V *v,Kind k) { return svrf_typeof(v)==SVRF_NODE && ((const Node *)v)->kind==k; }
void diagnostic(Doc *d,const char *code,Str msg,svrf_severity level,Span span) {
    svrf_diagnostic *out;
    if (d->nd==d->dc) {
        size_t cap=doubled(d,d->dc,sizeof(*out));
        out=realloc(d->diag,cap*sizeof(*out));
        if (!out) longjmp(d->failure,SVRF_NO_MEMORY);
        d->diag=out; d->dc=cap;
    }
    out=&d->diag[d->nd++];
    memset(out,0,sizeof(*out)); out->occurrences=1;
    out->code=code; out->message=msg; out->severity=level; out->span=span;
    out->origin=svrf_locate(d,span);
}
void svrf_free(Doc *d) {
    Mark m={NULL,0};
    if (!d) return;
    while (d->temps) temp_drop(d,d->temps);
    arena_reset(d,m); free(d->diag); if (d->src!=d->input) free(d->input); free(d->src); free(d);
}
const V *svrf_root(const Doc *d) { return d ? d->root : NULL; }
int svrf_valid(const Doc *d) { return d && d->validating && d->valid; }
svrf_policy_counts svrf_policy(const Doc *d) { svrf_policy_counts zero={0}; return d ? d->policy : zero; }
const V *svrf_resolved_symbols(const Doc *d) { return d ? d->resolved : NULL; }
Str svrf_input(const Doc *d) { return d && d->input ? (Str){d->input,d->input_size} : lit(""); }
size_t svrf_diagnostic_count(const Doc *d) { return d ? d->nd : 0; }
const svrf_diagnostic *svrf_diagnostic_at(const Doc *d,size_t i) { return d && i<d->nd ? d->diag+i : NULL; }
svrf_type svrf_typeof(const V *v) { return v ? v->type : SVRF_NULL; }
const char *svrf_node_kind(const V *v) { return svrf_typeof(v)==SVRF_NODE ? kind_names[((const Node *)v)->kind] : NULL; }
Span svrf_node_span(const V *v) { Span zero={0}; return svrf_typeof(v)==SVRF_NODE ? ((const Node *)v)->span : zero; }
size_t svrf_count(const V *v) {
    if (svrf_typeof(v)==SVRF_ARRAY) return ((const List *)v)->n;
    return svrf_typeof(v)==SVRF_NODE ? field_counts[((const Node *)v)->kind] : 0;
}
const char *svrf_field_name(const V *v,size_t i) {
    return svrf_typeof(v)==SVRF_NODE && i<svrf_count(v) ? field_names[((const Node *)v)->kind][i] : NULL;
}
const V *svrf_at(const V *v,size_t i) {
    if (i>=svrf_count(v)) return NULL;
    return v->type==SVRF_ARRAY ? ((const List *)v)->items[i] : ((const Node *)v)->fields[i];
}
const V *svrf_field(const V *v,const char *key) {
    return svrf_typeof(v)==SVRF_NODE && key ? svrf_at(v,index_of(((const Node *)v)->kind,key)) : NULL;
}
Str svrf_text(const V *v) {
    return svrf_typeof(v)==SVRF_STRING || svrf_typeof(v)==SVRF_NUMBER ? ((const Atom *)v)->s : lit("");
}
int svrf_boolean(const V *v) { return v==bools+1; }
Str svrf_source(const Doc *d,Span span) {
    if (!d || !d->src || span.end.byte>d->size || span.begin.byte>span.end.byte) return lit("");
    { Str s={d->src+span.begin.byte,span.end.byte-span.begin.byte}; return s; }
}
