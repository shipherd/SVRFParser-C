#include "internal.h"

int pathlike(Str s) { return s.size && !(s.data[0]=='<' && s.data[s.size-1]=='>'); }
svrf_status read_bytes(const char *path,char **out,size_t *len) {
    FILE *f=fopen(path,"rb");
    size_t n=0,cap=0;
    char *buf=NULL;
    svrf_status rc=SVRF_OK;
    if (!f) return SVRF_IO_ERROR;
    for (;;) {
        if (n==cap) {
            char *tmp;
            if (cap>(SIZE_MAX-1)/2) { rc=SVRF_NO_MEMORY; break; }
            cap=cap ? cap*2 : 8192; tmp=realloc(buf,cap+1);
            if (!tmp) { rc=SVRF_NO_MEMORY; break; }
            buf=tmp;
        }
        n+=fread(buf+n,1,cap-n,f);
        if (n<cap) { if (ferror(f)) rc=SVRF_IO_ERROR; break; }
    }
    fclose(f);
    if (rc!=SVRF_OK) { free(buf); return rc; }
    buf[n]=0; *out=buf; *len=n; return rc;
}
static svrf_status run(Doc *d,const char *filename,const svrf_options *options,const svrf_validation_options *val) {
    Parser p={0};
    Temp *mem;
    size_t bad,i;
    switch (setjmp(d->failure)) {
    case 0: break;
    case SVRF_NO_MEMORY: return SVRF_NO_MEMORY;
    case SVRF_LEX_ERROR:
        if (val && d->nd) d->diag[d->nd-1].code="validation.lexer_error";
        return SVRF_LEX_ERROR;
    case SVRF_LIMIT: return SVRF_LIMIT;
    default:
        if (val && d->nd) d->diag[d->nd-1].code="validation.parse_error";
        return SVRF_PARSE_ERROR;
    }
    if (filename) {
        size_t n=strlen(filename)+1;
        char *copy=alloc_mem(d,n); memcpy(copy,filename,n); d->filename=(Str){copy,n-1};
    } else d->filename=lit("<input>");
    if (options) d->options=*options;
    if (val && val->companion_count) {
        if (!val->companion_paths) return SVRF_BAD_ARGUMENT;
        for (i=0;i<val->companion_count;i++) if (!val->companion_paths[i]) return SVRF_BAD_ARGUMENT;
    }
    if (!d->options.max_nesting) d->options.max_nesting=256;
    d->input=d->src; d->input_size=d->size; d->validating=val!=NULL;
    if (val && !val->skip_includes && (pathlike(d->filename) || val->run_directory || val->reader)) expand_source(d,val);
    if (val) {
        for (i=0;i<d->size && d->src[i] && strchr(" \t\r\n\v\f",d->src[i]);i++) {}
        if (i==d->size) {
            Span span={{0,0,1,1},{0,0,1,1}};
            diagnostic(d,"validation.empty_input",lit("File is empty or contains only whitespace"),SVRF_ERROR,span);
            return SVRF_OK;
        }
    }
    p.d=d; mem=lex(d,(Pos){0,0,1,1},d->size,0,&p.t,&p.n,&bad); p.limit=p.n-1;
    d->root=program(&p); temp_drop(d,mem);
    if (val) {
        validate_tree(d); apply_policy(d,val); build_profile(d); d->valid=1;
        for (i=0;i<d->nd;i++) if (d->diag[i].severity==SVRF_ERROR) { d->valid=0; break; }
    }
    return SVRF_OK;
}
static svrf_status from_buffer(const char *buf,size_t n,const svrf_options *opts,const svrf_validation_options *val,Doc **out) {
    Doc *d;
    if (!out) return SVRF_BAD_ARGUMENT;
    *out=NULL;
    if (!buf && n) return SVRF_BAD_ARGUMENT;
    if (n==SIZE_MAX) return SVRF_NO_MEMORY;
    d=calloc(1,sizeof(*d)); if (!d) return SVRF_NO_MEMORY;
    *out=d; d->src=malloc(n+1); if (!d->src) return SVRF_NO_MEMORY;
    if (n) memcpy(d->src,buf,n);
    d->src[n]=0; d->size=n;
    return run(d,val ? val->filename : NULL,opts,val);
}
static svrf_status from_file(const char *path,const svrf_options *opts,const svrf_validation_options *val,Doc **out) {
    svrf_status rc;
    Doc *d;
    if (!out) return SVRF_BAD_ARGUMENT;
    *out=NULL;
    if (!path) return SVRF_BAD_ARGUMENT;
    d=calloc(1,sizeof(*d)); if (!d) return SVRF_NO_MEMORY;
    *out=d; rc=read_bytes(path,&d->src,&d->size);
    if (rc==SVRF_OK) return run(d,path,opts,val);
    if (rc==SVRF_IO_ERROR) {
        Span span={0}; size_t n=strlen(path); char *copy;
        if (setjmp(d->failure)) return SVRF_NO_MEMORY;
        copy=alloc_mem(d,n+1); memcpy(copy,path,n+1); d->filename=(Str){copy,n};
        d->validating=val!=NULL;
        diagnostic(d,val ? "validation.read_error" : "parser.read_error",lit("Cannot read input file"),SVRF_ERROR,span);
    }
    return rc;
}
svrf_status svrf_parse(const char *buf,size_t n,const svrf_options *opts,Doc **out) {
    return from_buffer(buf,n,opts,NULL,out);
}
svrf_status svrf_parse_file(const char *path,const svrf_options *opts,Doc **out) { return from_file(path,opts,NULL,out); }
svrf_status svrf_validate(const char *buf,size_t n,const svrf_validation_options *opts,Doc **out) {
    svrf_validation_options def={0}; if (!opts) opts=&def; return from_buffer(buf,n,&opts->parser,opts,out);
}
svrf_status svrf_validate_file(const char *path,const svrf_validation_options *opts,Doc **out) {
    svrf_validation_options def={0}; if (!opts) opts=&def; return from_file(path,&opts->parser,opts,out);
}
