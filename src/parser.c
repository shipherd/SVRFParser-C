#include "internal.h"

static void text_field(Parser *p,V *n,const char *key,Str s) { field(n,key,strv(p->d,s)); }
static V *make(Parser *p,Kind k,size_t a) { return node(p->d,k,range(p,a,p->i)); }
static size_t line_end(const Parser *p,size_t i) {
    while (i<p->limit && p->t[i].tag!=T_NL) i++;
    return i;
}
static V *directive(Parser *p,size_t a,size_t b) {
    V *n=make(p,N_Directive,a),*keys=array_field(p->d,n,"keywords");
    size_t i;
    for (i=a;i<b;i++) if (p->t[i].tag!=T_NL) add(p->d,keys,strv(p->d,spelling(p,i)));
    array_field(p->d,n,"arguments"); return n;
}
static V *include(Parser *p,int pp,int embedded) {
    size_t a=p->i++,end=pp ? line_end(p,p->i) : p->limit;
    V *n=make(p,N_Include,a);
    text_field(p,n,"path",pack(p,p->i,end,0,1,0));
    field(n,"preprocessor",boolv(pp)); field(n,"embedded",boolv(embedded)); p->i=end; return n;
}
static V *comment(Parser *p) {
    size_t a=p->i++,i=1,start,n=0,end;
    Str s=raw(p,a);
    V *out=list(p->d);
    char *buf;
    while (i<s.size && (s.data[i]==' '||s.data[i]=='\t')) i++;
    end=s.size;
    while (end>i && (s.data[end-1]==' '||s.data[end-1]=='\t'||s.data[end-1]=='\f'||s.data[end-1]=='\v')) end--;
    buf=alloc_mem(p->d,end-i+1); start=0;
    while (i<end) {
        if (s.data[i]=='\\' && i+1<end && s.data[i+1]=='^') { buf[n++]='^'; i+=2; }
        else if (s.data[i]=='^' && i+1<end && alpha_((unsigned char)s.data[i+1])) {
            V *ref=make(p,N_VarRef,a);
            size_t j=++i;
            while (i<end && (alpha_((unsigned char)s.data[i])||digit_((unsigned char)s.data[i]))) i++;
            if (n>start) add(p->d,out,strv(p->d,(Str){buf+start,n-start}));
            start=n; text_field(p,ref,"name",sub(s,j,i)); add(p->d,out,ref);
        } else buf[n++]=s.data[i++];
    }
    if (n>start || !svrf_count(out)) add(p->d,out,strv(p->d,(Str){buf+start,n-start}));
    return out;
}
static V *rule(Parser *p,size_t a,size_t brace) {
    V *n=make(p,N_RuleCheckBlock,a),*comments=NULL;
    text_field(p,n,"name",pack(p,a,brace,0,1,1)); p->i=nonl(p,brace+1);
    while (p->i<p->limit && p->t[p->i].tag==T_AT) {
        if (!comments) comments=list(p->d);
        add(p->d,comments,comment(p)); p->i=nonl(p,p->i);
    }
    field(n,"comments",comments);
    field(n,"body",sequence(p,RULE,"}",1));
    if (!at(p,p->i,"#ELSE") && !at(p,p->i,"#ENDIF")) expect(p,"}");
    return n;
}
static void warn(Parser *p,const char *code,Str msg,Span span);
static V *property(Parser *p,size_t a) {
    V *n=make(p,N_PropertyBlock,a),*keys=array_field(p->d,n,"properties");
    int want=1;
    p->i=nonl(p,a+1)+1;
    for (;;) {
        p->i=nonl(p,p->i);
        if (p->i>=p->limit || at(p,p->i,"#ELSE") || at(p,p->i,"#ENDIF") || at(p,nonl(p,name_end(p,p->i)),"=")) break;
        if (p->t[p->i].tag==T_PP) break;
        if (take(p,",")) { want=1; continue; }
        if (!want || !part(p,p->i)) break;
        add(p->d,keys,strv(p->d,name(p,0))); want=0;
    }
    field(n,"body",sequence(p,PROPERTY,"]",1));
    if (!take(p,"]") && !at(p,p->i,"#ELSE") && !at(p,p->i,"#ENDIF"))
        warn(p,"parser.property.unterminated",lit("Expected ']' to close property block"),range(p,p->i,p->i<p->limit ? p->i+1 : p->i));
    return n;
}
static int construct(const V *v) {
    Kind k;
    if (svrf_typeof(v)!=SVRF_NODE) return 0;
    k=((const Node *)v)->kind;
    return k>=N_Define && k<=N_TraceProperty && k!=N_PercGroup && k!=N_PropertyBlock;
}
static int declaration(V *n) {
    if (is_node(n,N_LayerAssignment)) {
        V *e=get(n,"expression"); return is_node(e,N_DRCOp)||is_node(e,N_UnaryOp)||is_node(e,N_BinaryOp);
    }
    if (is_node(n,N_IfDef)||is_node(n,N_IfDefExp)) {
        const char *keys[]={"then_body","else_body"};
        size_t i,j;
        for (i=0;i<2;i++) {
            List *l=(List *)get(n,keys[i]);
            for (j=0;j<l->n;j++) if (declaration(l->items[j])) return 1;
        }
    }
    return is_node(n,N_RuleCheckBlock)||is_node(n,N_LayerDef)||is_node(n,N_VariableDef)||is_node(n,N_DMacro);
}
static void warn(Parser *p,const char *code,Str msg,Span span) {
    int fatal=p->d->options.strict && !p->probe;
    diagnostic(p->d,code,msg,fatal ? SVRF_ERROR : SVRF_WARNING,span);
    if (fatal) longjmp(p->d->failure,SVRF_PARSE_ERROR);
}
static void payload(Parser *outer,V *n,size_t content) {
    Doc *d=outer->d;
    Parser p={0};
    const Token *body=outer->t+content;
    size_t i,bad,nd=d->nd,has_node=0,strong=0,hint=0;
    Temp *mem;
    Mark m=arena_mark(d);
    p.d=d; p.probe=1; p.depth=outer->depth;
    mem=lex(d,body->a,body->b.byte,1,&p.t,&p.n,&bad); p.limit=p.n-1;
    for (i=0;i<p.limit;i++) {
        if (at(&p,i,"{")||at(&p,i,"LAYER")||at(&p,i,"DMACRO")||at(&p,i,"VARIABLE")) { hint=2; break; }
        if (p.t[i].tag==T_PP||at(&p,i,"=")||has(&p,i,F_DIRECTIVE_HEAD|F_TOP_LEVEL_EXPLICIT_HEADS)) hint=1;
    }
    if (hint && (!bad || hint==2)) {
        V *bodylist=sequence(&p,TOP,NULL,0);
        List *l=(List *)bodylist;
        for (i=0;i<l->n;i++) { has_node|=(size_t)construct(l->items[i]); strong|=(size_t)declaration(l->items[i]); }
        if (has_node && ((nd==d->nd && !bad) || strong)) {
            size_t warned=0;
            for (i=0;bad && i<p.limit;i++) if (p.t[i].tag==T_BAD && p.t[i].a.line!=warned) {
                size_t j;
                for (j=nd;j<d->nd;j++) if (d->diag[j].span.begin.byte<=p.t[i].a.byte && d->diag[j].span.end.byte>p.t[i].a.byte) break;
                if (j==d->nd) {
                    diagnostic(d,"parser.encrypted.invalid_token",lit("Invalid token in plaintext payload"),SVRF_WARNING,range(&p,i,i+1));
                    warned=p.t[i].a.line;
                }
            }
            field(n,"body",bodylist);
            text_field(outer,n,"parse_status",lit(d->nd==nd ? "plaintext" : "partial"));
            temp_drop(d,mem);
            if (bad) for (i=nd+1;i<d->nd;i++) {
                size_t j=i; svrf_diagnostic cur=d->diag[i];
                while (j>nd && cur.span.begin.byte<d->diag[j-1].span.begin.byte) { d->diag[j]=d->diag[j-1]; j--; }
                d->diag[j]=cur;
            }
            if (!outer->probe && d->options.strict && nd<d->nd) {
                d->nd=nd+1; d->diag[nd].severity=SVRF_ERROR; longjmp(d->failure,SVRF_PARSE_ERROR);
            }
            return;
        }
    }
    temp_drop(d,mem); d->nd=nd; arena_reset(d,m);
}
static int shared_header(Parser *p,V *body,Kind kind) {
    const V *last;
    size_t i;
    if (svrf_count(body)!=1 || !is_node(last=svrf_at(body,0),kind)) return 0;
    i=p->i;
    while (i && p->t[i-1].tag==T_NL) i--;
    return i && !at(p,i-1,kind==N_PropertyBlock ? "]" : "}");
}
static V *preprocessor(Parser *p,Mode mode) {
    Doc *d=p->d;
    size_t a=p->i++,end=line_end(p,p->i);
    V *n;
    if (at(p,a,"#ENCRYPT")||at(p,a,"#DECRYPT")) {
        size_t ci=p->i;
        n=make(p,N_EncryptedBlock,a); text_field(p,n,"directive",spelling(p,a));
        text_field(p,n,"parse_status",lit("opaque")); array_field(d,n,"body");
        if (ci<p->limit && p->t[ci].tag==T_PAYLOAD) { text_field(p,n,"content",raw(p,ci)); p->i++; }
        else text_field(p,n,"content",lit(""));
        if (take(p,"#ENDCRYPT")) p->i=line_end(p,p->i);
        else warn(p,"parser.encrypted.unterminated",lit("Expected #ENDCRYPT to close block"),range(p,a,a+1));
        if (ci<p->limit && p->t[ci].tag==T_PAYLOAD) payload(p,n,ci);
        if (d->sources && ci<p->limit && p->t[ci].tag==T_PAYLOAD) {
            svrf_location loc=svrf_locate(d,range(p,a,p->i));
            Str src=loc.source;
            size_t first=raw(p,a).size,last;
            if (src.size>=first) {
                last=closing_crypt((const unsigned char *)src.data,first,src.size);
                if (first<last && (src.data[first]=='\r'||src.data[first]=='\n')) {
                    if (src.data[first++]=='\r' && first<last && src.data[first]=='\n') first++;
                }
                if (last<src.size && last>first && (src.data[last-1]=='\r'||src.data[last-1]=='\n')) {
                    if (src.data[--last]=='\n' && last>first && src.data[last-1]=='\r') last--;
                }
                text_field(p,n,"content",sub(src,first,last));
            }
        }
        return n;
    }
    if (at(p,a,"#DEFINE")||at(p,a,"#IFDEF")||at(p,a,"#IFDEF_EXP")||at(p,a,"#IFNDEF")) {
        int def=at(p,a,"#DEFINE"), env=!def && take(p,"$");
        Str id=part(p,p->i) ? name(p,env) : lit("");
        if (env) id=join(d,lit("$"),id);
        n=make(p,def ? N_Define : at(p,a,"#IFDEF_EXP") ? N_IfDefExp : N_IfDef,a); text_field(p,n,"name",id);
        if (p->i<end) text_field(p,n,"value",pack(p,p->i,end,1,0,0));
        p->i=end;
        if (!def) {
            V *yes,*no;
            Kind shell=mode==TOP ? N_RuleCheckBlock : N_PropertyBlock;
            int shared_yes,shared_no=0;
            field(n,"negated",boolv(at(p,a,"#IFNDEF")));
            yes=sequence(p,mode,NULL,1); shared_yes=shared_header(p,yes,shell);
            if (take(p,"#ELSE")) {
                p->i=line_end(p,p->i);
                no=sequence(p,mode,NULL,1); shared_no=shared_header(p,no,shell);
            } else no=list(d);
            expect(p,"#ENDIF"); p->i=line_end(p,p->i);
            field(n,"then_body",yes); field(n,"else_body",no);
            if (shared_yes||shared_no) {
                const char *close=shell==N_PropertyBlock ? "]" : "}";
                size_t next=nonl(p,p->i);
                if (shell==N_PropertyBlock && (at(p,next,"#IFDEF") || at(p,next,"#IFDEF_EXP") || at(p,next,"#IFNDEF") ||
                    at(p,next,"#ENDIF") || at(p,next,"#ELSE"))) return n;
                V *rest=sequence(p,shell==N_PropertyBlock ? PROPERTY : RULE,close,0);
                size_t i,j;
                for (i=0;i<2;i++) if (i ? shared_no : shared_yes) {
                    V *bodylist=get((V *)svrf_at(i ? no : yes,0),"body");
                    for (j=0;j<svrf_count(rest);j++) add(d,bodylist,(V *)svrf_at(rest,j));
                }
                expect(p,close);
            }
        }
        return n;
    }
    if (at(p,a,"#INCLUDE")) { p->i=a; return include(p,1,0); }
    if (at(p,a,"#ENDIF")||at(p,a,"#ELSE")) { p->i=end; return NULL; }
    if ((at(p,a,"#PRAGMA")||at(p,a,"#USING")) && p->i<end && p->t[p->i].tag==T_ID) p->i++;
    n=directive(p,a,p->i);
    if (at(p,a,"#PRAGMA")||at(p,a,"#USING")) {
        while (p->i<end) {
            size_t start=p->i++;
            while (p->i<end && p->t[p->i-1].b.byte==p->t[p->i].a.byte) p->i++;
            add(d,get(n,"arguments"),strv(d,pack(p,start,p->i,0,1,at(p,a,"#USING"))));
        }
    } else while (p->i<end) add(d,get(n,"arguments"),scalar(p));
    return n;
}
static int condition_open(const Parser *p,size_t i) {
    return i<p->limit && p->t[i].tag==T_PP &&
           (at(p,i,"#IFDEF") || at(p,i,"#IFNDEF") || at(p,i,"#IFDEF_EXP"));
}
static size_t ratio_group(const Parser *p,size_t start,size_t depth) {
    const char *close=at(p,start,"[") ? "]" : ")";
    size_t i=start+1;
    if (depth>p->d->options.max_nesting) return start;
    while (i<p->limit) {
        if (at(p,i,close)) return i+1;
        if (at(p,i,"[") || at(p,i,"(")) {
            size_t end=ratio_group(p,i,depth+1);
            if (end==i) return start;
            i=end;
        } else if (at(p,i,"]") || at(p,i,")") || at(p,i,"{") || at(p,i,"}") ||
                   p->t[i].tag==T_PP || p->t[i].tag==T_AT) return start;
        else i++;
    }
    return start;
}
static size_t ratio_piece_end(const Parser *p,size_t a,int names) {
    size_t i=a;
    if (i>=p->limit || !(at(p,a,"[") || at(p,a,"RDB") || at(p,a,"ACCUMULATE") || at(p,a,"BY") ||
        at(p,a,"INSIDE") || (names && (p->t[i].tag==T_ID || p->t[i].tag==T_STR)))) return a;
    while (i<p->limit && p->t[i].tag!=T_NL && p->t[i].tag!=T_PP && p->t[i].tag!=T_AT) {
        if (at(p,i,"[") || at(p,i,"(")) {
            size_t end=ratio_group(p,i,1);
            if (end==i) return a;
            i=end; continue;
        }
        if (at(p,i,"]") || at(p,i,")") || at(p,i,"{") || at(p,i,"}") || at(p,i,"=")) break;
        if (p->t[i].tag==T_ID) {
            int option=at(p,i,"RDB") || at(p,i,"ONLY") || at(p,i,"MAG") || at(p,i,"BY") || at(p,i,"DETAILED") ||
                at(p,i,"MAXIMUM") || at(p,i,"ACCUMULATE") ||
                (at(p,i,"INSIDE") && at(p,i+1,"OF") && at(p,i+2,"LAYER")) ||
                (i>a && ((at(p,i,"OF") && at(p,i-1,"INSIDE")) || (at(p,i,"NET") && at(p,i-1,"BY")))) ||
                (at(p,i,"LAYER") && i>a && (at(p,i-1,"BY") || at(p,i-1,"OF")));
            if (at(p,nonl(p,name_end(p,i)),"=") || rule_brace(p,i)!=SIZE_MAX) break;
            if (!option && (at(p,i,"DVPARAMS") || at(p,i,"NET") || at(p,i,"INSIDE") || starts_line(p,i) || op_start(p,i))) break;
            if (!option && (has(p,i,F_INFIX_BP) || at(p,i,"NOT") || at(p,i,"WITH"))) return a;
        }
        i++;
    }
    return i;
}
static int ratio_conditional(const Parser *p,size_t start,int names) {
    size_t i=start,depth=0;
    int seen=0;
    while (i<p->limit) {
        if (condition_open(p,i) || at(p,i,"#ELSE") || at(p,i,"#ENDIF")) {
            if (condition_open(p,i)) depth++;
            else if (at(p,i,"#ENDIF") && --depth==0) return seen;
            i=line_end(p,i);
        } else {
            size_t end=ratio_piece_end(p,i,names);
            if (end==i) return 0;
            seen=1; i=end;
        }
        i=nonl(p,i);
    }
    return 0;
}
static void attach_ratio_tail(Parser *p,V *op) {
    size_t i,j;
    int names=0;
    V *mods=get(op,"modifiers");
    if (!condition_open(p,nonl(p,p->i))) return;
    for (j=0;j<svrf_count(mods);j++) {
        Str m=svrf_text(svrf_at(mods,j));
        if (equals(m,"RDB") || equals(m,"ACCUMULATE")) names=1;
    }
    while ((i=nonl(p,p->i))<p->limit) {
        V *clause;
        if (condition_open(p,i)) {
            if (!ratio_conditional(p,i,names)) break;
            p->i=i; clause=preprocessor(p,RATIO_CLAUSE);
            ((Node *)clause)->span=range(p,i,p->i);
        } else {
            size_t end=ratio_piece_end(p,i,names);
            if (end==i) break;
            for (j=i;j<end;j++) if (at(p,j,"RDB") || at(p,j,"ACCUMULATE")) names=1;
            p->i=end; clause=operation_clause(p,i,end);
        }
        add(p->d,mods,clause); ((Node *)op)->span.end=((Node *)clause)->span.end;
    }
}
static V *signed_scalar(Parser *p) {
    if (at(p,p->i,"-")||at(p,p->i,"+")) {
        V *v=expr(p,50,SCALAR); return is_node(v,N_NumberLiteral) ? get(v,"value") : v;
    }
    return scalar(p);
}
static V *group_text(Parser *p) {
    size_t a=p->i++,len=0,i=a;
    int prev_open=0;
    size_t end=p->i,depth=1;
    char *buf;
    while (end<p->limit && depth) {
        if (at(p,end,"[")||at(p,end,"(")) depth++;
        else if (at(p,end,"]")||at(p,end,")")) depth--;
        end++;
    }
    /* Canonical delimited clauses join words with spaces except for empty
       delimiters. String and identifier tokens contribute their parsed value. */
    { size_t cap=0,k;
      for (k=a;k<end;k++) {
          size_t n=p->t[k].word ? strlen(p->t[k].word->text) : raw(p,k).size;
          if (n>=SIZE_MAX-cap) longjmp(p->d->failure,SVRF_NO_MEMORY);
          cap+=n+1;
      }
      buf=alloc_mem(p->d,cap); }
    for (;i<end;i++) {
        Str s;
        if (p->t[i].tag==T_NL) continue;
        s=spelling(p,i);
        if (len && !(prev_open && (at(p,i,"]")||at(p,i,")")))) buf[len++]=' ';
        memcpy(buf+len,s.data,s.size); len+=s.size; prev_open=at(p,i,"[")||at(p,i,"(");
    }
    p->i=end; return strv(p->d,(Str){buf,len});
}
static void device_layers(Parser *p,V *layers) {
    do { add(p->d,layers,strv(p->d,name(p,0))); }
    while (part(p,p->i) && !device_option(p,p->i) && !at(p,p->i,"CMACRO"));
}
static V *swap_pins(Parser *p,const char *close) {
    V *pins=list(p->d);
    add(p->d,pins,strv(p->d,name(p,0))); add(p->d,pins,strv(p->d,name(p,0)));
    while (!take(p,close)) add(p->d,pins,strv(p->d,name(p,0)));
    return pins;
}
static V *device(Parser *p,size_t a) {
    Doc *d=p->d;
    V *n=make(p,N_Device,a),*pins=array_field(d,n,"pins"),*aux=array_field(d,n,"aux_layers");
    V *args=array_field(d,n,"cmacro_args"),*options=array_field(d,n,"netlist_options");
    V *text_layers=array_field(d,n,"text_property_layers");
    V *swaps=array_field(d,n,"swap_lists");
    int in_macro=0;
    if (p->i<p->limit && (p->t[p->i].tag==T_ID || p->t[p->i].tag==T_STR)) {
        Str first=name(p,0);
        if (take(p,"(")) { text_field(p,n,"device_type",first); text_field(p,n,"device_name",name(p,0)); expect(p,")"); }
        else text_field(p,n,"device_name",first);
    }
    text_field(p,n,"seed_layer",part(p,p->i) ? name(p,0) : lit(""));
    while (p->i<p->limit) {
        if (p->t[p->i].tag==T_NL) { p->i=nonl(p,p->i); continue; }
        if (device_option(p,p->i) && take(p,"BY")) { text_field(p,n,"connection_mode",spelling(p,p->i++)); in_macro=0; }
        else if (device_option(p,p->i) && take(p,"TEXT")) {
            int model=at(p,p->i,"MODEL"); p->i+=2; in_macro=0;
            if (model) text_field(p,n,"text_model_layer",name(p,0));
            else device_layers(p,text_layers);
        }
        else if (take(p,"TEMPLATE")) { text_field(p,n,"template",name(p,1)); in_macro=0; }
        else if (take(p,"SIGNATURE")) {
            V *value=NULL,*layers=list(d);
            if (!take(p,"?")) {
                if (p->i>=p->limit || p->t[p->i].tag!=T_STR) syntax(p,"Expected a signature string or '?'");
                value=strv(d,spelling(p,p->i++));
            }
            device_layers(p,layers); field(n,"signature",pair(d,value,layers)); in_macro=0;
        }
        else if (!in_macro && take(p,"(")) {
            if (at(p,p->i,"[")) {
                V *group=list(d);
                while (take(p,"[")) add(d,group,swap_pins(p,"]"));
                expect(p,")"); add(d,swaps,group);
            } else add(d,swaps,swap_pins(p,")"));
        }
        else if (take(p,"CMACRO")) { text_field(p,n,"cmacro",name(p,0)); in_macro=1; }
        else if (at(p,p->i,"NETLIST") && (at(p,p->i+1,"ELEMENT")||at(p,p->i+1,"MODEL"))) {
            V *key,*value;
            p->i++; key=strv(d,spelling(p,p->i++)); value=strv(d,name(p,1)); add(d,options,pair(d,key,value)); in_macro=0;
        } else if (in_macro) add(d,args,signed_scalar(p));
        else if (at(p,p->i,"[")) add(d,aux,scalar(p));
        else if (take(p,"<")) { add(d,aux,strv(d,name(p,0))); take(p,">"); }
        else {
            V *pin=strv(d,name(p,0)),*role=NULL;
            if (at(p,p->i,"(") && part(p,p->i+1) && at(p,nonl(p,name_end(p,p->i+1)),")")) {
                p->i++; role=strv(d,name(p,0)); p->i=nonl(p,p->i); expect(p,")");
            }
            add(d,pins,pair(d,pin,role));
        }
    }
    return n;
}
V *macro_invocation(Parser *p,int inline_call) {
    Doc *d=p->d;
    size_t a=p->i++;
    int f=at(p,a,"FMACRO");
    size_t prev=a;
    while (prev && p->t[prev-1].tag==T_NL) prev--;
    int assignment_rhs=prev && at(p,prev-1,"=");
    V *n=make(p,N_MacroCall,a),*args=array_field(d,n,"arguments");
    text_field(p,n,"kind",spelling(p,a)); text_field(p,n,"name",name(p,0));
    size_t arity=SIZE_MAX;
    if (!f && inline_call) {
        MacroArity *m;
        for (m=p->arities;m;m=m->next) if (equal(m->name,svrf_text(get(n,"name")))) { arity=m->count; break; }
    }
    if (f && !take(p,"(")) syntax(p,"FMACRO requires a parenthesized argument list");
    while (p->i<p->limit && !(f && at(p,p->i,")"))) {
        if (f && (take(p,",")||p->t[p->i].tag==T_NL)) { p->i=nonl(p,p->i); continue; }
        if (!f && inline_call && ((!assignment_rhs && svrf_count(args)==arity) || ((arity==SIZE_MAX ? svrf_count(args)>0 : svrf_count(args)>=arity) &&
            has(p,p->i,F_INFIX_BP|F_ARITHMETIC_BP|F_COMPARISON_SYMBOLS)) || p->t[p->i].tag==T_NL || at(p,p->i,")") || at(p,p->i,"]") ||
            at(p,p->i,"DVPARAMS") || at(p,p->i,"RDB") || at(p,p->i,"SELECTED") || at(p,p->i,"INVALID"))) break;
        if (p->t[p->i].tag==T_ID) {
            size_t b=p->i; Str id=name(p,0);
            V *ref=node(d,N_LayerRef,range(p,b,p->i)); text_field(p,ref,"name",id); add(d,args,ref);
        } else add(d,args,expr(p,50,SCALAR));
    }
    if (f) expect(p,")");
    ((Node *)n)->span=range(p,a,p->i); return n;
}
static V *map_integer(Parser *p) {
    size_t i; Str s=raw(p,p->i);
    if (p->i>=p->limit || p->t[p->i].tag!=T_NUM) syntax(p,"Expected NUMBER");
    for (i=0;i<s.size;i++) if (!digit_((unsigned char)s.data[i])) syntax(p,"Expected a non-negative layer number");
    p->i++; return numv(p->d,s);
}
static V *map_selector(Parser *p) {
    V *items;
    if (!has(p,p->i,F_COMPARISON_SYMBOLS)) return map_integer(p);
    items=list(p->d);
    while (has(p,p->i,F_COMPARISON_SYMBOLS)) {
        size_t a=p->i++; V *val=map_integer(p),*number=make(p,N_NumberLiteral,a+1),*c=make(p,N_Constraint,a);
        field(number,"value",val); field(c,"value",number); text_field(p,c,"op",spelling(p,a)); add(p->d,items,c);
    }
    return items;
}
static V *connect_statement(Parser *p,size_t a) {
    Doc *d=p->d; V *n=make(p,N_Connect,a),*layers=array_field(d,n,"layers");
    field(n,"soft",boolv(at(p,a,"SCONNECT"))); field(n,"abut_also",boolv(0));
    for (;;) {
        Parser look;
        size_t i,j;
        int by,link,abut;
        statement_lookahead(p,&look); i=nonl(&look,p->i);
        if (i>=look.limit) break;
        by=at(&look,i,"BY"); link=at(&look,i,"LINK"); abut=at(&look,i,"ABUT");
        if (i>=p->limit && (!(by||link||abut) || starts_line(&look,i))) break;
        claim_token(p,&look,i); p->i=i;
        if (!(by||link||abut)) { add(d,layers,strv(d,name(p,0))); continue; }
        statement_lookahead(p,&look); j=nonl(&look,i+1);
        if (!part(&look,j) || (j>i+1 && starts_line(&look,j)) || (abut && !at(&look,j,"ALSO")))
            syntax(p,abut ? "Expected ALSO after ABUT" : "Expected a name");
        claim_token(p,&look,j); p->i=j;
        if (abut) { p->i++; field(n,"abut_also",boolv(1)); }
        else text_field(p,n,by ? "via_layer" : "link_name",name(p,0));
    }
    return n;
}
static V *simple(Parser *p,Mode mode,size_t a) {
    Doc *d=p->d;
    V *n,*v;
    size_t j=nonl(p,name_end(p,a)),i;
    int assign=at(p,j,"="),fixed=(at(p,a,"LAYER") && at(p,a+1,"RESOLUTION")) ||
                                 (at(p,a,"SNAP") && at(p,a+1,"OFFGRID"));
    if (assign) {
        n=make(p,N_LayerAssignment,a); text_field(p,n,"name",name(p,0)); p->i=nonl(p,j+1);
        if (p->i<p->limit) field(n,"expression",expr(p,0,mode==PROPERTY ? SCALAR : LAYER));
        else warn(p,"parser.assignment.empty",join(d,lit("Empty assignment for "),svrf_text(get(n,"name"))),range(p,a,a+1));
        return n;
    }
    if (p->t[a].tag==T_ID && name_end(p,a)>a+1) return expr(p,0,mode==PROPERTY ? SCALAR : LAYER);
    if (mode!=PROPERTY) {
        size_t end=a; const ManualCommand *m=manual_at(p,a,&end);
        if (m && m->route==M_OPERATION) return expr(p,0,LAYER);
    }
    if (at(p,a,"INCLUDE")) return include(p,0,0);
    p->i++;
    if (mode==TOP && at(p,a,"LAYER") && !fixed) {
        if (take(p,"MAP")) {
            int textmap;
            n=make(p,N_LayerMap,a);
            field(n,"gds_num",map_selector(p)); textmap=take(p,"TEXTTYPE");
            if (!textmap) expect(p,"DATATYPE");
            text_field(p,n,"map_type",lit(textmap ? "TEXTTYPE" : "DATATYPE"));
            field(n,"type_num",map_selector(p)); field(n,"internal_num",map_integer(p));
            if (textmap && p->i<p->limit && p->t[p->i].tag==T_NUM) field(n,"target_texttype",map_integer(p));
            if (p->i<p->limit && p->t[p->i].tag==T_NUM && rule_brace(p,p->i)==SIZE_MAX) syntax(p,"Unexpected extra LAYER MAP target");
            return n;
        }
        n=make(p,N_LayerDef,a); text_field(p,n,"name",name(p,0)); v=array_field(d,n,"numbers");
        while (part(p,p->i)) add(d,v,scalar(p));
        return n;
    }
    if (at(p,a,"VARIABLE")) {
        int env;
        n=make(p,N_VariableDef,a); text_field(p,n,"name",name(p,0)); v=array_field(d,n,"values");
        env=take(p,"ENVIRONMENT"); field(n,"environment",boolv(env));
        while (!env && p->i<p->limit) {
            if (at(p,p->i,"INCLUDE")) add(d,v,include(p,0,1));
            else add(d,v,expr(p,0,SCALAR));
        }
        return n;
    }
    if (mode==TOP && (at(p,a,"SCONNECT")||at(p,a,"CONNECT"))) return connect_statement(p,a);
    if (at(p,a,"GROUP")||at(p,a,"TRACE")) {
        int group=at(p,a,"GROUP");
        n=make(p,group ? N_Group : N_TraceProperty,a); if (!group) expect(p,"PROPERTY");
        i=p->i; { Str id=name(p,0);
            if (!group && take(p,"(")) { i=p->i-1; while (p->i<p->limit && !take(p,")")) p->i++; id=join(d,id,pack(p,i,p->i,0,0,0)); }
            text_field(p,n,group ? "name" : "device",id);
        }
        v=array_field(d,n,group ? "members" : "args"); while (p->i<p->limit) add(d,v,scalar(p)); return n;
    }
    if (at(p,a,"ATTACH")) {
        n=make(p,N_Attach,a);
        text_field(p,n,"layer",p->i<p->limit ? name(p,0) : lit(""));
        text_field(p,n,"net",p->i<p->limit ? name(p,0) : lit("")); return n;
    }
    if (at(p,a,"CMACRO")||at(p,a,"FMACRO")) { p->i=a; return macro_invocation(p,0); }
    if (at(p,a,"DEVICE") && !at(p,a+1,"LAYER")) return device(p,a);
    if (fixed || (has(p,a,F_DIRECTIVE_HEAD) && !has(p,a,PREFIX_FLAGS) && !(mode!=TOP && (at(p,a,"LAYER")||at(p,a,"CONNECT")||at(p,a,"SCONNECT")))) ||
        (at(p,a,"FLATTEN") && (at(p,a+1,"CELL")||at(p,a+1,"INSIDE"))) || has(p,a,F_SIMPLE_KEYWORD_DIRECTIVES) || at(p,a,"RDB") ||
        at(p,a,"POLYGON")||at(p,a,"TVF")||at(p,a,"DVPARAMS")||at(p,a,"ACTION")||at(p,a,"ANCHOR")) {
        if (fixed) p->i++;
        else if (!at(p,a,"POLYGON") && !at(p,a,"RDB") && !has(p,a,F_SIMPLE_KEYWORD_DIRECTIVES)) {
            while (has(p,p->i,F_DIRECTIVE_SECONDARY_WORDS)) p->i++;
        }
        n=directive(p,a,p->i); v=get(n,"arguments");
        while (p->i<p->limit) {
            if (p->t[p->i].tag==T_NL) { p->i++; continue; }
            add(d,v,(fixed||at(p,a,"POLYGON")) ? signed_scalar(p) : at(p,p->i,"[") ? group_text(p) : scalar(p));
        }
        return n;
    }
    p->i=a;
    if (mode==TOP && can_expr(p,a)) {
        int recognized=part(p,a) && nonl(p,a+1)>=p->limit;
        for (i=a;!recognized && i<p->limit && p->t[i].tag!=T_AT && p->t[i].tag!=T_PP;i++) {
            if (at(p,i,"]")||at(p,i,"}")) break;
            if (has(p,i,F_ARITHMETIC_BP|F_COMPARISON_SYMBOLS|PREFIX_FLAGS) || (i>a && has(p,i,F_INFIX_BP)) ||
                at(p,i,"?")||at(p,i,":")||at(p,i,"=")) recognized=1;
        }
        if (recognized) return expr(p,0,LAYER);
    }
    if (mode==TOP || !can_expr(p,a)) {
        Str skipped=pack(p,a,p->limit,1,0,0),shortened=sub(skipped,0,skipped.size<80 ? skipped.size : 80);
        Str msg=join(d,lit("Skipped unrecognized content: "),shortened);
        char prefix[100];
        int len=snprintf(prefix,sizeof(prefix),"L%zu:%zu: ",p->t[a].a.line,p->t[a].a.column);
        warn(p,"parser.unrecognized_statement",msg,range(p,a,a+1));
        p->i=p->limit; n=make(p,N_ErrorNode,a);
        text_field(p,n,"message",join(d,(Str){prefix,(size_t)len},msg)); text_field(p,n,"skipped_text",skipped); return n;
    }
    return expr(p,0,mode==PROPERTY ? SCALAR : LAYER);
}
static V *if_block(Parser *p,Mode mode) {
    V *body;
    p->i=nonl(p,p->i); expect(p,"{"); body=sequence(p,mode,"}",0); expect(p,"}"); return body;
}
static V *simple_unit(Parser *p,Mode mode,size_t a,int expression) {
    StatementWindow previous=p->window;
    size_t ceiling=p->limit,end=unit_end(p,a,mode,expression);
    V *n;
    p->limit=end>a ? end : a+1;
    p->window=(StatementWindow){p->limit,ceiling,0,mode,expression};
    n=simple(p,mode,a);
    p->window=previous; p->limit=ceiling;
    return n;
}
static void dictionary_group(Parser *p) {
    const char *close=at(p,p->i,"[") ? "]" : ")";
    enter(p); p->i++;
    while (p->i<p->limit && !at(p,p->i,close)) {
        if (at(p,p->i,"(") || at(p,p->i,"[")) dictionary_group(p);
        else if (at(p,p->i,"]") || at(p,p->i,")") || at(p,p->i,"{") || at(p,p->i,"}") || p->t[p->i].tag==T_PP)
            syntax(p,"Mismatched directive argument delimiter");
        else p->i++;
    }
    expect(p,close); leave(p);
}
static V *dictionary_directive(Parser *p,size_t a,const ManualCommand *m,size_t end) {
    Doc *d=p->d; V *n=directive(p,a,end),*args=get(n,"arguments");
    p->i=end;
    for (;;) {
        size_t i=nonl(p,p->i),ignored=i; int option=0;
        if (i>=p->limit || p->t[i].tag==T_PP || p->t[i].tag==T_AT ||
            at(p,i,"}") || at(p,i,"]") || at(p,i,")") || at(p,i,"{")) break;
        if (part(p,i) && (at(p,name_end(p,i),"=") || rule_brace(p,i)!=SIZE_MAX)) break;
        if (!strcmp(m->name,"DFM DEFAULTS") && part(p,i))
            option=defaults_match(args,spelling(p,i),p->t[i].tag==T_STR,1);
        if (p->t[i].tag==T_ID) {
            option=option || (m->forms && manual_option(m,args,spelling(p,i)));
            if (!option && (manual_at(p,i,&ignored) || starts_line(p,i))) break;
        }
        if (i!=p->i && !option && svrf_count(args)>=m->min_args) break;
        p->i=i;
        if (at(p,i,"(") || at(p,i,"[")) { dictionary_group(p); add(d,args,operation_clause(p,i,p->i)); }
        else add(d,args,scalar(p));
    }
    if (m->route==M_CLOSED && has(p,a,F_DIRECTIVE_HEAD)) {
        V *old_keys=get(n,"keywords"),*keys=list(d),*tail=list(d);
        size_t nk=svrf_count(old_keys),i; int in_head=1;
        for (i=0;i<nk+svrf_count(args);i++) {
            V *v=(V *)(i<nk ? svrf_at(old_keys,i) : svrf_at(args,i-nk));
            const Word *w=lookup(svrf_text(v));
            if (i && (!w || !(w->flags&F_DIRECTIVE_SECONDARY_WORDS) ||
                      (svrf_typeof(v)==SVRF_STRING && ((const Atom *)v)->quoted))) in_head=0;
            add(d,in_head ? keys : tail,v);
        }
        if (svrf_count(keys)>=nk) { field(n,"keywords",keys); field(n,"arguments",tail); }
    }
    return n;
}
static V *statement(Parser *p,Mode mode,size_t a) {
    Doc *d=p->d;
    size_t brace,old=p->limit;
    V *n;
    if ((mode==TOP || mode==MACRO) && p->t[a].tag==T_ID && !at(p,name_end(p,a),"=") && rule_brace(p,a)==SIZE_MAX) {
        size_t end=a; const ManualCommand *cmd=manual_at(p,a,&end);
        if (cmd && (cmd->route==M_CLOSED || cmd->route==M_STATEMENT)) return dictionary_directive(p,a,cmd,end);
    }
    if (at(p,a,"TVF") && at(p,nonl(p,a+1),"FUNCTION")) {
        V *args;
        p->i=nonl(p,a+1)+1; n=directive(p,a,p->i); args=get(n,"arguments"); p->i=nonl(p,p->i);
        if (at(p,p->i,"EDGE")||at(p,p->i,"ERROR")) add(d,args,strv(d,spelling(p,p->i++)));
        p->i=nonl(p,p->i); add(d,args,strv(d,name(p,1))); p->i=nonl(p,p->i);
        if (p->i>=p->limit || p->t[p->i].tag!=T_TVF) syntax(p,"Expected [/* TVF script */]");
        add(d,args,strv(d,raw(p,p->i++))); return n;
    }
    if (p->t[a].tag==T_PP) return preprocessor(p,mode);
    if (mode==RATIO_CLAUSE || ((mode==MACRO || mode==RULE) && at(p,a,"RDB"))) {
        size_t end=ratio_piece_end(p,a,1);
        if (end>a) { p->i=end; return operation_clause(p,a,end); }
    }
    if (mode==MACRO && at(p,a,"<") && part(p,a+1) && at(p,name_end(p,a+1),">")) {
        V *layers;
        n=make(p,N_DeviceAuxLayers,a); layers=array_field(d,n,"layers");
        do {
            p->i++; add(d,layers,strv(d,name(p,0))); p->i++;
            size_t next=nonl(p,p->i);
            if (!at(p,next,"<") || !part(p,next+1) || !at(p,name_end(p,next+1),">")) break;
            p->i=next;
        } while (1);
        return n;
    }
    if (mode==PROPERTY && (at(p,a,",") || at(p,a,"PROPERTY") || (at(p,a,"HIDDEN") && at(p,a+1,"PROPERTY")))) {
        V *names;
        p->i+=at(p,a,"HIDDEN") ? 2 : 1; n=make(p,N_PropertyDeclaration,a);
        text_field(p,n,"keyword",pack(p,a,p->i,1,0,1)); names=array_field(d,n,"properties");
        do { p->i=nonl(p,p->i); add(d,names,strv(d,name(p,0))); } while (take(p,","));
        return n;
    }
    if (p->t[a].tag==T_AT) { p->i++; return NULL; }
    if (mode==DFM_FILL || mode==DFM_MAT || mode==PERC) return domain_statement(p,mode);
    if (p->t[a].tag==T_ID && name_end(p,a)>a+1) {
        brace=rule_brace(p,a); if (brace!=SIZE_MAX) return rule(p,a,brace);
        return simple_unit(p,mode,a,1);
    }
    if (at(p,a,"DFM") && at(p,nonl(p,a+1),"SPEC")) {
        size_t k=nonl(p,nonl(p,a+1)+1);
        if (at(p,k,"VIA") || at(p,k,"SVRF")) return named_dfm_spec(p);
    }
    if (at(p,a,"DFM") && at(p,a+1,"SPEC") && (at(p,a+2,"FILL")||at(p,a+2,"OPTIMIZE")||at(p,a+2,"SPACE")))
        return domain_header(p,0);
    if (mode==TOP && at(p,a,"PERC") && at(p,a+1,"LOAD")) return domain_header(p,1);
    if (at(p,a,"}")||at(p,a,"]")||at(p,a,")")) {
        if (d->options.strict && !p->probe) syntax(p,"Unexpected closing delimiter");
        p->i++; return NULL;
    }
    if (at(p,a,"[") && at(p,nonl(p,a+1),"PROPERTY")) return property(p,a);
    if (at(p,a,"DMACRO")) {
        V *params;
        p->i++; n=make(p,N_DMacro,a); text_field(p,n,"name",name(p,0)); params=array_field(d,n,"params");
        while (part(p,p->i)) add(d,params,strv(d,name(p,0)));
        MacroArity *m=alloc_mem(d,sizeof(*m));
        *m=(MacroArity){p->arities,svrf_text(get(n,"name")),svrf_count(params)};
        for (MacroArity *old_sig=m->next;old_sig;old_sig=old_sig->next) if (equal(m->name,old_sig->name)) {
            if (m->count!=old_sig->count) m->count=SIZE_MAX;
            break;
        }
        p->arities=m;
        field(n,"body",if_block(p,MACRO)); return n;
    }
    if ((mode==MACRO || mode==PROPERTY) && take(p,"IF")) {
        V *branches;
        n=make(p,N_IfExpr,a); field(n,"condition",expr(p,0,SCALAR)); field(n,"then_body",if_block(p,mode));
        branches=array_field(d,n,"elseifs"); array_field(d,n,"else_body"); p->i=nonl(p,p->i);
        while (take(p,"ELSE")) {
            p->i=nonl(p,p->i);
            if (take(p,"IF")) {
                V *cond=expr(p,0,SCALAR); add(d,branches,pair(d,cond,if_block(p,mode))); p->i=nonl(p,p->i);
            } else { field(n,"else_body",if_block(p,mode)); break; }
        }
        return n;
    }
    brace=rule_brace(p,a);
    if (brace!=SIZE_MAX) return rule(p,a,brace);
    n=simple_unit(p,mode,a,at(p,nonl(p,name_end(p,a)),"=")||
        (has(p,a,PREFIX_FLAGS) && (!at(p,a,"DEVICE")||at(p,a+1,"LAYER")))||at(p,a,"VARIABLE"));
    if (n) {
        size_t j=nonl(p,p->i);
        V *op=is_node(n,N_LayerAssignment) ? get(n,"expression") : n;
        if (is_node(op,N_DRCOp) && equals(svrf_text(get(op,"op")),"DFM MAT")) field(op,"modifiers",sequence(p,DFM_MAT,NULL,1));
        if (at(p,j,"INCLUDE")) {
            V *dest=NULL;
            if (is_node(n,N_VariableDef) && !svrf_boolean(get(n,"environment"))) dest=get(n,"values");
            if (is_node(n,N_Directive) && ((at(p,a,"DRC") &&
                ((at(p,a+1,"RESULTS")&&at(p,a+2,"DATABASE"))||(at(p,a+1,"SUMMARY")&&at(p,a+2,"REPORT")))) ||
                ((at(p,a,"LAYOUT")||at(p,a,"SOURCE")) && (at(p,a+1,"PRIMARY")||at(p,a+1,"PATH"))))) dest=get(n,"arguments");
            if (dest && !svrf_count(dest)) {
                V *inc;
                p->i=j; p->limit=unit_end(p,j,TOP,0); inc=include(p,0,1); ((Node *)inc)->span=range(p,j,p->i);
                p->limit=old; add(d,dest,inc);
            }
        }
    }
    return n;
}
static V *recovering_statement(Parser *p,Mode mode,size_t a) {
    Handler h,*parent=p->handler;
    StatementWindow window=p->window;
    size_t depth=p->depth,limit=p->limit;
    V *n;
    p->handler=&h;
    if (setjmp(h.jump)==0) {
        V *op;
        n=statement(p,mode,a); op=is_node(n,N_LayerAssignment) ? get(n,"expression") : n;
        if (is_node(op,N_DRCOp) && equals(svrf_text(get(op,"op")),"NET AREA RATIO")) attach_ratio_tail(p,op);
    }
    else {
        size_t end,next;
        Str tag,boundary,msg;
        svrf_diagnostic *diag=p->d->diag+p->d->nd-1;
        char pos[100];
        size_t claimed=p->window.ceiling==limit ? p->window.claimed : 0;
        if (claimed && p->i>claimed && p->i<=limit) claimed=p->i;
        p->limit=limit; p->depth=depth; p->window=window;
        end=unit_end(p,a,mode,0); if (end<=a) end=a+1;
        if (claimed>end && claimed<=limit) end=claimed;
        next=nonl(p,end);
        if (at(p,nonl(p,name_end(p,a)),"=")) tag=lit("assignment");
        else if (has(p,a,F_TOP_LEVEL_EXPLICIT_HEADS) || (at(p,a,"DFM") && at(p,a+1,"SPEC")) ||
                 (at(p,a,"PERC") && at(p,a+1,"LOAD"))) tag=join(p->d,lit("statement_head:"),spelling(p,a));
        else tag=lit(mode==DFM_FILL || mode==DFM_MAT ? "unknown" : "expression_statement");
        if (next>=limit) boundary=lit("eof");
        else if (at(p,next,"}")||at(p,next,"]")||at(p,next,")"))
            boundary=join(p->d,lit(mode==TOP ? "closing_delimiter:" : "stop_symbol:"),spelling(p,next));
        else boundary=join(p->d,lit("next_statement:"),spelling(p,next));
        msg=join(p->d,diag->message,lit(" [")); msg=join(p->d,msg,tag); msg=join(p->d,msg,lit(" -> "));
        diag->message=join(p->d,join(p->d,msg,boundary),lit("]"));
        snprintf(pos,sizeof(pos),"L%zu:%zu: ",diag->span.begin.line,diag->span.begin.column);
        if (p->i<end) p->i=end;
        n=make(p,N_ErrorNode,a); text_field(p,n,"message",join(p->d,lit(pos),diag->message));
        text_field(p,n,"skipped_text",pack(p,a,end,PACK_SKIPPED,0,0));
    }
    p->handler=parent;
    if (n) ((Node *)n)->span=range(p,a,p->i);
    return n;
}
static int deferred(V *v,V *body) {
    size_t i;
    int found=0;
    if (is_node(v,N_PropertyBlock)) {
        if (svrf_count(get(v,"body"))) return 0;
        if (body) field(v,"body",body);
        return 1;
    }
    if (!is_node(v,N_IfDef) && !is_node(v,N_IfDefExp)) return 0;
    for (i=0;i<2;i++) {
        V *branch=get(v,i ? "else_body" : "then_body");
        if (!svrf_count(branch)) continue;
        if (svrf_count(branch)!=1 || !is_node(svrf_at(branch,0),N_PropertyBlock) || svrf_count(svrf_field(svrf_at(branch,0),"body"))) return 0;
        found=1;
    }
    if (found && body) for (i=0;i<2;i++) {
        V *block=(V *)svrf_at(get(v,i ? "else_body" : "then_body"),0); if (block) field(block,"body",body);
    }
    return found;
}
V *sequence(Parser *p,Mode mode,const char *close,int branch) {
    V *out=list(p->d);
    V *pending=NULL;
    size_t body_start=0;
    int pending_fill=0;
    enter(p);
    while ((p->i=nonl(p,p->i))<p->limit) {
        size_t a=p->i;
        V *n;
        if (pending && at(p,a,"]")) {
            List *l=(List *)out;
            V *rest=list(p->d);
            size_t i;
            for (i=body_start;i<l->n;i++) add(p->d,rest,l->items[i]);
            l->n=body_start;
            for (i=0;i<svrf_count(pending);i++) deferred((V *)svrf_at(pending,i),rest);
            pending=NULL; p->i++; continue;
        }
        if ((close && at(p,a,close)) || (branch && (at(p,a,"#ELSE")||at(p,a,"#ENDIF")))) break;
        if (mode==PROPERTY && at(p,a,"}")) break;
        if ((mode==DFM_FILL || mode==DFM_MAT || mode==PERC) && !domain_item(p,a,mode)) break;
        n=recovering_statement(p,pending_fill && domain_item(p,a,DFM_FILL) ? DFM_FILL : mode,a);
        if (n && mode!=DFM_FILL && mode!=DFM_MAT && mode!=PERC) pending_fill=fill_continuation(n,pending_fill);
        if (n) add(p->d,out,n);
        if (n && (mode==MACRO || mode==PROPERTY) && deferred(n,NULL)) {
            if (!pending) pending=list(p->d);
            add(p->d,pending,n); body_start=svrf_count(out);
        }
        if (p->i<=a) syntax(p,"Statement made no progress");
    }
    leave(p); return out;
}
V *program(Parser *p) {
    V *body,*n;
    if (p->limit && p->t[0].tag==T_TVF_HEADER) {
        size_t end=p->limit;
        Span whole={p->t[0].a,p->t[end].a};
        V *wrapper=node(p->d,N_TvfScript,whole);
        Tag last=p->t[end-1].tag;
        int partial=last==T_TVF_TCL || last==T_TVF_UNCLOSED;
        p->i=1;
        if (partial) p->t[--p->limit].tag=T_END;
        text_field(p,wrapper,"content",(Str){p->d->src,p->d->size});
        text_field(p,wrapper,"parse_status",lit(!partial ? "literal" : p->limit>1 ? "partial" : "opaque"));
        field(wrapper,"body",sequence(p,TOP,NULL,0));
        if (partial) {
            Span loc=range(p,p->limit,p->limit+1);
            if (last==T_TVF_UNCLOSED) warn(p,"parser.tvf.unterminated_verbatim",lit("Unterminated braced tvf::VERBATIM argument"),loc);
            else warn(p,"parser.tvf.opaque_tcl",lit("Remaining TVF commands require Tcl evaluation"),loc);
        }
        p->i=p->limit=end;
        body=list(p->d); add(p->d,body,wrapper); n=node(p->d,N_Program,whole);
    } else { body=sequence(p,TOP,NULL,0); n=make(p,N_Program,0); }
    field(n,"statements",body); return n;
}
