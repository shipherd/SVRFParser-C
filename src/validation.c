#include "internal.h"

typedef enum { R_GENERIC, R_LAYER, R_SCALAR, R_LITERAL, R_PROPERTY, R_DIRECTIVE } Role;
typedef enum { S_LAYER, S_VAR, S_MACRO, S_GROUP, S_RULE, S_PP, S_PARAM, S_ENABLE } SymbolKind;
typedef struct Guard { struct Guard *parent; V *key; int yes; } Guard;
typedef struct Scope { struct Scope *parent; V *owner; } Scope;
typedef struct Vertex Vertex;
typedef struct Def { struct Def *next; V *node; Scope *scope; Guard *guard; SymbolKind kind; Vertex *vertex; } Def;
typedef struct Name { struct Name *next; Str id; Def *defs; uint64_t hash; } Name;
typedef struct { V *n; Scope *scope; Guard *guard; Role role,tag; } Task;
typedef struct Edge { struct Edge *next,*out,*in; Vertex *from,*to; V *call; Guard *guard,*definition; } Edge;
struct Vertex { Vertex *next; Edge *out,*in; size_t component; int seen; };
typedef struct {
    Doc *d; Name **table; size_t slots,used; Task *queue; size_t n,cap;
    Edge *edges; Vertex *vertices;
} Check;
typedef struct {
    const char *name; size_t args,cs,ms; int content; Role roles[3],single,variadic;
} Contract;
static const Contract contracts[]={
#include "contracts.inc"
};
static const struct { const char *name; size_t min; unsigned mask; } directive_counts[]={
#include "directive_counts.inc"
};
#define FN(v,k) get(v,k)
#define TXT(v,k) svrf_text(get(v,k))
#define ITEM(v,i) ((V *)svrf_at(v,i))

