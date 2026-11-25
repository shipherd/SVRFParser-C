#include "internal.h"

typedef struct Source {
    struct Source *next;
    Str id,text;
    Pos *checkpoints;
    size_t checkpoints_n;
} Source;
typedef struct Frame {
    struct Frame *parent;
    Source *source;
    Str *stack;
    size_t depth,scan,cursor,tvf_cursor,literal_end;
    int block,commented,embedded,quote,tvf;
} Frame;
typedef struct { size_t out,len,start; Frame *frame; int synthetic; } Fragment;
struct Sources { Fragment *map; size_t n,cap; Source *files; };
typedef struct Env { struct Env *next; Str key,val; } Env;
typedef struct Branch { struct Branch *next; Env *original,*other; } Branch;
typedef struct {
    Doc *d;
    const svrf_validation_options *opts;
    Sources *sources;
    Source *files;
    Temp *buffer;
    size_t len,cap;
    Env *env;
    Branch *branch;
} Expand;

static int space(char c) { return c==' '||c=='\t'||c=='\f'||c=='\v'; }
static int nl(char c) { return c=='\n'||c=='\r'; }
static int ci(Str s,const char *word) {
    size_t i,n=strlen(word);
    if (s.size!=n) return 0;
    for (i=0;i<n;i++) {
        char c=s.data[i]; if (c>='a' && c<='z') c=(char)(c-32);
        if (c!=word[i]) return 0;
    }
    return 1;
}
static Str zcopy(Doc *d,Str s) {
    char *v;
    if (s.size==SIZE_MAX) longjmp(d->failure,SVRF_NO_MEMORY);
    v=alloc_mem(d,s.size+1); if (s.size) memcpy(v,s.data,s.size); v[s.size]=0;
    return (Str){v,s.size};
}
static size_t endline(Str s,size_t i) { while (i<s.size && !nl(s.data[i])) i++; return i; }
static size_t after_nl(Str s,size_t i) {
    if (i==s.size) return i;
    return i+1+(s.data[i]=='\r' && i+1<s.size && s.data[i+1]=='\n');
}
static Str headword(Str s,size_t *i,size_t end) {
    size_t start=*i;
    if (*i<end && s.data[*i]=='#') (*i)++;
    while (*i<end && (alpha_((unsigned char)s.data[*i])||digit_((unsigned char)s.data[*i]))) (*i)++;
    return sub(s,start,*i);
}
static size_t indent(Str s,size_t i,size_t end) { while (i<end && (s.data[i]==' '||s.data[i]=='\t')) i++; return i; }
static int possible(Str s,int pragma) {
    size_t i=0;
    while (i<s.size) {
        size_t j=indent(s,i,s.size); Str head=headword(s,&j,s.size);
        if (ci(head,"INCLUDE")||ci(head,"#INCLUDE")||(pragma && ci(head,"#PRAGMA"))) return 1;
        i=after_nl(s,endline(s,j));
    }
    return 0;
}
static void step(Str s,Pos *p,size_t end) {
    unsigned char c=(unsigned char)s.data[p->byte]; int valid;
    if (c=='\r' || c=='\n') {
        if (c=='\r' && p->byte+1<end && s.data[p->byte+1]=='\n') { p->byte++; p->offset++; }
        p->byte++; p->offset++; p->line++; p->column=1;
    } else {
        p->byte+=c<128 ? 1 : utf8_width((const unsigned char *)s.data+p->byte,end-p->byte,&valid);
        p->offset++; p->column++;
    }
}
static Source *source(Expand *x,Str id,Str bytes) {
    Pos p={0,0,1,1};
    Source *s=alloc_mem(x->d,sizeof(*s));
    s->next=x->files; x->sources->files=x->files=s; s->id=id; s->text=bytes;
    s->checkpoints=alloc_array(x->d,bytes.size/4096+2,sizeof(Pos));
    s->checkpoints[0]=p; s->checkpoints_n=1;
    while (p.byte<bytes.size) {
        step(bytes,&p,bytes.size);
        if (p.byte-s->checkpoints[s->checkpoints_n-1].byte>=4096) s->checkpoints[s->checkpoints_n++]=p;
    }
    return s;
}
static Pos position(const Source *s,size_t b) {
    size_t lo=0,hi=s->checkpoints_n;
    Pos p;
    while (hi-lo>1) {
        size_t m=lo+(hi-lo)/2;
        if (s->checkpoints[m].byte<=b) lo=m; else hi=m;
    }
    p=s->checkpoints[lo];
    while (p.byte<b) step(s->text,&p,b);
    return p;
}
static svrf_location original(Frame *f,size_t a,size_t b) {
    svrf_location loc;
    if (b<a) b=a;
    loc.filename=f->source->id; loc.source=sub(f->source->text,a,b);
    loc.span=(Span){position(f->source,a),position(f->source,b)};
    loc.include_stack=f->stack; loc.include_depth=f->depth; return loc;
}
static Fragment *fragment(const Sources *s,size_t pos) {
    size_t lo=0,hi=s->n;
    while (hi-lo>1) { size_t m=lo+(hi-lo)/2; if (s->map[m].out<=pos) lo=m; else hi=m; }
    return s->map+lo;
}
svrf_location svrf_locate(const Doc *d,Span span) {
    svrf_location loc={0};
    Fragment *a,*b;
    size_t first,last;
    if (!d) return loc;
    loc.filename=d->filename; loc.span=span; loc.source=svrf_source(d,span);
    if (!d->sources || !d->sources->n || span.end.byte>d->size || span.begin.byte>span.end.byte) return loc;
    a=fragment(d->sources,span.begin.byte);
    b=fragment(d->sources,span.end.byte-(span.end.byte>span.begin.byte));
    first=a->start+(a->synthetic ? 0 : span.begin.byte-a->out);
    last=a->frame==b->frame ? b->start+(b->synthetic ? 0 : span.end.byte-b->out) : a->start+(a->synthetic ? 0 : a->len);
    return original(a->frame,first,last);
}
static void append(Expand *x,Frame *f,size_t start,size_t end,int synthetic) {
    size_t count=synthetic ? 1 : end-start;
    Sources *s=x->sources;
    if (!count) return;
    if (x->len>=SIZE_MAX-count) longjmp(x->d->failure,SVRF_NO_MEMORY);
    if (x->len+count+1>x->cap) {
        size_t cap=doubled(x->d,x->cap,1);
        if (cap<x->len+count+1) cap=x->len+count+1;
        temp_resize(x->d,x->buffer,cap); x->cap=cap;
    }
    if (s->n==s->cap) {
        size_t cap=doubled(x->d,s->cap,sizeof(Fragment));
        Fragment *m=alloc_array(x->d,cap,sizeof(*m));
        if (s->n) memcpy(m,s->map,s->n*sizeof(*m));
        s->map=m; s->cap=cap;
    }
    s->map[s->n++]=(Fragment){x->len,count,start,f,synthetic};
    memcpy((char *)x->buffer->data+x->len,synthetic ? "\n" : f->source->text.data+start,count); x->len+=count;
}
static Frame *frame(Expand *x,Frame *parent,Source *s,int commented) {
    Frame *f=alloc_mem(x->d,sizeof(*f));
    memset(f,0,sizeof(*f)); f->parent=parent; f->source=s; f->commented=commented;
    f->tvf=tvf_script(s->text);
    if (parent) {
        f->depth=parent->depth+1;
        f->stack=alloc_array(x->d,f->depth,sizeof(Str));
        if (parent->depth) memcpy(f->stack,parent->stack,parent->depth*sizeof(Str));
        f->stack[f->depth-1]=parent->source->id;
    }
    return f;
}
static void issue(Expand *x,Frame *f,size_t a,size_t b,const char *code,const char *msg) {
    svrf_location loc=original(f,a,b);
    diagnostic(x->d,code,lit(msg),SVRF_ERROR,loc.span); x->d->diag[x->d->nd-1].origin=loc;
}
static Env *binding(Env *env,Str name) {
    for (;env;env=env->next) if (equal(env->key,name)) return env;
    return NULL;
}
static Env *bind(Doc *d,Env *tail,Str name,Str val) {
    Env *e=alloc_mem(d,sizeof(*e)); e->next=tail; e->key=name; e->val=val; return e;
}
static int argument(Doc *d,Str s,size_t *idx,Str *value) {
    size_t i=indent(s,*idx,s.size),a=i;
    char q;
    if (i==s.size || (i+1<s.size && s.data[i]=='/' && s.data[i+1]=='/')) { *idx=s.size; return 0; }
    q=s.data[i];
    if (q=='"' || q=='\'') {
        i++;
        while (i<s.size) {
            char c=s.data[i++];
            if (c==q) { *idx=i; *value=decoded(d,sub(s,a,i)); return 1; }
            if (c=='\\' && i<s.size) i++;
        }
        return -1;
    }
    while (i<s.size && !space(s.data[i]) && !(i+1<s.size && s.data[i]=='/' && s.data[i+1]=='/')) i++;
    *idx=i; *value=sub(s,a,i); return 1;
}
static void observe(Expand *x,Str head,Str args) {
    if (ci(head,"#IFDEF")||ci(head,"#IFDEF_EXP")||ci(head,"#IFNDEF")) {
        Branch *b=alloc_mem(x->d,sizeof(*b)); b->next=x->branch; b->other=x->env; b->original=x->env; x->branch=b;
    } else if (ci(head,"#ELSE") && x->branch) { x->branch->other=x->env; x->env=x->branch->original; }
    else if (ci(head,"#ENDIF") && x->branch) {
        Env *e,*merged=NULL;
        for (e=x->env;e;e=e->next) if (binding(x->env,e->key)==e) {
            Env *other=binding(x->branch->other,e->key);
            if (other && equal(other->val,e->val)) merged=bind(x->d,merged,e->key,e->val);
        }
        x->env=merged; x->branch=x->branch->next;
    } else if (ci(head,"#PRAGMA")) {
        Str kind,name,val,extra; size_t i=0; const char *actual;
        if (argument(x->d,args,&i,&kind)!=1 || (!ci(kind,"ENV")&&!ci(kind,"DEFENV")) ||
            argument(x->d,args,&i,&name)!=1 || argument(x->d,args,&i,&val)!=1 || argument(x->d,args,&i,&extra)!=0 ||
            memchr(val.data,'$',val.size)) return;
        actual=getenv(zcopy(x->d,name).data);
        if (!actual || (!*actual && ci(kind,"DEFENV"))) x->env=bind(x->d,x->env,name,val);
    }
}
static Str substitute(Expand *x,Str path) {
    size_t i=0,begin=0;
    Str result=lit("");
    while (i<path.size) {
        size_t first,j; Str name,val; Env *e; const char *env;
        if (path.data[i]!='$') { i++; continue; }
        result=join(x->d,result,sub(path,begin,i)); i++;
        if (i<path.size && path.data[i]=='{') {
            first=++i; while (i<path.size && path.data[i]!='}') i++;
            if (i==path.size) return path;
            j=i++;
        } else {
            first=i; while (i<path.size && (alpha_((unsigned char)path.data[i])||digit_((unsigned char)path.data[i]))) i++;
            j=i;
        }
        if (j==first) return path;
        name=sub(path,first,j); e=binding(x->env,name);
        if (e) val=e->val;
        else { env=getenv(zcopy(x->d,name).data); if (!env) return path; val=lit(env); }
        result=join(x->d,result,val); begin=i;
    }
    return join(x->d,result,sub(path,begin,path.size));
}
static int sep(char c) {
#ifdef _WIN32
    return c=='/'||c=='\\';
#else
    return c=='/';
#endif
}
static int absolute(Str path) {
    return path.size && (sep(path.data[0]) || (path.size>2 && path.data[1]==':' && sep(path.data[2])));
}
static Str normalized(Doc *d,Str path) {
    size_t i=0,n=0,depth=0,base;
    char *s=alloc_mem(d,path.size+2);
    size_t *positions=alloc_array(d,path.size/2+2,sizeof(size_t));
    int rooted=absolute(path);
    if (path.size>=2 && path.data[1]==':') { s[n++]=path.data[i++]; s[n++]=path.data[i++]; }
    if (i<path.size && sep(path.data[i])) {
        s[n++]='/'; i++;
        if (i==1 && i<path.size && sep(path.data[i])) { s[n++]='/'; i++; }
    }
    base=n;
    while (i<path.size) {
        size_t a;
        while (i<path.size && sep(path.data[i])) i++;
        a=i; while (i<path.size && !sep(path.data[i])) i++;
        if (a==i || (i-a==1 && path.data[a]=='.')) continue;
        if (i-a==2 && path.data[a]=='.' && path.data[a+1]=='.') {
            if (depth) { n=positions[--depth]; continue; }
            if (rooted) continue;
        } else positions[depth++]=n;
        if (n>base && s[n-1]!='/') s[n++]='/';
        memcpy(s+n,path.data+a,i-a); n+=i-a;
    }
    if (!n) s[n++]='.';
    s[n]=0; return (Str){s,n};
}
Str normalized_path(Doc *d,Str path) { return normalized(d,path); }
int is_document(const Doc *d,Str id) {
    Source *s;
    for (s=d->sources ? d->sources->files : NULL;s;s=s->next) if (same_file(s->id,id)) return 1;
    return 0;
}
int same_file(Str a,Str b) {
#ifdef _WIN32
    size_t i;
    if (a.size!=b.size) return 0;
    for (i=0;i<a.size;i++) {
        char x=a.data[i],y=b.data[i];
        if (x>='a'&&x<='z') x=(char)(x-32);
        if (y>='a'&&y<='z') y=(char)(y-32);
        if (x!=y) return 0;
    }
    return 1;
#else
    return equal(a,b);
#endif
}
static Frame *include_at(Expand *x,Frame *f,Str args,size_t a,size_t b,int commented) {
    Doc *d=x->d; Str path,extra,bytes,id; size_t i=0; Source *s; Frame *ancestor;
    if (argument(d,args,&i,&path)!=1 || !path.size || argument(d,args,&i,&extra)!=0) {
        issue(x,f,a,b,"validation.include.invalid_syntax","INCLUDE requires one filename"); return f;
    }
    path=substitute(x,path);
    if (memchr(path.data,'$',path.size)) { issue(x,f,a,b,"validation.include.unresolved_variable","Unresolved include path variable"); return f; }
    if (memchr(path.data,0,path.size)) { issue(x,f,a,b,"validation.include.invalid_path","Invalid include path"); return f; }
    if (!absolute(path) && x->opts->run_directory) path=join(d,join(d,lit(x->opts->run_directory),lit("/")),path);
    id=path=normalized(d,path);
    for (s=x->files;s && !same_file(s->id,id);s=s->next) {}
    if (!s) {
        svrf_status rc;
        if (x->opts->reader) {
            id=path; bytes=lit("");
            rc=x->opts->reader(x->opts->reader_context,path,&bytes,&id);
            if (rc==SVRF_OK && ((!bytes.data && bytes.size)||(!id.data && id.size))) rc=SVRF_BAD_ARGUMENT;
            if (rc==SVRF_OK) {
                id=id.size ? zcopy(d,id) : path;
                for (s=x->files;s && !same_file(s->id,id);s=s->next) {}
                if (!s) s=source(x,id,zcopy(d,bytes));
            }
        } else {
            char *buf=NULL; size_t size=0; Temp *owned=temp_new(d);
            rc=read_bytes(path.data,&buf,&size); owned->data=buf;
            if (rc==SVRF_OK) s=source(x,id,(Str){buf,size});
        }
        if (rc==SVRF_NO_MEMORY) longjmp(d->failure,SVRF_NO_MEMORY);
        if (rc!=SVRF_OK) { issue(x,f,a,b,"validation.include.missing_file","Cannot read included file"); return f; }
    }
    for (ancestor=f;ancestor;ancestor=ancestor->parent) if (same_file(ancestor->source->id,s->id)) {
        issue(x,f,a,b,"validation.include.cycle","Include cycle detected"); return f;
    }
    return frame(x,f,s,commented);
}
static int embedded_line(Expand *x,Str line) {
    Str w[4]; size_t i=0,n=0;
    while (n<4 && argument(x->d,line,&i,&w[n])==1) n++;
    if (n==2 && (ci(w[0],"VARIABLE") || ((ci(w[0],"LAYOUT")||ci(w[0],"SOURCE")) && (ci(w[1],"PATH")||ci(w[1],"PRIMARY"))))) return 1;
    return n==3 && ci(w[0],"DRC") && ((ci(w[1],"RESULTS")&&ci(w[2],"DATABASE"))||(ci(w[1],"SUMMARY")&&ci(w[2],"REPORT")));
}
static int plain(Expand *x,Str payload) {
    svrf_result *r=NULL; const V *stmts;
    svrf_status rc;
    size_t i; int found=0;
    if (!possible(payload,1)) return 0;
    rc=svrf_parse(payload.data,payload.size,NULL,&r);
    if (rc==SVRF_OK && !svrf_diagnostic_count(r)) {
        stmts=svrf_field(svrf_root(r),"statements");
        for (i=0;i<svrf_count(stmts);i++) {
            const V *v=svrf_at(stmts,i);
            if (v && v->type==SVRF_NODE) {
                Kind k=((const Node *)v)->kind;
                if (k>=N_Define && k<=N_TraceProperty && k!=N_PercGroup && k!=N_PropertyBlock) { found=1; break; }
            }
        }
    }
    svrf_free(r); if (rc==SVRF_NO_MEMORY) longjmp(x->d->failure,rc); return found;
}
void expand_source(Doc *d,const svrf_validation_options *opts) {
    Expand x={0};
    Frame *f; Str root={d->src,d->size};
    if (!possible(root,0)) return;
    x.d=d; x.opts=opts; x.sources=alloc_mem(d,sizeof(*x.sources)); memset(x.sources,0,sizeof(*x.sources)); x.buffer=temp_new(d);
    f=frame(&x,NULL,source(&x,normalized(d,d->filename),root),0);
    while (f) {
        Str s=f->source->text;
        size_t a=f->scan,b,j,k,h;
        Str head;
        if (a==s.size) {
            append(&x,f,f->cursor,a,0);
            if (f->parent && (!a || !nl(s.data[a-1]))) append(&x,f,a,a,1);
            f=f->parent; continue;
        }
        if (f->tvf) {
            if (a>=f->literal_end) {
                if (tvf_next(s,&f->tvf_cursor,&a,&f->literal_end)!=TVF_LITERAL) {
                    f->scan=s.size; continue;
                }
                f->scan=a;
                if (a==f->literal_end) continue;
            }
            s.size=f->literal_end;
        }
        b=endline(s,a); f->scan=after_nl(s,b); h=j=indent(s,a,b); head=headword(s,&j,b);
        if (!f->quote && (j==b || s.data[j]!=':') && (ci(head,"INCLUDE")||ci(head,"#INCLUDE")) && (!f->block || !opts->ignore_commented_includes) &&
            (!f->embedded||ci(head,"#INCLUDE"))) {
            append(&x,f,f->cursor,a,0); f->cursor=f->scan; f->embedded=0;
            f=include_at(&x,f,sub(s,j,b),h,f->scan,f->block||f->commented); continue;
        }
        if (!f->quote && !f->block && !f->commented && head.size && head.data[0]=='#') observe(&x,head,sub(s,j,b));
        for (k=h;k<b;) {
            char c=s.data[k++];
            if (f->block) { if (c=='*' && k<b && s.data[k]=='/') { f->block=0; k++; } continue; }
            if (f->quote) {
                if (c=='\\') { if (k==b) { k++; break; } k++; }
                else if (c==f->quote) f->quote=0;
                continue;
            }
            if (c=='@'||(c=='/'&&k<b&&s.data[k]=='/')) break;
            if (c=='/'&&k<b&&s.data[k]=='*') { f->block=1; k++; continue; }
            if (c=='"'||c=='\'') { f->quote=c; continue; }
            if ((c=='t'||c=='T') && (k==1 || !(alpha_((unsigned char)s.data[k-2])||digit_((unsigned char)s.data[k-2])))) {
                size_t open,end;
                if (tvf_bounds((const unsigned char *)s.data,k-1,s.size,&open,&end)) {
                    if (end==SIZE_MAX) { f->scan=s.size; break; }
                    k=end; b=endline(s,k); f->scan=after_nl(s,b); continue;
                }
            }
            if (c=='#') {
                size_t n=k-1; Str word=headword(s,&n,b);
                if (ci(word,"#ENCRYPT")||ci(word,"#DECRYPT")) {
                    size_t close=closing_crypt((const unsigned char *)s.data,n,s.size);
                    if (!plain(&x,sub(s,n,close))) { f->scan=after_nl(s,endline(s,close)); break; }
                }
            }
        }
        if (k<=b) f->quote=0;
        if (h<b && !(h+1<b && s.data[h]=='/' && s.data[h+1]=='/'))
            f->embedded=(ci(head,"VARIABLE")||ci(head,"DRC")||ci(head,"LAYOUT")||ci(head,"SOURCE")) && embedded_line(&x,sub(s,h,b));
    }
    if (!x.buffer->data) temp_resize(d,x.buffer,1);
    d->src=x.buffer->data; d->size=x.len; d->src[d->size]=0; x.buffer->data=NULL; temp_drop(d,x.buffer);
    d->sources=x.sources;
}
