#include "internal.h"

static V *leaf(Parser *p,Kind k,const char *key,V *v,size_t start) {
    V *n=node(p->d,k,range(p,start,p->i)); field(n,key,v); return n;
}
static V *binary(Parser *p,Str op,V *left,V *right,size_t start) {
    V *n=leaf(p,N_BinaryOp,"op",strv(p->d,op),start);
    field(n,"left",left); field(n,"right",right); return n;
}
static V *unary(Parser *p,Str op,V *operand,size_t start) {
    V *n=leaf(p,N_UnaryOp,"op",strv(p->d,op),start); field(n,"operand",operand); return n;
}
static int comparison(Parser *p) { return has(p,p->i,F_COMPARISON_SYMBOLS); }
static V *constraint(Parser *p) {
    size_t a=p->i;
    Str op=spelling(p,p->i++);
    V *n=leaf(p,N_Constraint,"op",strv(p->d,op),a);
    field(n,"value",expr(p,35,SCALAR)); return n;
}
static Str append_word(Parser *p,Str prefix) {
    Str w=spelling(p,p->i++);
    return join(p->d,join(p->d,prefix,lit(" ")),w);
}
static int endargs(Parser *p) {
    return p->i>=p->limit || at(p,p->i,")") || at(p,p->i,"]") || at(p,p->i,",") ||
           at(p,p->i,"}") || p->t[p->i].tag==T_PP;
}
static V *rdb_filename(Parser *p) {
    Doc *d=p->d; size_t i=p->i; V *file=NULL,*key=strv(d,lit("RDB"));
    if (!endargs(p) && p->t[i].tag==T_STR) { p->i++; file=leaf(p,N_StringLiteral,"value",strv(d,spelling(p,i)),i); }
    else if (!endargs(p) && (part(p,i)||at(p,i,"$")||at(p,i,"/")||at(p,i,".")) &&
             !(at(p,i,"OVERRIDE")||at(p,i,"DVLAYER")||at(p,i,"LOCALIZE")||at(p,i,"NOPSEUDO")||at(p,i,"MAXIMUM")||at(p,i,"RDB"))) {
        p->i++;
        while (!endargs(p) && p->t[p->i].tag!=T_NL && p->t[p->i-1].b.byte==p->t[p->i].a.byte) p->i++;
        file=leaf(p,N_StringLiteral,"value",strv(d,svrf_source(d,range(p,i,p->i))),i);
    }
    return file ? pair(d,key,file) : key;
}
static void operation_modifiers(Parser *p,V *out,int dfm,int parens,int dv) {
    Doc *d=p->d;
    for (;;) {
        size_t a;
        p->i=nonl(p,p->i);
        if (endargs(p)) break;
        a=p->i;
        if (dv && take(p,"RDB")) add(d,out,rdb_filename(p));
        else if (take(p,"BY")) {
            V *w=strv(d,lit("BY"));
            if (can_expr(p,p->i)) w=pair(d,w,expr(p,35,MODIFIER));
            add(d,out,w);
        } else if (compound_modifier_at(p,a)) {
            p->i+=2; add(d,out,strv(d,pack(p,a,p->i,1,0,1)));
        } else if (at(p,a,"ABUT") && (at(p,a+1,"<")||at(p,a+1,">"))) {
            p->i++;
            while (p->i<p->limit && (p->t[p->i].tag==T_NUM || at(p,p->i,"<") || at(p,p->i,">"))) p->i++;
            add(d,out,strv(d,pack(p,a,p->i,0,0,1)));
        } else if (comparison(p)) add(d,out,constraint(p));
        else if (dfm && at(p,a,"[")) add(d,out,expr(p,0,DFM_EXPR));
        else if (parens && take(p,"(")) {
            size_t depth=1;
            while (p->i<p->limit && depth) {
                if (take(p,"(")) depth++; else if (take(p,")")) depth--; else p->i++;
            }
            if (depth) syntax(p,"Expected ')'");
            add(d,out,strv(d,svrf_source(d,range(p,a,p->i))));
        } else add(d,out,scalar(p));
    }
}
static void modifiers(Parser *p,V *out,int dfm,int parens) { operation_modifiers(p,out,dfm,parens,0); }
static V *constrained(Parser *p,V *operand,size_t a) {
    V *n=leaf(p,N_ConstrainedExpr,"expr",operand,a);
    V *cs=array_field(p->d,n,"constraints"),*ms=array_field(p->d,n,"modifiers");
    while (comparison(p)) add(p->d,cs,constraint(p));
    if (has(p,p->i,F_MODIFIER_STARTERS|F_DRC_MODIFIER)) modifiers(p,ms,0,0);
    return n;
}
static V *operation(Parser *p,Str op,size_t a) {
    V *n=leaf(p,N_DRCOp,"op",strv(p->d,op),a);
    array_field(p->d,n,"operands"); array_field(p->d,n,"constraints"); array_field(p->d,n,"modifiers");
    return n;
}
static int select_kind(const Parser *p,size_t a) {
    if (at(p,a,"NOT")) a++;
    if (at(p,a,"WITH") && at(p,a+1,"TEXT")) return 1;
    if ((at(p,a,"OUT")||at(p,a,"OUTSIDE")||at(p,a,"INSIDE")) && at(p,a+1,"CELL")) return 2;
    return 0;
}
static V *filter_name(Parser *p,int wildcard) {
    size_t a=p->i,k=a;
    int pattern=0;
    V *v;
    if (wildcard) {
        while (k<p->limit && (p->t[k].tag==T_ID || p->t[k].tag==T_NUM || at(p,k,"?")) &&
               (k==a || p->t[k-1].b.byte==p->t[k].a.byte)) {
            Str s=raw(p,k++);
            if (memchr(s.data,'?',s.size)) pattern=1;
        }
        if (pattern) {
            p->i=k;
            return leaf(p,N_StringLiteral,"value",strv(p->d,svrf_source(p->d,range(p,a,k))),a);
        }
    }
    if (p->t[a].tag!=T_ID) return expr(p,50,MODIFIER);
    v=strv(p->d,name(p,1));
    return leaf(p,N_LayerRef,"name",v,a);
}
static V *selection(Parser *p,size_t a,V *left,int which) {
    Doc *d=p->d;
    V *n,*args;
    uint64_t flags=which==1 ? F_TEXT_MODIFIER : F_CELL_MODIFIER;
    p->i=a+2+(at(p,a,"NOT") ? 1u : 0u);
    n=operation(p,pack(p,a,p->i,1,0,1),a); args=get(n,"operands");
    if (left) add(d,args,left);
    else if (can_expr(p,p->i)) add(d,args,expr(p,50,LAYER));
    if (which==1) {
        if (can_expr(p,p->i)||at(p,p->i,"?")) add(d,args,filter_name(p,1));
        if (can_expr(p,p->i) && !has(p,p->i,flags) && !op_start(p,p->i)) add(d,args,expr(p,50,LAYER));
    } else while (can_expr(p,p->i) && !has(p,p->i,flags) && !op_start(p,p->i)) add(d,args,filter_name(p,0));
    if (has(p,p->i,flags)) modifiers(p,get(n,"modifiers"),0,0);
    return n;
}
static const OperationSpec schemas[]={
#include "operations.inc"
};
const OperationSpec *operation_at(const Parser *p,size_t a,size_t *end) {
    size_t i,j;
    for (i=0;i<sizeof(schemas)/sizeof(*schemas);i++) {
        size_t pos=a;
        for (j=0;schemas[i].words[j];j++) {
            pos=nonl(p,pos);
            if (!at(p,pos,schemas[i].words[j])) break;
            pos++;
        }
        if (!schemas[i].words[j]) { *end=pos; return schemas+i; }
    }
    *end=a+1; return NULL;
}
static void directional_geometry(Parser *p,Str op,V *args,V *modifiers) {
    Doc *d=p->d;
    int expand=equals(op,"EXPAND EDGE");
    for (;;) {
        Parser view;
        const Parser *look=&view;
        statement_lookahead(p,&view);
        size_t i=nonl(look,look->i),j=nonl(look,i+1);
        int direction=at(look,j,"BY") && (expand ?
            (at(look,i,"IN")||at(look,i,"INSIDE")||at(look,i,"OUT")||at(look,i,"OUTSIDE")||at(look,i,"EXTEND")) :
            (at(look,i,"TOP")||at(look,i,"BOTTOM")||at(look,i,"LEFT")||at(look,i,"RIGHT")));
        int corner=expand && at(look,i,"CORNER") && at(look,j,"FILL");
        int sequential=equals(op,"GROW") && at(look,i,"SEQUENTIAL");
        int by=at(look,i,"BY");
        if ((i!=p->i || i>=p->limit) && starts_line(look,i)) break;
        if (!direction && !by && !corner && !sequential &&
            (svrf_count(args) || !can_expr(look,i) || starts_line(look,i))) break;
        claim_token(p,look,(direction || corner) ? j : i);
        if (direction) {
            add(d,modifiers,strv(d,at(p,i,"IN") ? lit("INSIDE") : at(p,i,"OUT") ? lit("OUTSIDE") : spelling(p,i)));
            i=j;
        }
        if (direction || by) {
            int factor;
            statement_lookahead(p,&view); j=nonl(look,i+1);
            factor=expand && at(look,j,"FACTOR");
            if (factor) {
                claim_token(p,look,j); i=j;
                statement_lookahead(p,&view); j=nonl(look,i+1);
            }
            if (!can_expr(look,j) || (j>i+1 && starts_line(look,j))) {
                p->i=i; syntax(p,"Expected a distance");
            }
            claim_token(p,look,j); p->i=j;
            add(d,modifiers,pair(d,strv(d,lit(factor ? "BY FACTOR" : "BY")),expr(p,35,SCALAR)));
        } else if (corner) { p->i=j+1; add(d,modifiers,strv(d,lit("CORNER FILL"))); }
        else if (sequential) { p->i=i+1; add(d,modifiers,strv(d,lit("SEQUENTIAL"))); }
        else { p->i=i; add(d,args,expr(p,35,LAYER)); }
    }
}
static V *generic(Parser *p,size_t a,V *left) {
    Doc *d=p->d;
    const OperationSpec *spec;
    Str op=spelling(p,a);
    const char *strategy="default";
    V *n,*args,*cs,*ms;
    uint64_t starters=F_MODIFIER_STARTERS;
    int dfm=0,parens=0;
    spec=operation_at(p,a,&p->i);
    if (spec) { op=lit(spec->name); strategy=spec->strategy; }
    else if (equals(op,"INTERNAL")) op=lit("INT");
    else if (equals(op,"EXTERNAL")) op=lit("EXT");
    else if (equals(op,"ENCLOSURE")) op=lit("ENC");
    if (equals(op,"DFM")||equals(op,"RET")) {
        if (p->i<p->limit && p->t[p->i].tag==T_ID) op=append_word(p,op);
        if (equals(op,"DFM PROPERTY")) {
            dfm=1; starters|=F_DFM_PROPERTY_MODIFIERS;
            if (at(p,p->i,"NET")) op=append_word(p,op);
        } else if (equals(op,"DFM DP")||equals(op,"DFM RET")) {
            parens=equals(op,"DFM DP"); if (!parens) starters|=F_RET_OPTION_STARTERS;
            if (p->i<p->limit && p->t[p->i].tag==T_ID) op=append_word(p,op);
        } else if (equals(op,"DFM RDB")) { strategy="dfm_rdb"; parens=1; }
        else if (at(p,a,"RET")) starters|=F_RET_OPTION_STARTERS;
    }
    if (equals(op,"DFM DV") && (at(p,p->i,"OVERRIDE")||at(p,p->i,"ANALYZE")||at(p,p->i,"INTERACT"))) op=append_word(p,op);
    {
        size_t end=a; const ManualCommand *m=manual_at(p,a,&end);
        if (m && m->route==M_OPERATION && end>=p->i) {
            op=lit(m->name); p->i=end;
            if (!strncmp(m->name,"DFM PROPERTY ",13)) { dfm=1; starters|=F_DFM_PROPERTY_MODIFIERS; }
            if (!strncmp(m->name,"DFM RDB ",8)) { strategy="dfm_rdb"; parens=1; }
        }
    }
    n=operation(p,op,a); args=get(n,"operands"); cs=get(n,"constraints"); ms=get(n,"modifiers");
    if (left) add(d,args,left);
    if (!strcmp(strategy,"expand_text")) {
        const char *options[][2]={{"PRIMARY","ONLY"},{"CASE","SENSITIVE"}};
        size_t j;
        p->i=nonl(p,p->i);
        if (at(p,p->i,"BY") || (!can_expr(p,p->i) && !at(p,p->i,"?"))) syntax(p,"EXPAND TEXT requires a text name or pattern");
        add(d,args,filter_name(p,1)); p->i=nonl(p,p->i);
        if (!at(p,p->i,"BY")) { add(d,args,expr(p,50,LAYER)); p->i=nonl(p,p->i); }
        expect(p,"BY"); add(d,ms,pair(d,strv(d,lit("BY")),expr(p,35,SCALAR)));
        for (j=0;j<2;j++) {
            size_t pos=nonl(p,p->i);
            if (at(p,pos,options[j][0]) && !starts_line(p,pos)) {
                p->i=nonl(p,pos+1); expect(p,options[j][1]);
                add(d,ms,strv(d,pack(p,pos,p->i,1,0,1)));
            }
        }
        return n;
    }
    if (!strcmp(strategy,"directional_geometry")) {
        directional_geometry(p,op,args,ms);
        return n;
    }
    if (!strcmp(strategy,"fixed_geometry")) {
        add(d,args,expr(p,50,LAYER)); p->i=nonl(p,p->i);
        if (equals(op,"MAGNIFY")) {
            expect(p,"BY"); add(d,ms,pair(d,strv(d,lit("BY")),expr(p,50,SCALAR)));
        } else {
            add(d,args,expr(p,50,equals(op,"ORNET") ? LAYER : SCALAR));
            if (equals(op,"ORNET") && take(p,"BY")) {
                if (!at(p,p->i,"NET") && !at(p,p->i,"SHAPE")) syntax(p,"ORNET BY requires NET or SHAPE");
                add(d,ms,strv(d,append_word(p,lit("BY"))));
            } else if (equals(op,"DEANGLE")) {
                if (take(p,"ALL")) add(d,ms,strv(d,lit("ALL")));
                else if (take(p,"SKEW")) {
                    add(d,ms,strv(d,lit("SKEW")));
                    if (take(p,"ORTHOGONAL")) {
                        expect(p,"ONLY"); add(d,ms,strv(d,lit("ORTHOGONAL"))); add(d,ms,strv(d,lit("ONLY")));
                    }
                }
            } else if (equals(op,"SNAP") && can_expr(p,nonl(p,p->i)) && !op_start(p,nonl(p,p->i))) add(d,args,expr(p,50,SCALAR));
        }
        return n;
    }
    if (!strcmp(strategy,"dfm_mat")) {
        add(d,args,expr(p,50,LAYER)); return n;
    }
    if (!strcmp(strategy,"device_layer")) {
        while (part(p,p->i)) {
            Str first=spelling(p,p->i++);
            size_t start=p->i;
            if (take(p,"(")) {
                while (p->i<p->limit && !take(p,")")) p->i++;
                first=join(d,first,pack(p,start,p->i,0,0,0));
            }
            add(d,ms,strv(d,first));
        }
        return n;
    }
    if (!strcmp(strategy,"dfm_rdb")) {
        modifiers(p,ms,0,parens); return n;
    }
    if (!strcmp(strategy,"pathchk") && can_expr(p,p->i)) add(d,args,expr(p,0,LAYER));
    while (1) {
        p->i=nonl(p,p->i);
        if (endargs(p)) break;
        if (equals(op,"DFM DV OVERRIDE") && !svrf_count(args) && at(p,p->i,"CMACRO")) add(d,args,macro_invocation(p,1));
        else if (comparison(p)) add(d,cs,constraint(p));
        else if (parens && at(p,p->i,"(")) {
            size_t begin=p->i++,depth=1;
            while (p->i<p->limit && depth) {
                if (take(p,"(")) depth++; else if (take(p,")")) depth--; else p->i++;
            }
            if (depth) syntax(p,"Expected ')'");
            add(d,args,operation_clause(p,begin,p->i));
        }
        else if (has(p,p->i,starters) || (!strcmp(strategy,"pathchk") && pathchk_option(p,p->i)) ||
                 (equals(op,"NET AREA RATIO") && at(p,p->i,"ACCUMULATE")) ||
                 (starters&F_RET_OPTION_STARTERS && at(p,p->i,"EMULATION"))) {
            operation_modifiers(p,ms,dfm,parens,op.size>7 && equals(sub(op,0,7),"DFM DV ")); break;
        }
        else if (dfm && at(p,p->i,"[")) add(d,ms,expr(p,0,DFM_EXPR));
        else if (can_expr(p,p->i)) add(d,args,expr(p,35,LAYER));
        else break;
    }
    return n;
}
static V *bracket(Parser *p,size_t a,Context ctx) {
    size_t depth=p->depth,nd=p->d->nd,limit=p->limit;
    StatementWindow window=p->window;
    int probe=p->probe;
    Handler h,*parent=p->handler;
    Mark m=arena_mark(p->d);
    V *v;
    p->handler=&h; p->probe=1;
    if (setjmp(h.jump)==0) {
        v=expr(p,0,ctx); p->i=nonl(p,p->i); expect(p,"]");
        p->probe=probe; p->handler=parent; return v;
    }
    p->depth=depth; p->limit=limit; p->window=window; p->handler=parent; p->probe=probe; p->d->nd=nd; arena_reset(p->d,m);
    size_t k=a+1,nest=1;
    while (k<p->limit && nest) {
        if (at(p,k,"[")) nest++; else if (at(p,k,"]")) nest--;
        k++;
    }
    p->i=k; return leaf(p,N_StringLiteral,"value",strv(p->d,pack(p,a,k,2,0,0)),a);
}
static size_t edge_end(const Parser *p,size_t a) {
    size_t j=a+1;
    if (!has(p,a,F_EDGE_BINARY_PREFIX_OPS)) return a;
    if (at(p,j,"INSIDE")||at(p,j,"OUTSIDE")) j++;
    return at(p,j,"EDGE") ? j+1 : a;
}
static V *func(Parser *p,Str id,size_t a,Context ctx) {
    V *n=leaf(p,N_FuncCall,"name",strv(p->d,id),a),*args=array_field(p->d,n,"args");
    expect(p,"(");
    for (;;) {
        p->i=nonl(p,p->i);
        if (take(p,")")) break;
        if (!take(p,",")) add(p->d,args,expr(p,0,ctx));
    }
    return n;
}
static int simple_layer(const Parser *p,size_t i) {
    return i<p->limit && p->t[i].tag==T_ID && !has(p,i,PREFIX_FLAGS) &&
           !at(p,i,"STAMP") && !at(p,i,"CMACRO") && !at(p,i,"FMACRO");
}
static V *nested_booleans(Parser *p,size_t a) {
    size_t i=a,groups=0,close,j;
    V *value;
    if (!at(p,a+3,"(") || !at(p,a+6,"(")) return NULL;
    while (at(p,i,"(") && simple_layer(p,i+1) && (at(p,i+2,"OR") || at(p,i+2,"AND") || at(p,i+2,"XOR"))) {
        groups++; i+=3;
    }
    if (!simple_layer(p,i) || groups>p->limit-i-1) return NULL;
    for (j=1;j<=groups;j++) if (!at(p,i+j,")")) return NULL;
    /* Explicit groups determine association. Respect the caller's nesting
       limit but do not allocate two recursive expression frames per group. */
    for (j=0;j<groups;j++) enter(p);
    p->i=i+1; value=leaf(p,N_LayerRef,"name",strv(p->d,spelling(p,i)),i);
    close=i+1;
    while (i>a) {
        V *left;
        i-=3; p->i=i+2;
        left=leaf(p,N_LayerRef,"name",strv(p->d,spelling(p,i+1)),i+1);
        p->i=++close; value=binary(p,spelling(p,i+2),left,value,i); leave(p);
    }
    return value;
}
static V *prefix(Parser *p,Context ctx) {
    Doc *d=p->d;
    size_t a=p->i,b;
    Str s;
    V *v;
    if (a>=p->limit) syntax(p,"Unexpected token '' in expression");
    s=spelling(p,a);
    switch (p->t[a].tag) {
    case T_NUM: p->i++; return leaf(p,N_NumberLiteral,"value",numv(d,s),a);
    case T_STR: p->i++; return leaf(p,N_StringLiteral,"value",strv(d,s),a);
    case T_ID: break;
    default:
        if (at(p,a,"(")) {
            v=nested_booleans(p,a); if (v) return v;
            p->i++; v=expr(p,0,ctx); p->i=nonl(p,p->i); expect(p,")"); return v;
        }
        if (take(p,"[")) return bracket(p,a,ctx);
        if (take(p,"$")) return leaf(p,N_LayerRef,"name",strv(d,join(d,lit("$"),name(p,0))),a);
        if (take(p,"-")||take(p,"+")||take(p,"!")||take(p,"~")) {
            if (equals(s,"-") && p->i<p->limit && p->t[p->i].tag==T_NUM) {
                s=join(d,s,raw(p,p->i++)); return leaf(p,N_NumberLiteral,"value",numv(d,s),a);
            }
            if (equals(s,"!")) s=lit("NOT");
            if (take(p,"=")) s=join(d,s,lit("="));
            v=expr(p,s.size==2 && s.data[1]=='=' ? 35 : 50,ctx); return unary(p,s,v,a);
        }
        syntax(p,"Unexpected token in expression"); return NULL;
    }
    b=name_end(p,a);
    if (b==a+1 && ctx!=MODIFIER && ctx!=DFM_EXPR && !at(p,b,"=")) {
        size_t end=a; const ManualCommand *m=manual_at(p,a,&end);
        if (m && m->route==M_OPERATION) return generic(p,a,NULL);
    }
    if (b==a+1 && (at(p,a,"CMACRO")||at(p,a,"FMACRO")) && part(p,b)) return macro_invocation(p,1);
    if (b==a+1 && (at(p,a,"INTERNAL")||at(p,a,"EXTERNAL")||at(p,a,"ENCLOSURE")||at(p,a,"INTERACT")) && !can_expr(p,b))
        return leaf(p,N_LayerRef,"name",strv(d,name(p,0)),a);
    if (at(p,nonl(p,b),"=")) return leaf(p,N_LayerRef,"name",strv(d,name(p,0)),a);
    if (b>a+1) {
        const Word *function;
        s=name(p,0);
        function=lookup(s);
        if (at(p,p->i,"(") && (ctx==MODIFIER || p->t[b-1].b.byte==p->t[p->i].a.byte ||
            (function && (function->flags&F_FUNCTION_LIKE_NAMES)))) return func(p,s,a,ctx);
        return leaf(p,N_LayerRef,"name",strv(d,s),a);
    }
    if (ctx!=MODIFIER && select_kind(p,a)) return selection(p,a,NULL,select_kind(p,a));
    if (ctx!=MODIFIER && b==a+1 && has(p,a,F_MEASUREMENT_OPS)) {
        p->i++;
        if (at(p,p->i,"(") && at(p,p->i+1,")")) v=func(p,s,a,ctx);
        else if (comparison(p)) {
            V *cs=list(d),*n;
            while (comparison(p)) add(d,cs,constraint(p));
            v=expr(p,50,ctx);
            n=leaf(p,N_ConstrainedExpr,"expr",unary(p,s,v,a),a); field(n,"constraints",cs); array_field(d,n,"modifiers"); return n;
        } else { v=expr(p,50,ctx); v=unary(p,s,v,a); }
        return comparison(p) ? constrained(p,v,a) : v;
    }
    if (ctx!=MODIFIER && edge_end(p,a)>a) {
        V *l,*r;
        p->i=edge_end(p,a); s=pack(p,a,p->i,1,0,1); l=expr(p,50,ctx); r=expr(p,50,ctx);
        if (at(p,a,"TOUCH") && at(p,p->i,"ENDPOINT") && (at(p,nonl(p,p->i+1),"ALSO") || at(p,nonl(p,p->i+1),"ONLY"))) {
            V *n=operation(p,s,a),*ms=get(n,"modifiers");
            add(d,get(n,"operands"),l); add(d,get(n,"operands"),r);
            add(d,ms,strv(d,lit("ENDPOINT"))); p->i=nonl(p,p->i+1); add(d,ms,strv(d,spelling(p,p->i++)));
            return n;
        }
        return binary(p,s,l,r,a);
    }
    if (ctx!=MODIFIER && b==a+1 && has(p,a,F_PREFIX_BOOLEAN_OPS)) {
        size_t count=0;
        p->i++; v=NULL;
        while (can_expr(p,nonl(p,p->i))) {
            V *arg=expr(p,50,ctx); v=count ? binary(p,s,v,arg,a) : arg; count++;
        }
        return count==0 ? leaf(p,N_LayerRef,"name",strv(d,s),a) : count==1 ? unary(p,s,v,a) : v;
    }
    if (ctx!=MODIFIER && b==a+1 && has(p,a,F_UNARY_OPS)) {
        p->i++;
        if (at(p,a,"NOT") && (at(p,p->i,"INSIDE")||at(p,p->i,"OUTSIDE")||at(p,p->i,"OUT"))) s=append_word(p,s);
        if (at(p,a,"PUSH") && take(p,"MEDIUM")) {
            v=operation(p,s,a); add(d,get(v,"modifiers"),strv(d,lit("MEDIUM"))); add(d,get(v,"operands"),expr(p,50,ctx)); return v;
        }
        v=expr(p,50,ctx);
        if ((at(p,a,"HOLES")||at(p,a,"DONUT")) && (has(p,p->i,F_MODIFIER_STARTERS|F_DRC_MODIFIER)||comparison(p))) {
            V *n=operation(p,s,a); add(d,get(n,"operands"),v); modifiers(p,get(n,"modifiers"),0,0); return n;
        }
        return unary(p,s,v,a);
    }
    if (ctx!=MODIFIER && b==a+1 && has(p,a,F_GENERIC_PREFIX_OPS)) return generic(p,a,NULL);
    if (ctx!=MODIFIER && at(p,a,"STAMP")) {
        V *l,*r=NULL;
        p->i++; l=expr(p,40,ctx); if (take(p,"BY")) r=expr(p,40,ctx);
        return binary(p,s,l,r,a);
    }
    s=name(p,0);
    if (at(p,p->i,"(") && (ctx==MODIFIER || p->t[b-1].b.byte==p->t[p->i].a.byte ||
        (b>a+1 ? (lookup(s) && (lookup(s)->flags&F_FUNCTION_LIKE_NAMES)) : has(p,a,F_FUNCTION_LIKE_NAMES))))
        return func(p,s,a,ctx);
    return leaf(p,N_LayerRef,"name",strv(d,s),a);
}
static V *reordered(Parser *p,V *left,Context ctx,size_t start) {
    size_t i=p->i,depth=0,count=1,k;
    V *args;
    Str op;
    if (!can_expr(p,i)) return NULL;
    for (;i<p->limit;i++) {
        if (p->t[i].tag==T_NL || p->t[i].tag==T_PP || p->t[i].tag==T_AT) return NULL;
        if (at(p,i,"(")) depth++;
        else if (depth && at(p,i,")")) depth--;
        else if (!depth && p->t[i].tag==T_SYM) return NULL;
        if (!depth && p->t[i].tag==T_ID) {
            if (has(p,i,F_PREFIX_BOOLEAN_OPS)) break;
            if (op_start(p,i) || at(p,nonl(p,name_end(p,i)),"=")) return NULL;
        }
    }
    if (i>=p->limit) return NULL;
    args=list(p->d);
    while (p->i<i) { add(p->d,args,expr(p,50,ctx)); count++; }
    if (p->i!=i) syntax(p,"Invalid Boolean operands");
    op=spelling(p,p->i++); for (k=0;k<count-1;k++) left=binary(p,op,left,(V *)svrf_at(args,k),start);
    while (can_expr(p,p->i)) { V *arg=expr(p,35,ctx); left=binary(p,op,left,arg,start); }
    return left;
}
/* Bound the true arm before consuming names: its separator can otherwise be
   mistaken for the colon in a qualified layer name. Double-colon tokens are
   never separators; prefer a separated colon over a tight name component. */