static void note(Check *c,V *n,const char *code,Str msg,int error) {
    diagnostic(c->d,code,msg,error || c->d->options.strict ? SVRF_ERROR : SVRF_WARNING,svrf_node_span(n));
}
static void error(Check *c,V *n,const char *code,const char *message) { note(c,n,code,lit(message),1); }
static void annotated(Check *c,V *v,Scope *s,Guard *g,Role r,Role tag) {
    if (!v || (v->type!=SVRF_ARRAY && v->type!=SVRF_NODE)) return;
    if (c->n==c->cap) {
        size_t cap=doubled(c->d,c->cap,sizeof(Task));
        Task *q=alloc_array(c->d,cap,sizeof(*q));
        if (c->n) memcpy(q,c->queue,c->n*sizeof(*q));
        c->queue=q; c->cap=cap;
    }
    c->queue[c->n++]=(Task){v,s,g,r,tag};
}
static void queue(Check *c,V *v,Scope *s,Guard *g,Role r) { annotated(c,v,s,g,r,r); }
static void children(Check *c,Task t) {
    size_t i;
    for (i=svrf_count(t.n);i;i--) annotated(c,ITEM(t.n,i-1),t.scope,t.guard,t.role,t.tag);
}
static Name *symbol(Check *c,Str id,int create) {
    uint64_t hash=UINT64_C(14695981039346656037);
    size_t i,b; Name *e;
    id=upper(c->d,id);
    for (i=0;i<id.size;i++) { hash^=(unsigned char)id.data[i]; hash*=UINT64_C(1099511628211); }
    if (!c->slots || (create && c->used>=c->slots)) {
        size_t slots=c->slots ? doubled(c->d,c->slots,sizeof(Name *)) : 128;
        Name **table=alloc_array(c->d,slots,sizeof(*table)); memset(table,0,slots*sizeof(*table));
        for (i=0;i<c->slots;i++) for (e=c->table[i];e;) {
            Name *next=e->next; b=(size_t)e->hash&(slots-1); e->next=table[b]; table[b]=e; e=next;
        }
        c->slots=slots; c->table=table;
    }
    b=(size_t)hash&(c->slots-1);
    for (e=c->table[b];e;e=e->next) if (e->hash==hash && equal(e->id,id)) return e;
    if (!create) return NULL;
    e=alloc_mem(c->d,sizeof(*e)); e->hash=hash; e->id=id; e->defs=NULL; e->next=c->table[b]; c->table[b]=e; c->used++; return e;
}
static int compatible(const Guard *a,const Guard *b) {
    const Guard *j;
    for (;a;a=a->parent) for (j=b;j;j=j->parent) if (j->key==a->key && j->yes!=a->yes) return 0;
    return 1;
}
static int visible(Scope *outer,Scope *inner) {
    for (;outer;outer=outer->parent) if (inner && inner->owner==outer->owner) return 1;
    return !inner;
}
static Guard *guard(Check *c,Guard *parent,V *v,int yes) {
    Guard *g=alloc_mem(c->d,sizeof(*g)); *g=(Guard){parent,v,yes}; return g;
}
static Scope *scope(Check *c,Scope *parent,V *v) {
    Scope *s=alloc_mem(c->d,sizeof(*s)); *s=(Scope){parent,v}; return s;
}
static void define(Check *c,Str id,V *n,Scope *s,Guard *g,SymbolKind kind) {
    Name *e; Def *d;
    if (!id.size) return;
    e=symbol(c,id,1);
    if (!s && kind!=S_PARAM && !is_node(n,N_DfmSpec)) {
        static const char *const codes[]={"semantic.duplicate_layer","semantic.duplicate_variable","semantic.duplicate_macro",
            "semantic.duplicate_group","semantic.duplicate_rule","semantic.duplicate_preprocessor"};
        for (d=e->defs;d;d=d->next) if (d->kind==kind && !d->scope) {
            if (kind==S_ENABLE && compatible(g,d->guard)) {
                error(c,n,"semantic.preprocessor.duplicate_using","#USING KEYWORD FMACRO may only appear once"); break;
            }
            if (kind<S_PARAM && ((!g && !d->guard)||(kind==S_PP && compatible(g,d->guard)))) {
                note(c,n,codes[kind],join(c->d,lit("Duplicate definition for "),id),1); break;
            }
        }
    }
    d=alloc_mem(c->d,sizeof(*d)); *d=(Def){e->defs,n,s,g,kind,NULL}; e->defs=d;
    if (kind==S_MACRO) {
        Vertex *v=alloc_mem(c->d,sizeof(*v)); *v=(Vertex){c->vertices,NULL,NULL,0,0}; c->vertices=d->vertex=v;
    }
}
static void undefine(Check *c,Str id,Scope *s,Guard *path) {
    Name *e=symbol(c,id,0);
    Def **link;
    if (!e) return;
    for (link=&e->defs;*link;) {
        Def *d=*link; Guard *g,*old=d->guard;
        if (d->kind!=S_PP || d->scope!=s || !compatible(old,path)) { link=&d->next; continue; }
        *link=d->next;
        for (g=path;g;g=g->parent) {
            Guard *b; Def *keep;
            for (b=old;b && b->key!=g->key;b=b->parent) {}
            if (b) continue;
            keep=alloc_mem(c->d,sizeof(*keep)); *keep=*d; keep->guard=guard(c,old,g->key,!g->yes);
            keep->next=*link; *link=keep; link=&keep->next;
            old=guard(c,old,g->key,g->yes);
        }
    }
}
static void scoped(Check *c,V *body,Task t,int collect) {
    V *n=t.n; Scope *s=scope(c,t.scope,n); size_t i; V *params;
    Role r=is_node(n,N_PropertyBlock) ? R_PROPERTY : R_LAYER;
    if (collect) {
        params=get(n,is_node(n,N_PropertyBlock) ? "properties" : "params");
        for (i=0;i<svrf_count(params);i++) define(c,svrf_text(svrf_at(params,i)),n,s,t.guard,S_PARAM);
        if (is_node(n,N_PropertyBlock)) {
            const char *names[]={"B","D","G","NEG","POS","S"};
            for (i=0;i<sizeof(names)/sizeof(*names);i++) define(c,lit(names[i]),n,s,t.guard,S_PARAM);
        }
    }
    queue(c,body,s,t.guard,r);
}
static void branch(Check *c,Task t) {
    queue(c,get(t.n,"else_body"),t.scope,guard(c,t.guard,t.n,0),t.role);
    queue(c,get(t.n,"then_body"),t.scope,guard(c,t.guard,t.n,1),t.role);
}
static int is_if(V *n) { return is_node(n,N_IfDef)||is_node(n,N_IfDefExp); }
static int head(V *v,const char *s) { return equals(svrf_text(svrf_at(FN(v,"keywords"),0)),s); }
static int contains(Str s,const char *needle) {
    size_t i,n=strlen(needle);
    for (i=0;i+n<=s.size;i++) if (!memcmp(s.data+i,needle,n)) return 1;
    return 0;
}
static void collect(Check *c,V *root) {
    queue(c,root,NULL,NULL,R_GENERIC);
    while (c->n) {
        Task t=c->queue[--c->n]; V *v=t.n; SymbolKind k;
        if (v->type==SVRF_ARRAY) { children(c,t); continue; }
        if (is_if(v)) { branch(c,t); continue; }
        if (is_node(v,N_Program)||is_node(v,N_EncryptedBlock)||is_node(v,N_TvfScript)||is_node(v,N_IfExpr)) { children(c,t); continue; }
        if (is_node(v,N_PropertyBlock)) { scoped(c,get(v,"body"),t,1); continue; }
        if (is_node(v,N_Directive) && head(v,"#UNDEFINE")) {
            undefine(c,svrf_text(ITEM(get(v,"arguments"),0)),t.scope,t.guard); continue;
        }
        if (is_node(v,N_Directive) && head(v,"#USING") && equals(svrf_text(svrf_at(get(v,"keywords"),1)),"KEYWORD") &&
            svrf_count(get(v,"arguments"))==1 && equals(svrf_text(svrf_at(get(v,"arguments"),0)),"FMACRO")) {
            define(c,lit("#USING FMACRO"),v,NULL,t.guard,S_ENABLE); continue;
        }
        if (is_node(v,N_LayerAssignment)||is_node(v,N_LayerDef)||is_node(v,N_DfmSpec)) k=S_LAYER;
        else if (is_node(v,N_VariableDef)) k=S_VAR;
        else if (is_node(v,N_DMacro)) k=S_MACRO;
        else if (is_node(v,N_RuleCheckBlock)) k=S_RULE;
        else if (is_node(v,N_Group)) k=S_GROUP;
        else if (is_node(v,N_Define)) k=S_PP;
        else continue;
        define(c,TXT(v,"name"),v,t.scope,t.guard,k);
        if (k==S_MACRO || k==S_RULE) scoped(c,get(v,"body"),t,1);
    }
}
static int skip(Str name,int expression) {
    static const char *const names[]={
#include "skip_names.inc"
    };
    static const char *const prefixes[]={"ANGLE","LENGTH","OPPOSITE"};
    size_t i,lo=0,hi=sizeof(names)/sizeof(*names);
    if (!name.size || name.data[0]=='$') return 1;
    for (i=0;i<name.size;i++) if (strchr("*?[]\\/:",name.data[i])) return 1;
    if (!expression) return 0;
    for (i=0;i<3;i++) {
        size_t n=strlen(prefixes[i]),j;
        if (name.size<=n || memcmp(name.data,prefixes[i],n)) continue;
        for (j=n;j<name.size && digit_((unsigned char)name.data[j]);j++) {}
        if (j==name.size) return 1;
    }
    while (lo<hi) {
        size_t mid=lo+(hi-lo)/2,n=strlen(names[mid]);
        int cmp=memcmp(name.data,names[mid],name.size<n ? name.size : n);
        if (cmp==0) cmp=name.size<n ? -1 : name.size!=n;
        if (cmp==0) return 1;
        if (cmp<0) hi=mid; else lo=mid+1;
    }
    return 0;
}
#define BIT(k) (1u<<(k))
#define REFS (BIT(S_LAYER)|BIT(S_VAR)|BIT(S_PARAM)|BIT(S_GROUP))
/* Return whether reachable definitions cover every remaining choice. Key a
   choice by the conditional occurrence, not just by its macro's spelling. */
static Guard *undecided(Guard *a,Guard *g) {
    for (;a;a=a->parent) {
        Guard *b;
        for (b=g;b && b->key!=a->key;b=b->parent) {}
        if (!b) break;
    }
    return a;
}
static int covers(Check *c,Name *e,Scope *s,Guard *g,unsigned kinds) {
    typedef struct Proof { struct Proof *next; V *key; unsigned sides; } Proof;
    Def *d; Proof **table;
    size_t count=0,cap=8; int found=0; Mark scratch;
    for (d=e ? e->defs : NULL;d;d=d->next) {
        if (!(kinds&BIT(d->kind)) || !visible(s,d->scope) || !compatible(g,d->guard)) continue;
        if (!undecided(d->guard,g)) return 1;
        count++;
    }
    if (count<2) return 0;
    scratch=arena_mark(c->d);
    while (cap<count) cap=doubled(c->d,cap,sizeof(*table));
    table=alloc_array(c->d,cap,sizeof(*table)); memset(table,0,cap*sizeof(*table));
    /* Each conditional occurrence has a unique parent path in the syntax
       tree. Cover both sides of it and its parent is covered in turn. */
    for (d=e->defs;d && !found;d=d->next) {
        Guard *a;
        if (!(kinds&BIT(d->kind)) || !visible(s,d->scope) || !compatible(g,d->guard)) continue;
        for (a=undecided(d->guard,g);a;a=undecided(a->parent,g)) {
            size_t bucket=((uintptr_t)a->key>>4)&(cap-1); unsigned side=1u<<a->yes; Proof *p;
            for (p=table[bucket];p && p->key!=a->key;p=p->next) {}
            if (!p) { p=alloc_mem(c->d,sizeof(*p)); *p=(Proof){table[bucket],a->key,0}; table[bucket]=p; }
            if (p->sides&side) break;
            p->sides|=side; if (p->sides!=3) break;
        }
        found=a==NULL;
    }
    arena_reset(c->d,scratch); return found;
}
static void reference(Check *c,Task t,Str name,unsigned kinds,const char *cod) {
    Name *e; Def *d;
    int reachable=0,visible_def=0,local=0,future=0,ready=0,macro_body=0;
    Scope *s;
    const char *code=cod,*prefix="Unknown reference ";
    if (t.role==R_LITERAL || !name.size) return;
    e=symbol(c,name,0);
    for (s=t.scope;s;s=s->parent) if (is_node(s->owner,N_DMacro)) macro_body=1;
    for (d=e ? e->defs : NULL;d;d=d->next) if (kinds&BIT(d->kind)) {
        if (!visible(t.scope,d->scope) || (d->scope && !compatible(t.guard,d->guard))) { local=1; continue; }
        visible_def=1;
        if (compatible(t.guard,d->guard)) {
            reachable=1;
            if (!macro_body && d->kind==S_VAR && !is_node(d->node,N_LocalSvrf) &&
                svrf_node_span(d->node).end.byte>svrf_node_span(t.n).begin.byte) future=1;
            else ready=1;
        }
    }
    if (ready && covers(c,e,t.scope,t.guard,kinds)) return;
    if (!visible_def && !local && kinds!=BIT(S_VAR) && skip(upper(c->d,name),kinds==REFS) && !is_node(t.n,N_StringLiteral)) return;
    if (reachable && !covers(c,e,t.scope,t.guard,kinds)) { code="semantic.reference.conditional"; prefix="Conditionally defined reference "; }
    else if (!reachable && visible_def) { code="semantic.reference.unavailable_branch"; prefix="Reference defined in the other branch "; }
    else if (future) { code="semantic.variable.before_definition"; prefix="Variable used before its declaration: "; }
    else if (local) code="semantic.reference.local_scope_only";
    else if ((t.role==R_SCALAR||t.role==R_DIRECTIVE) && kinds==REFS) code="semantic.reference.scalar_undefined";
    note(c,t.n,code,join(c->d,lit(prefix),name),future && !ready);
    c->d->diag[c->d->nd-1].symbol=name;
    c->d->diag[c->d->nd-1].reference_context=t.role==R_SCALAR||t.role==R_DIRECTIVE ? "scalar" :
        t.role==R_PROPERTY ? "property_expression" : t.role==R_LAYER ? "layer" : "generic";
}
static void macro_call(Check *c,Task t,int device) {
    Str id=TXT(t.n,device ? "cmacro" : "name"); Name *e=symbol(c,id,0); Def *d;
    size_t count=svrf_count(get(t.n,device ? "cmacro_args" : "arguments")),min=SIZE_MAX,first=SIZE_MAX;
    int mismatch=0,match=0,declared=0;
    for (d=e ? e->defs : NULL;d;d=d->next) if (d->kind==S_MACRO) { declared=1; break; }
    for (d=e ? e->defs : NULL;d;d=d->next) if (d->kind==S_MACRO && compatible(d->guard,t.guard)) {
        Scope *owner=t.scope;
        size_t len=svrf_count(get(d->node,"params")); if (first==SIZE_MAX) first=len;
        if (len<min) min=len;
        if (len!=first) mismatch=1;
        if (len==count) match=1;
        while (owner && !is_node(owner->owner,N_DMacro)) owner=owner->parent;
        if (owner) {
            Name *src=symbol(c,TXT(owner->owner,"name"),0); Def *srcdef;
            for (srcdef=src ? src->defs : NULL;srcdef;srcdef=srcdef->next) if (srcdef->vertex && srcdef->node==owner->owner) {
                Vertex *a=srcdef->vertex,*b=d->vertex; Edge *edge=alloc_mem(c->d,sizeof(*edge));
                *edge=(Edge){c->edges,a->out,b->in,a,b,t.n,t.guard,d->guard}; c->edges=a->out=b->in=edge; break;
            }
        }
    }
    if (!declared) error(c,t.n,device ? "semantic.device.undefined_cmacro" : "semantic.macro.undefined","Undefined macro");
    else {
        reference(c,t,id,BIT(S_MACRO),"semantic.macro.undefined");
        if (min!=SIZE_MAX && !match && (!device||count<min)) error(c,t.n,"semantic.macro.argument_count","Incorrect macro argument count");
        else if (!device && mismatch && match) note(c,t.n,"semantic.macro.conditional_argument_count",lit("Argument count does not fit all reachable definitions"),0);
    }
    if (!device && equals(TXT(t.n,"kind"),"FMACRO") && !covers(c,symbol(c,lit("#USING FMACRO"),0),NULL,t.guard,BIT(S_ENABLE)))
        note(c,t.n,"semantic.macro.fmacro_not_enabled",lit("FMACRO requires #USING KEYWORD FMACRO"),0);
}
/* Search only branch-compatible paths. Keep the path on an explicit stack
   so a large acyclic macro chain cannot exhaust the C call stack. */