static size_t ternary_colon(const Parser *p,size_t i,int *compact_only) {
    size_t depth=0,separated=0,all=0,fallback=SIZE_MAX;
    int saw_separated=0;
    for (;i<p->limit;i++) {
        if (at(p,i,"(")||at(p,i,"[")) { depth++; continue; }
        if (at(p,i,")")||at(p,i,"]")) { if (!depth) break; depth--; continue; }
        if (depth) continue;
        if (at(p,i,",")||at(p,i,"}")) break;
        if (at(p,i,"?")) { separated++; all++; continue; }
        if (!at(p,i,":")) continue;
        if (fallback==SIZE_MAX) {
            if (all) all--;
            else { fallback=i; if (*compact_only) return i; }
        }
        if (i && i+1<p->limit && p->t[i-1].tag==T_ID && part(p,i+1) &&
            p->t[i-1].b.byte==p->t[i].a.byte && p->t[i].b.byte==p->t[i+1].a.byte) continue;
        saw_separated=1;
        if (!separated) return i;
        separated--;
    }
    if (!saw_separated) *compact_only=1;
    return fallback;
}
V *expr(Parser *p,int rbp,Context ctx) {
    Doc *d=p->d;
    size_t start;
    V *left;
    enter(p);
    p->i=nonl(p,p->i); start=p->i;
    left=prefix(p,ctx);
    for (;;) {
        size_t i=nonl(p,p->i);
        int bp;
        Str op;
        V *right;
        if (i>=p->limit) break;
        bp=p->t[i].word ? p->t[i].word->bp : 0;
        if (has(p,i,F_COMPARISON_SYMBOLS)) bp=5;
        else if (ctx!=MODIFIER && ctx!=DFM_EXPR && at(p,i,"NET") && at(p,nonl(p,i+1),"INTERACT")) bp=30;
        else if (at(p,i,"=")) bp=4;
        else if (at(p,i,"?")) bp=1;
        else if (at(p,i,"^") && ctx==DFM_EXPR) bp=45;
        else if (has(p,i,F_MEASUREMENT_OPS)||at(p,i,"SIZE")||at(p,i,"WITH")||at(p,i,"DONUT")||at(p,i,"HOLES")||
                 (at(p,i,"RECTANGLE") && has(p,i+1,F_COMPARISON_SYMBOLS|F_MODIFIER_STARTERS)) ||
                 ((at(p,i,"CONVEX")||at(p,i,"EXPAND")) && at(p,i+1,"EDGE"))) bp=35;
        else if (at(p,i,"NOT") && has(p,i+1,F_NOT_COMPOUND_OPS)) bp=30;
        if (select_kind(p,i)) bp=select_kind(p,i)==1 ? 35 : 30;
        if (bp<=rbp) {
            V *reorder=rbp<30 && i==p->i && ctx!=MODIFIER && ctx!=DFM_EXPR ? reordered(p,left,ctx,start) : NULL;
            if (reorder) { left=reorder; continue; }
            break;
        }
        p->i=i;
        if (at(p,i,"NET") && at(p,nonl(p,i+1),"INTERACT")) {
            V *n=operation(p,lit("NET INTERACT"),i);
            p->i=nonl(p,nonl(p,i+1)+1);
            add(d,get(n,"operands"),left);
            if (can_expr(p,p->i)) add(d,get(n,"operands"),expr(p,bp,LAYER));
            while (comparison(p)) add(d,get(n,"constraints"),constraint(p));
            left=n; continue;
        }
        if (select_kind(p,i)) { left=selection(p,i,left,select_kind(p,i)); continue; }
        if (comparison(p)) { left=constrained(p,left,start); continue; }
        op=spelling(p,p->i++);
        if (equals(op,"?")) {
            V *result=NULL,*tail=NULL,*condition=left;
            int compact_only=0;
            for (;;) {
                size_t old=p->limit,colon=ternary_colon(p,p->i,&compact_only);
                V *yes,*arms,*ternary;
                if (colon!=SIZE_MAX) p->limit=colon;
                yes=expr(p,0,ctx); p->i=nonl(p,p->i); p->limit=old;
                expect(p,":");
                right=expr(p,1,ctx);
                arms=binary(p,lit(":"),yes,right,i);
                ternary=binary(p,lit("?:"),condition,arms,i);
                if (tail) field(tail,"right",ternary); else result=ternary;
                tail=arms; condition=right; i=nonl(p,p->i);
                if (at(p,i,"?")) p->i=i;
                if (!take(p,"?")) break;
            }
            left=result; continue;
        }
        if (has(p,i,F_MEASUREMENT_OPS)||at(p,i,"HOLES")||at(p,i,"DONUT")) {
            if ((at(p,i,"HOLES")||at(p,i,"DONUT")) && has(p,p->i,F_MODIFIER_STARTERS|F_DRC_MODIFIER)) {
                V *n=operation(p,op,i); add(d,get(n,"operands"),left); modifiers(p,get(n,"modifiers"),0,0); left=n; continue;
            }
            left=unary(p,op,left,start); continue;
        }
        if (at(p,i,"SIZE")||at(p,i,"RECTANGLE")||at(p,i,"EXPAND")||at(p,i,"CONVEX")) {
            left=generic(p,i,left); continue;
        }
        if ((at(p,i,"NOT") && at(p,i+1,"WITH") && at(p,i+2,"EDGE")) ||
            (at(p,i,"WITH") && at(p,i+1,"EDGE") && has(p,i+2,F_COMPARISON_SYMBOLS))) {
            V *cs=list(d);
            p->i=i+(at(p,i,"NOT") ? 3u : 2u); op=pack(p,i,p->i,1,0,1);
            while (comparison(p)) add(d,cs,constraint(p));
            right=can_expr(p,p->i) ? expr(p,35,ctx) : NULL;
            left=binary(p,op,left,right,start);
            if (svrf_count(cs)) {
                left=leaf(p,N_ConstrainedExpr,"expr",left,start);
                field(left,"constraints",cs); array_field(d,left,"modifiers");
            }
            continue;
        }
        if (edge_end(p,i)>i) { p->i=edge_end(p,i); op=pack(p,i,p->i,1,0,1); }
        else if (at(p,i,"NOT") && has(p,p->i,F_NOT_COMPOUND_OPS)) {
            op=append_word(p,op);
            if (equals(op,"NOT ENCLOSE") && take(p,"RECTANGLE")) {
                V *n=operation(p,lit("NOT ENCLOSE RECTANGLE"),i);
                add(d,get(n,"operands"),left);
                while (can_expr(p,p->i) && !has(p,p->i,F_MODIFIER_STARTERS)) add(d,get(n,"operands"),expr(p,50,ctx));
                while (comparison(p)) add(d,get(n,"constraints"),constraint(p));
                if (has(p,p->i,F_MODIFIER_STARTERS)) modifiers(p,get(n,"modifiers"),0,0);
                left=n; continue;
            }
            if (at(p,p->i,"INSIDE")||at(p,p->i,"OUTSIDE")) op=append_word(p,op);
            if (at(p,p->i,"EDGE")) op=append_word(p,op);
        } else if (at(p,i,"WITH") && has(p,p->i,F_WITH_SECONDARY_OPS)) op=append_word(p,op);
        if (has(p,i,F_PREFIX_BOOLEAN_OPS) && !can_expr(p,nonl(p,p->i))) { left=unary(p,op,left,start); continue; }
        right=at(p,i,"WITH") && !can_expr(p,p->i) ? NULL : expr(p,bp,ctx);
        if (has(p,i,F_INFIX_BP) && p->t[i].tag==T_ID && has(p,p->i,F_MODIFIER_STARTERS)) {
            V *n=operation(p,op,start);
            add(d,get(n,"operands"),left); add(d,get(n,"operands"),right); modifiers(p,get(n,"modifiers"),0,0); left=n;
        } else left=binary(p,op,left,right,start);
        if (has(p,i,F_PREFIX_BOOLEAN_OPS)) while (can_expr(p,p->i)) {
            right=expr(p,bp,ctx); left=binary(p,op,left,right,start);
        }
    }
    ((Node *)left)->span=range(p,start,p->i);
    leave(p); return left;
}