static void cycles(Check *c) {
    typedef struct { Vertex *node; Edge *next,*via; } Visit;
    Edge *first,*e; Vertex *v,**order; unsigned char *guarded;
    size_t count=0,done=0,components=0,n;
    Visit *path;
    if (!c->edges) return;
    for (v=c->vertices;v;v=v->next) count++;
    order=alloc_array(c->d,count,sizeof(*order));
    path=alloc_array(c->d,count+1,sizeof(*path)); guarded=alloc_array(c->d,count+1,1); memset(guarded,0,count+1);
    /* Restrict guarded path searches to strongly connected components. A
       million paths through an acyclic diamond graph need no searches. */
    for (v=c->vertices;v;v=v->next) if (!v->seen) {
        v->seen=1; path[0]=(Visit){v,v->out,NULL}; n=1;
        while (n) {
            Visit *top=path+n-1;
            if (!(e=top->next)) { order[done++]=top->node; n--; continue; }
            top->next=e->out;
            if (!e->to->seen) { e->to->seen=1; path[n++]=(Visit){e->to,e->to->out,NULL}; }
        }
    }
    while (done) {
        v=order[--done]; if (v->component) continue; v->component=++components;
        path[0]=(Visit){v,v->in,NULL}; n=1;
        while (n) {
            Visit *top=path+n-1;
            if (!(e=top->next)) { n--; continue; }
            top->next=e->in;
            if (!e->from->component) { e->from->component=components; path[n++]=(Visit){e->from,e->from->in,NULL}; }
        }
    }
    for (e=c->edges;e;e=e->next)
        if (e->from->component==e->to->component && (e->guard||e->definition)) guarded[e->from->component]=1;
    for (first=c->edges;first;first=first->next) {
        if (first->from->component!=first->to->component) continue;
        if (!guarded[first->from->component]) { error(c,first->call,"semantic.macro.recursive","Recursive macro expansion"); continue; }
        n=1; path[0]=(Visit){first->to,first->to->out,first};
        while (n) {
            size_t i;
            Visit *top=path+n-1;
            if (top->node==first->from) { error(c,first->call,"semantic.macro.recursive","Recursive macro expansion"); break; }
            e=top->next;
            if (!e) { n--; continue; }
            top->next=e->out;
            if (e->to->component!=first->from->component) continue;
            for (i=0;i<n;i++) {
                Edge *via=path[i].via;
                if (path[i].node==e->to || !compatible(via->guard,e->guard)||!compatible(via->guard,e->definition)||
                    !compatible(via->definition,e->guard)||!compatible(via->definition,e->definition)) break;
            }
            if (i==n) path[n++]=(Visit){e->to,e->to->out,e};
        }
    }
}
static int produces(V *listval) {
    size_t i;
    for (i=0;i<svrf_count(listval);i++) {
        V *v=ITEM(listval,i); Kind k=((Node *)v)->kind;
        if ((k>=N_BinaryOp && k<=N_DRCOp && k!=N_Constraint)||k==N_MacroCall) return 1;
        if ((is_if(v)||k==N_IfExpr) && (produces(get(v,"then_body"))||produces(get(v,"else_body")))) return 1;
        if (k==N_EncryptedBlock && (equals(TXT(v,"parse_status"),"opaque") || produces(get(v,"body")))) return 1;
        if (k==N_IfExpr) {
            V *branches=get(v,"elseifs"); size_t j;
            for (j=0;j<svrf_count(branches);j++) if (produces(ITEM(ITEM(branches,j),1))) return 1;
        }
    }
    return 0;
}
static int numeric(Doc *d,const V *v,double *value) {
    char buffer[96],*p,*end;
    Str s=is_node(v,N_NumberLiteral) ? svrf_text(svrf_field(v,"value")) : svrf_text(v);
    if (!s.size) return 0;
    p=s.size<sizeof(buffer) ? buffer : alloc_mem(d,s.size+1);
    memcpy(p,s.data,s.size); p[s.size]=0;
    *value=strtod(p,&end);
    return end==p+s.size;
}
static int is_integer(double x) { return x>=(double)UINT64_MAX || (x>=0 && x==(double)(uint64_t)x); }
static unsigned primitives(Check *c,V *stream,unsigned mask) {
    size_t i;
    for (i=0;i<svrf_count(stream);i++) {
        V *v=ITEM(stream,i),*args=get(v,"arguments"); size_t n=svrf_count(args),min=0;
        if (is_if(v)) { mask=primitives(c,get(v,"then_body"),mask)|primitives(c,get(v,"else_body"),mask); continue; }
        if (!is_node(v,N_DfmClause)) continue;
        if (head(v,"RECTFILL")||head(v,"ARRAYFILL")) min=4;
        else if (head(v,"POLYFILL")) min=6;
        else if (head(v,"STRETCHFILL")) min=7;
        else if (head(v,"STRIPE")) min=1;
        if (!min) continue;
        mask=((mask<<1)&6u)|(mask&4u);
        if (n<min||(head(v,"POLYFILL") && n%2)||(head(v,"STRETCHFILL") && n!=7))
            error(c,v,"semantic.dfm.shape_arguments","Invalid number of shape arguments");
        if (head(v,"RECTFILL") && n>4 && !equals(TXT(ITEM(args,4),"name"),"DISCRETEWIDTH"))
            error(c,ITEM(args,4),"semantic.dfm.shape_arguments","Unexpected argument after RECTFILL coordinates");
        if (head(v,"ARRAYFILL") && n>=4 && !((n==10||n==11) && equals(TXT(ITEM(args,4),"name"),"ASTEP") &&
            equals(TXT(ITEM(args,n-4),"name"),"NCOL") && equals(TXT(ITEM(args,n-2),"name"),"NROW")))
            error(c,v,"semantic.dfm.shape_arguments","Expected ASTEP, NCOL and NROW");
    }
    return mask;
}
static void opcheck(Check *c,Task t) {
    V *v=t.n,*args=get(v,"operands"),*cs=get(v,"constraints"),*ms=get(v,"modifiers");
    Str op=TXT(v,"op"); size_t i,n=svrf_count(args);
    const Contract *ct=NULL;
    Str contract=op.size>7 && equals(sub(op,0,7),"DFM DV ") ? lit("DFM DV") : op;
    for (i=0;i<sizeof(contracts)/sizeof(*contracts);i++) if (equals(contract,contracts[i].name)) { ct=contracts+i; break; }
    if (ct) {
        if (ct->content && !n && !svrf_count(cs) && !svrf_count(ms)) error(c,v,"semantic.drc.with_empty","Operation requires an operand, constraint, or modifier");
        if (equals(op,"WITH TEXT") && !n) error(c,v,"semantic.drc.with_text.missing_filter","WITH TEXT requires a filter");
        if (n<ct->args) error(c,v,"semantic.drc.missing_operand","Operation is missing an operand");
        if (svrf_count(cs)<ct->cs) error(c,v,"semantic.drc.missing_constraint","Operation requires a constraint");
        if (svrf_count(ms)<ct->ms) error(c,v,equals(op,"DEVICE LAYER") ? "semantic.device_layer.missing_modifier" : "semantic.drc.missing_modifier","Operation requires a modifier");
    }
    if (equals(op,"MAGNIFY")||equals(op,"EXPAND TEXT")||equals(op,"DEANGLE")||equals(op,"SNAP")) {
        int magnify=equals(op,"MAGNIFY")||equals(op,"EXPAND TEXT");
        size_t last=magnify ? (svrf_count(ms) ? 1u : 0u) : n;
        for (i=magnify ? 0 : 1;i<last;i++) {
            V *arg=magnify ? ITEM(ITEM(ms,0),1) : ITEM(args,i); double x;
            if (is_node(arg,N_NumberLiteral) && numeric(c->d,arg,&x) && (x<=0 || (equals(op,"SNAP")&&!is_integer(x))))
                error(c,arg,"semantic.drc.geometry_value","Invalid scale or grid value");
        }
    }
    if (equals(op,"DFM DV ANALYZE")) {
        for (i=0;i<svrf_count(ms);i++) {
            V *m=ITEM(ms,i);
            if (equals(svrf_text(ITEM(m,0)),"RDB") && TXT(ITEM(m,1),"value").size) break;
        }
        if (i==svrf_count(ms)) error(c,v,"semantic.drc.missing_modifier","DFM DV ANALYZE requires RDB and a filename");
    }
    if (equals(op,"DFM PROPERTY")||(op.size>13 && equals(sub(op,0,13),"DFM PROPERTY "))) {
        size_t base=c->n;
        t.scope=scope(c,t.scope,v);
        queue(c,ms,t.scope,t.guard,R_GENERIC); queue(c,cs,t.scope,t.guard,R_GENERIC);
        while (c->n>base) {
            Task scan=c->queue[--c->n]; V *m=scan.n;
            if (is_node(m,N_BinaryOp) && equals(TXT(m,"op"),"=") && is_node(get(m,"left"),N_LayerRef))
                define(c,TXT(get(m,"left"),"name"),m,t.scope,t.guard,S_PARAM);
            if (is_node(m,N_FuncCall) && contains(TXT(m,"name"),"PROPERTY") && !contains(TXT(m,"name"),"PROPERTY_REF")) {
                V *source=ITEM(get(m,"args"),0);
                if (is_node(source,N_LayerRef)) define(c,TXT(source,"name"),m,t.scope,t.guard,S_PARAM);
            }
            children(c,scan);
        }
    } else if (equals(op,"DFM TEXT")) {
        t.scope=scope(c,t.scope,v);
        for (i=1;i<n;i++) {
            if (equals(TXT(ITEM(args,i-1),"name"),"NUMBER") && is_node(ITEM(args,i),N_LayerRef))
                define(c,TXT(ITEM(args,i),"name"),v,t.scope,t.guard,S_PARAM);
        }
    }
    for (i=svrf_count(ms);i;i--) {
        V *m=ITEM(ms,i-1);
        if (svrf_typeof(m)==SVRF_ARRAY && svrf_count(m)==2 && svrf_typeof(ITEM(m,0))==SVRF_STRING) {
            Str key=svrf_text(ITEM(m,0)); Role role=t.role;
            if (equals(key,"RDB")) role=R_LITERAL;
            if (equals(key,"BY")||equals(key,"WINDOW")||equals(key,"LENGTH")||equals(key,"WIDTH")||equals(key,"SCALE")||equals(key,"STEP")||
                (key.size>3 && equals(sub(key,key.size-3,key.size)," BY"))) role=R_SCALAR;
            if (equals(key,"BY") && equals(TXT(ITEM(m,1),"name"),"NET")) role=R_LITERAL;
            queue(c,ITEM(m,1),t.scope,t.guard,role);
        }
        else queue(c,m,t.scope,t.guard,t.role);
    }
    queue(c,cs,t.scope,t.guard,R_SCALAR);
    for (i=n;i;i--) {
        Role role=R_LAYER;
        if (ct) {
            Role specific=i<=3 ? ct->roles[i-1] : R_GENERIC;
            if (ct->single && n==1) role=ct->single; else if (specific) role=specific; else if (ct->variadic) role=ct->variadic;
        }
        queue(c,ITEM(args,i-1),t.scope,t.guard,role);
    }
}
typedef struct { Check *c; Task t; } Variables;
static int known_variable(void *ctx,Str id) {
    Variables *vars=ctx;
    return covers(vars->c,symbol(vars->c,id,0),vars->t.scope,vars->t.guard,BIT(S_VAR));
}
static void directive_check(Check *c,Task t) {
    V *v=t.n;
    V *keys=get(v,"keywords"),*args=get(v,"arguments"); size_t i,n=svrf_count(args);
    size_t before=c->d->nd;
    Str name=lit("");
    for (i=0;i<svrf_count(keys);i++) { if (i) name=join(c->d,name,lit(" ")); name=join(c->d,name,svrf_text(ITEM(keys,i))); }
    for (i=0;i<sizeof(directive_counts)/sizeof(*directive_counts);i++) if (equals(name,directive_counts[i].name)) {
        if (n<directive_counts[i].min) error(c,v,"semantic.directive.missing_argument","Missing directive arguments");
        else if (directive_counts[i].mask && (n>=sizeof(unsigned)*8 || !(directive_counts[i].mask&(1u<<n))))
            error(c,v,"semantic.directive.argument_shape","Invalid directive argument count");
        break;
    }
    if (head(v,"LVS")||head(v,"PEX")||head(v,"DRC")||head(v,"ERC")||equals(name,"RESOLUTION")) {
        Variables vars={c,t}; directive_values(c->d,v,name,known_variable,&vars);
    }
    if (equals(name,"LVS COMPARE CASE")) {
        const char *ordered[]={"NAMES","TYPES","SUBTYPES","VALUES"}; size_t k=0;
        for (i=0;i<n;i++) {
            while (k<4 && !equals(svrf_text(ITEM(args,i)),ordered[k])) k++;
            if (k==4) { error(c,v,"semantic.directive.invalid_value","Expected ordered LVS COMPARE CASE fields"); break; }
            k++;
        }
    }
    if (equals(name,"POLYGON")) {
        double x1,y1,x2,y2;
        if (n<5 || !(n%2)) error(c,v,"semantic.directive.polygon_coordinates","POLYGON requires coordinate pairs followed by a layer");
        else if (n==5 && svrf_typeof(ITEM(args,0))==SVRF_NUMBER && svrf_typeof(ITEM(args,1))==SVRF_NUMBER &&
            svrf_typeof(ITEM(args,2))==SVRF_NUMBER && svrf_typeof(ITEM(args,3))==SVRF_NUMBER &&
            numeric(c->d,ITEM(args,0),&x1) && numeric(c->d,ITEM(args,1),&y1) && numeric(c->d,ITEM(args,2),&x2) &&
            numeric(c->d,ITEM(args,3),&y2) && (x1>=x2||y1>=y2))
            error(c,v,"semantic.directive.polygon_rectangle","Expected lower-left then upper-right coordinates");
    } else if (equals(name,"SNAP OFFGRID")) {
        Str value=svrf_text(ITEM(args,0));
        if (n!=1 || (!equals(value,"YES")&&!equals(value,"NO"))) error(c,v,"semantic.directive.invalid_value","SNAP OFFGRID expects YES or NO");
    } else if (equals(name,"LAYER RESOLUTION")) {
        size_t start=n;
        while (start) {
            double num; const V *arg=ITEM(args,start-1);
            if (numeric(c->d,arg,&num) ? (num>0 && is_integer(num)) : covers(c,symbol(c,svrf_text(arg),0),t.scope,t.guard,BIT(S_VAR))) start--;
            else break;
        }
        for (i=0;i<start && svrf_typeof(ITEM(args,i))==SVRF_STRING;i++) {}
        if (!start || start==n || n-start>2 || i!=start) error(c,v,"semantic.directive.argument_shape","Expected layer names and one or two positive grid integers");
        else for (i=0;i<start;i++) reference(c,t,svrf_text(ITEM(args,i)),BIT(S_LAYER)|BIT(S_PARAM)|BIT(S_GROUP),"semantic.layer_resolution.unknown_layer");
    } else if (head(v,"#PRAGMA")) {
        if ((!equals(name,"#PRAGMA ENV")&&!equals(name,"#PRAGMA DEFENV")) || n!=2 || !svrf_text(ITEM(args,0)).size ||
            contains(svrf_text(ITEM(args,1)),"$")) error(c,v,"semantic.preprocessor.pragma_arguments","Invalid pragma default");
    } else if (head(v,"#USING")) {
        Str value=svrf_text(ITEM(args,0));
        if (!((equals(name,"#USING ENV")&&n==3&&equals(value,"LAYOUT")&&equals(svrf_text(ITEM(args,1)),"PLACE")&&equals(svrf_text(ITEM(args,2)),"CELL")) ||
            (equals(name,"#USING KEYWORD")&&n==1&&equals(value,"FMACRO")) ||
            (equals(name,"#USING REGEXP")&&n==1&&equals(value,"GROUP"))))
            error(c,v,"semantic.preprocessor.using_arguments","Invalid #USING option");
    }
    if (c->d->nd==before) manual_validate(c->d,v);
}
static void check_node(Check *c,Task t) {
    V *v=t.n,*args;
    size_t i;
    if (t.role==R_GENERIC||t.tag==R_LITERAL) t.role=t.tag;
    if (v->type==SVRF_ARRAY) { children(c,t); return; }
    switch (((Node *)v)->kind) {
    case N_EncryptedBlock: if (equals(TXT(v,"parse_status"),"opaque")) record_opaque(c->d,v);
        children(c,t); break;
    case N_TvfScript:
        if (!equals(TXT(v,"parse_status"),"literal")) error(c,v,"semantic.tvf.incomplete","Cannot validate unevaluated TVF commands");
        children(c,t); break;
    case N_Program: case N_PercLoad: case N_BracketExpr: children(c,t); break;
    case N_ErrorNode: note(c,v,"semantic.error_node",TXT(v,"message"),1); break;
    case N_IfDef: case N_IfDefExp:
        if (!TXT(v,"name").size) error(c,v,"semantic.ifdef.missing_name","Missing preprocessor symbol name");
        branch(c,t); break;
    case N_Define:
        if (!TXT(v,"name").size) error(c,v,"semantic.define.missing_name","Missing #DEFINE name");
        queue(c,get(v,"value"),t.scope,t.guard,R_GENERIC);
        break;
    case N_Include: if (!TXT(v,"path").size) error(c,v,"semantic.include.empty_path","INCLUDE path is empty"); break;
    case N_RuleCheckBlock:
        if (!svrf_count(get(v,"body"))) note(c,v,"semantic.rule.empty_body",lit("Rule check has an empty body"),0);
        else if (!produces(get(v,"body"))) error(c,v,"semantic.rule.missing_output","Rule check has no result-producing operation");
        scoped(c,get(v,"body"),t,0); queue(c,get(v,"comments"),t.scope,t.guard,R_GENERIC); break;
    case N_DMacro:
        args=get(v,"params");
        for (i=0;i<svrf_count(args);i++) {
            size_t j;
            for (j=0;j<i;j++) if (equal(svrf_text(ITEM(args,j)),svrf_text(ITEM(args,i)))) break;
            if (j<i) { error(c,v,"semantic.macro.duplicate_parameter","DMACRO parameter names must be distinct"); break; }
        }
        scoped(c,get(v,"body"),t,0); break;
    case N_PropertyBlock: scoped(c,get(v,"body"),t,0); break;
    case N_Group: if (!svrf_count(get(v,"members"))) error(c,v,"semantic.group.empty","Group has no members"); break;
    case N_LayerAssignment:
        if (!get(v,"expression")) error(c,v,"semantic.assignment.empty_expression","Assignment has no expression");
        queue(c,get(v,"expression"),t.scope,t.guard,t.role==R_PROPERTY ? R_PROPERTY : R_LAYER); break;
    case N_VariableDef:
        args=get(v,"values");
        for (i=svrf_count(args);i;i--) if (!is_node(svrf_at(args,i-1),N_StringLiteral)) queue(c,ITEM(args,i-1),t.scope,t.guard,R_SCALAR);
        break;
    case N_MacroCall: macro_call(c,t,0); break;
    case N_IfExpr:
        queue(c,get(v,"else_body"),t.scope,t.guard,t.role);
        args=get(v,"elseifs");
        for (i=svrf_count(args);i;i--) {
            queue(c,ITEM(ITEM(args,i-1),1),t.scope,t.guard,t.role); queue(c,ITEM(ITEM(args,i-1),0),t.scope,t.guard,R_SCALAR);
        }
        queue(c,get(v,"then_body"),t.scope,t.guard,t.role); queue(c,get(v,"condition"),t.scope,t.guard,R_SCALAR); break;
    case N_Directive:
        directive_check(c,t); args=get(v,"arguments");
        queue(c,get(v,"property_block"),t.scope,t.guard,R_PROPERTY);
        for (i=svrf_count(args);i;i--) {
            if (i==2 && head(v,"LVS") && (equals(svrf_text(ITEM(get(v,"keywords"),1)),"FILTER") ||
                equals(svrf_text(ITEM(get(v,"keywords"),1)),"REDUCE"))) continue;
            queue(c,ITEM(args,i-1),t.scope,t.guard,R_DIRECTIVE);
        }
        break;
    case N_Connect:
        args=get(v,"layers");
        if (!svrf_boolean(get(v,"soft")) && svrf_count(args)>32) error(c,v,"semantic.connect.too_many_layers","CONNECT permits at most 32 layers");
        if (!svrf_count(args)) error(c,v,"semantic.connect.too_few_layers","Not enough CONNECT layers");
        if (svrf_boolean(get(v,"soft"))) {
            if (svrf_count(args)<2) error(c,v,"semantic.connect.too_few_layers","SCONNECT needs an upper and a lower layer");
            if (get(v,"via_layer") && svrf_count(args)>33) error(c,v,"semantic.connect.too_many_lower_layers","SCONNECT BY permits at most 32 lower layers");
            if (get(v,"via_layer") && svrf_boolean(get(v,"abut_also"))) error(c,v,"semantic.connect.invalid_abut","SCONNECT ABUT ALSO cannot be combined with BY");
            if (!get(v,"via_layer") && svrf_count(args)>2) error(c,v,"semantic.connect.invalid_layer_count","SCONNECT without BY accepts two layers");
        }
        for (i=0;i<svrf_count(args);i++) reference(c,t,svrf_text(ITEM(args,i)),BIT(S_LAYER)|BIT(S_GROUP)|BIT(S_PARAM),"semantic.connect.unknown_layer");
        if (get(v,"via_layer")) reference(c,t,TXT(v,"via_layer"),BIT(S_LAYER)|BIT(S_GROUP)|BIT(S_PARAM),"semantic.connect.unknown_via");
        break;
    case N_Attach:
        if (!TXT(v,"layer").size) error(c,v,"semantic.attach.missing_layer","ATTACH requires a layer");
        if (!TXT(v,"net").size) error(c,v,"semantic.attach.missing_net","ATTACH requires a net");
        break;
    case N_TraceProperty:
        if (!TXT(v,"device").size) error(c,v,"semantic.trace_property.missing_device","TRACE PROPERTY requires a device");
        if (!svrf_count(get(v,"args"))) error(c,v,"semantic.trace_property.missing_args","TRACE PROPERTY requires arguments");
        queue(c,get(v,"args"),t.scope,t.guard,R_GENERIC); break;
    case N_Device:
        if (equals(TXT(v,"device_name"),"LAYER") && !TXT(v,"seed_layer").size && !svrf_count(get(v,"aux_layers")) &&
            !svrf_count(get(v,"pins")) && !get(v,"cmacro")) { error(c,v,"semantic.device_layer.missing_modifier","DEVICE LAYER requires a layer or modifier"); break; }
        if (!TXT(v,"seed_layer").size) error(c,v,"semantic.device.missing_seed","DEVICE is missing a seed layer");
        else reference(c,t,TXT(v,"seed_layer"),BIT(S_LAYER)|BIT(S_PARAM)|BIT(S_GROUP),"semantic.device.unknown_seed_layer");
        args=get(v,"aux_layers");
        for (i=0;i<svrf_count(args);i++) {
            Str id=svrf_text(ITEM(args,i)); size_t j; V *call=get(v,"cmacro_args");
            for (j=0;j<svrf_count(call);j++) if (equal(id,svrf_text(ITEM(call,j)))) break;
            if (j==svrf_count(call) && id.size && id.data[0]!='[') reference(c,t,id,BIT(S_LAYER)|BIT(S_PARAM)|BIT(S_GROUP),"semantic.device.unknown_aux_layer");
        }
        if (get(v,"text_model_layer")) reference(c,t,TXT(v,"text_model_layer"),BIT(S_LAYER)|BIT(S_PARAM)|BIT(S_GROUP),"semantic.device.unknown_text_layer");
        args=get(v,"text_property_layers");
        for (i=0;i<svrf_count(args);i++) reference(c,t,svrf_text(ITEM(args,i)),BIT(S_LAYER)|BIT(S_PARAM)|BIT(S_GROUP),"semantic.device.unknown_text_layer");
        args=ITEM(get(v,"signature"),1);
        for (i=0;i<svrf_count(args);i++) reference(c,t,svrf_text(ITEM(args,i)),BIT(S_LAYER)|BIT(S_PARAM)|BIT(S_GROUP),"semantic.device.unknown_signature_layer");
        if (!svrf_count(get(v,"pins")) && !get(v,"cmacro")) note(c,v,"semantic.device.no_pins",lit("DEVICE has no parsed pins"),0);
        if (get(v,"cmacro")) macro_call(c,t,1);
        break;
    case N_LayerMap: {
        double x;
        if ((numeric(c->d,get(v,"internal_num"),&x) && x>1048575) ||
            (numeric(c->d,get(v,"target_texttype"),&x) && x>65535))
            error(c,v,"semantic.layer_map.target_range","Mapped layer or texttype exceeds its allowed range");
        break;
    }
    case N_LocalSvrf: {
        Check sub={0}; V *body=get(v,"body"); size_t b;
        sub.d=c->d; collect(&sub,body);
        args=get(v,"outputs");
        for (i=0;i<svrf_count(args);i++) {
            Name *e=symbol(&sub,svrf_text(ITEM(args,i)),0); Def *d;
            for (d=e ? e->defs : NULL;d && (d->scope || d->kind!=S_LAYER);d=d->next) {}
            if (!d) error(c,v,"semantic.dfm.local_output","Local SVRF output is not defined by the body");
        }
        for (b=0;b<c->slots;b++) {
            Name *e;
            for (e=c->table[b];e;e=e->next) {
                Def *d;
                for (d=e->defs;d;d=d->next) if (d->kind==S_VAR && visible(t.scope,d->scope) && compatible(t.guard,d->guard) &&
                    (is_node(d->node,N_LocalSvrf)||svrf_node_span(d->node).end.byte<=svrf_node_span(v).begin.byte)) {
                    if (covers(&sub,symbol(&sub,e->id,0),NULL,t.guard,BIT(S_VAR)))
                        error(c,v,"semantic.dfm.local_variable","Conflicting local SVRF variable declarations");
                    define(&sub,e->id,d->node,NULL,d->guard,S_VAR);
                }
            }
        }
        args=get(v,"variables");
        for (i=0;i<svrf_count(args);i++) {
            Str id=svrf_text(ITEM(ITEM(args,i),0));
            if (covers(&sub,symbol(&sub,id,0),NULL,t.guard,BIT(S_VAR)))
                error(c,v,"semantic.dfm.local_variable","Conflicting local SVRF variable declarations");
            else define(&sub,id,v,NULL,NULL,S_VAR);
        }
        args=get(v,"inputs");
        for (i=0;i<svrf_count(args);i++) define(&sub,svrf_text(ITEM(ITEM(args,i),0)),v,NULL,NULL,S_PARAM);
        queue(&sub,body,NULL,t.guard,R_GENERIC);
        while (sub.n) check_node(&sub,sub.queue[--sub.n]);
        cycles(&sub); break;
    }
    case N_DfmSpec:
        if (equals(TXT(v,"kind"),"FILL")&&equals(TXT(v,"variant"),"SHAPE")) {
            if (svrf_count(get(v,"arguments"))) error(c,ITEM(get(v,"arguments"),0),"semantic.dfm.unexpected_shape_argument","Expected a fill primitive");
            if (primitives(c,get(v,"body"),1)!=2) error(c,v,"semantic.dfm.shape_primitive","Expected exactly one primitive on every branch");
        }
        queue(c,get(v,"body"),t.scope,t.guard,R_GENERIC);
        queue(c,get(v,"arguments"),t.scope,t.guard,R_LITERAL); break;
    case N_DfmClause:
        args=get(v,"arguments");
        for (i=svrf_count(args);i;i--) {
            int scalar=head(v,"STEP")||head(v,"DISPLACE")||head(v,"OFFSET")||head(v,"SETBACK")||head(v,"WINDOW")||head(v,"GWINDOW")||
                head(v,"ALLOW")||head(v,"ALLOWX")||head(v,"ALLOWY")||head(v,"VIASHAPE")||head(v,"ENC1")||head(v,"ENC2");
            int layer=(head(v,"INSIDE") && equals(svrf_text(ITEM(get(v,"keywords"),2)),"LAYER")) ||
                (i==svrf_count(args) && (head(v,"SPACE")||head(v,"SPACEX")||head(v,"SPACEY")||head(v,"SPACEXY")));
            double x;
            if ((head(v,"ENC1")||head(v,"ENC2")) && numeric(c->d,ITEM(args,i-1),&x) && x<0)
                error(c,ITEM(args,i-1),"semantic.dfm.via_dimension","Via enclosure cannot be negative");
            queue(c,ITEM(args,i-1),t.scope,t.guard,layer ? R_LAYER : scalar ? R_SCALAR : R_LITERAL);
        }
        break;
    case N_DRCOp: opcheck(c,t); break;
    case N_LayerRef: reference(c,t,TXT(v,"name"),REFS,"semantic.reference.undefined"); break;
    case N_StringLiteral: if (t.role==R_LAYER || t.role==R_SCALAR) reference(c,t,TXT(v,"value"),REFS,"semantic.reference.undefined"); break;
    case N_VarRef: reference(c,t,TXT(v,"name"),BIT(S_VAR),"semantic.varref.undefined"); break;
    case N_Constraint: queue(c,get(v,"value"),t.scope,t.guard,R_SCALAR); break;
    case N_BinaryOp: case N_UnaryOp: {
        Str op=TXT(v,"op");
        if (op.size==1 && strchr("+-*/^%~",op.data[0])) t.tag=t.role=R_SCALAR;
        else if (equals(op,"?:")||equals(op,":")) t.tag=R_SCALAR;
        children(c,t); break;
    }
    case N_FuncCall:
        args=get(v,"args");
        for (i=svrf_count(args);i;i--) {
            Str id=TXT(v,"name");
            if (contains(id,"PROPERTY") && (i>1 || contains(id,"PROPERTY_REF") || contains(id,"SET_"))) continue;
            annotated(c,ITEM(args,i-1),t.scope,t.guard,R_GENERIC,t.tag);
        }
        break;
    default: children(c,t); break;
    }
}
static int svrf_construct(const V *v) {
    Kind k=((const Node *)v)->kind;
    if (k==N_TvfScript) {
        const V *body=svrf_field(v,"body");
        size_t i;
        for (i=0;i<svrf_count(body);i++) if (svrf_construct(svrf_at(body,i))) return 1;
    }
    return k>=N_Define && k<=N_TraceProperty && k!=N_PercGroup && k!=N_PropertyBlock;
}
void validate_tree(Doc *d) {
    Check c={0}; V *stmts=get(d->root,"statements"); size_t i,total=svrf_count(stmts),svrf=0;
    c.d=d; collect(&c,d->root);
    queue(&c,d->root,NULL,NULL,R_GENERIC);
    while (c.n) check_node(&c,c.queue[--c.n]);
    cycles(&c);
    for (i=0;i<total;i++) {
        if (svrf_construct(ITEM(stmts,i))) svrf++;
    }
    if (!total) error(&c,d->root,"validation.no_statements","Parsed file contains no statements");
    else if (!svrf) error(&c,d->root,"validation.no_svrf_constructs","No recognizable SVRF statements");
    else if (svrf<total/5+(total%5!=0)) error(&c,d->root,"validation.low_svrf_ratio","Too few recognizable SVRF statements");
}
