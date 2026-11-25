#include "internal.h"

int take(Parser *p,const char *s) { if (!at(p,p->i,s)) return 0; p->i++; return 1; }
void expect(Parser *p,const char *s) {
    if (!take(p,s)) {
        size_t len=strlen(s)+10;
        char *msg=alloc_mem(p->d,len);
        snprintf(msg,len,"Expected %s",s); syntax(p,msg);
    }
}
void enter(Parser *p) {
    if (++p->depth>p->d->options.max_nesting) {
        diagnostic(p->d,"parser.nesting_limit",lit("Maximum nesting exceeded"),SVRF_ERROR,range(p,p->i,p->i));
        longjmp(p->d->failure,SVRF_LIMIT);
    }
}
void leave(Parser *p) { p->depth--; }
void syntax(Parser *p,const char *msg) {
    size_t i=p->i;
    int fatal=p->d->options.strict && !p->probe;
    diagnostic(p->d,"parser.parse_error",lit(msg),fatal ? SVRF_ERROR : SVRF_WARNING,range(p,i,i+(i<p->n-1)));
    if (!fatal && p->handler) longjmp(p->handler->jump,1);
    longjmp(p->d->failure,SVRF_PARSE_ERROR);
}
int part(const Parser *p,size_t i) {
    return i<p->limit && (p->t[i].tag==T_ID || p->t[i].tag==T_STR || p->t[i].tag==T_NUM);
}
int can_expr(const Parser *p,size_t i) {
    return part(p,i) || at(p,i,"(")||at(p,i,"[")||at(p,i,"+")||at(p,i,"-")||
           at(p,i,"!")||at(p,i,"~")||at(p,i,"$");
}
size_t name_end(const Parser *p,size_t i) {
    size_t j;
    if (!part(p,i)) return i;
    while (at(p,j=nonl(p,i+1),":")||at(p,j,"::")) {
        j=nonl(p,j+1);
        if (!part(p,j)) break;
        i=j;
    }
    return i+1;
}
Str pack(Parser *p,size_t a,size_t b,int spaces,int decode,int caps) {
    size_t i,n=0,count=0,len,previous=0;
    char *buf;
    if (spaces==PACK_SKIPPED) while (b>a && p->t[b-1].tag==T_NL) b--;
    if (a==b) return lit("");
    if (b==a+1 && p->t[a].tag!=T_NL) {
        Str s=raw(p,a);
        if (decode && p->t[a].tag==T_STR) return decoded(p->d,s);
        return caps && p->t[a].tag==T_ID ? upper(p->d,s) : s;
    }
    len=p->t[b-1].b.byte-p->t[a].a.byte;
    if (len>SIZE_MAX-(b-a)) longjmp(p->d->failure,SVRF_NO_MEMORY);
    buf=alloc_mem(p->d,len+(b-a));
    for (i=a;i<b;i++) {
        Str s=raw(p,i);
        if (p->t[i].tag==T_NL && spaces!=PACK_SKIPPED) { if (spaces!=2) continue; s=lit("\n"); }
        if (p->t[i].tag==T_AT && spaces!=PACK_SKIPPED) {
            size_t lo=1,hi=s.size;
            while (lo<hi && (s.data[lo]==' '||s.data[lo]=='\t')) lo++;
            while (hi>lo && (s.data[hi-1]==' '||s.data[hi-1]=='\t')) hi--;
            s=sub(s,lo,hi);
        }
        if (count && (spaces==1 || spaces==PACK_SKIPPED || (spaces==PACK_GAPS && previous!=p->t[i].a.byte))) buf[n++]=' ';
        previous=p->t[i].b.byte;
        if (decode && p->t[i].tag==T_STR) s=decoded(p->d,s);
        else if (caps && p->t[i].tag==T_ID) s=upper(p->d,s);
        memcpy(buf+n,s.data,s.size); n+=s.size; count++;
    }
    return (Str){buf,n};
}
V *operation_clause(Parser *p,size_t a,size_t b) {
    V *n=node(p->d,N_OperationClause,range(p,a,b));
    field(n,"text",strv(p->d,pack(p,a,b,PACK_GAPS,0,0))); return n;
}
Str name(Parser *p,int preserve) {
    size_t a=p->i,b=name_end(p,a);
    if (b==a) syntax(p,"Expected a name");
    p->i=b;
    return pack(p,a,b,0,1,!preserve);
}
size_t rule_brace(const Parser *p,size_t i) {
    size_t j,k;
    if (!part(p,i)) return SIZE_MAX;
    j=nonl(p,name_end(p,i));
    if (at(p,j,"{")) return j;
    if (p->t[i].tag==T_STR) return SIZE_MAX;
    for (k=i+1;k<p->limit && p->t[k].a.byte==p->t[k-1].b.byte;k++) {
        if ((!part(p,k)||p->t[k].tag==T_STR) && !at(p,k,":") && !at(p,k,"::")) break;
    }
    j=nonl(p,k);
    return at(p,j,"{") ? j : SIZE_MAX;
}
int op_start(const Parser *p,size_t i) {
    size_t j;
    if (!has(p,i,PREFIX_FLAGS)) return 0;
    j=nonl(p,i+1);
    if (at(p,i,"DFM") && j<p->limit && p->t[j].tag==T_ID && !at(p,j,"SPEC")) return 1;
    if (at(p,i,"NOT") && has(p,j,PREFIX_FLAGS) && can_expr(p,nonl(p,j+1))) return 1;
    if (at(p,i,"RECTANGLE") && at(p,j,"ENCLOSURE")) return 1;
    if ((j<p->limit && p->t[j].tag==T_ID && (has(p,j,F_MODIFIER_STARTERS) || at(p,i,"WITH")))) {
        size_t end;
        if (operation_at(p,i,&end) && end>j) j=nonl(p,end);
    }
    return at(p,j,"(") || (j<p->limit && (p->t[j].tag==T_STR ||
           (p->t[j].tag==T_ID && (has(p,i,F_MEASUREMENT_OPS)||!has(p,j,F_MODIFIER_STARTERS)))));
}
int compound_modifier_at(const Parser *p,size_t i) {
    return (at(p,i,"ABUT") && at(p,i+1,"ALSO")) || (at(p,i,"REGION") && at(p,i+1,"EXTENTS"));
}
static int starts(const Parser *p,size_t i,Mode mode) {
    size_t j;
    if (i>=p->limit || p->t[i].tag!=T_ID) return 0;
    j=nonl(p,name_end(p,i));
    if (at(p,j,"=")) return 1;
    if (name_end(p,i)>i+1) return mode==TOP && rule_brace(p,i)!=SIZE_MAX;
    if (mode==TOP) {
        if (rule_brace(p,i)!=SIZE_MAX) return 1;
        return has(p,i,F_TOP_LEVEL_EXPLICIT_HEADS) || at(p,i,"POLYGON") || at(p,i,"RDB") ||
               at(p,i,"TVF") || (at(p,i,"TRACE") && at(p,i+1,"PROPERTY")) ||
               (has(p,i,F_DIRECTIVE_SAME_LINE_HEADS) && has(p,j,F_DIRECTIVE_SECONDARY_WORDS));
    }
    return at(p,i,"CMACRO") || at(p,i,"FMACRO") || (mode!=RULE && at(p,i,"IF"));
}
int starts_line(const Parser *p,size_t i) {
    return starts(p,i,TOP) || (has(p,i,F_DIRECTIVE_HEAD) && !has(p,i,PREFIX_FLAGS)) ||
           at(p,i,"IF") || (part(p,i) && (at(p,nonl(p,name_end(p,i)),"=") || rule_brace(p,i)!=SIZE_MAX));
}
static int infix_line(const Parser *p,size_t i) {
    size_t end;
    if (part(p,i)) end=name_end(p,i);
    else if (at(p,i,"(")) {
        size_t depth=1; end=i+1;
        while (end<p->limit && depth) {
            if (at(p,end,"(")) depth++; else if (at(p,end,")")) depth--; end++;
        }
    } else return 0;
    return at(p,end,"NOT") || has(p,end,F_INFIX_BP) || (at(p,end,"NET") && at(p,nonl(p,end+1),"INTERACT"));
}
int pathchk_option(const Parser *p,size_t i) {
    return at(p,i,"PORTS") || at(p,i,"PRINT") || at(p,i,"NOFLOAT") || at(p,i,"BREAK") || at(p,i,"EXCLUDE") ||
           at(p,i,"POWERNAME") || at(p,i,"GROUNDNAME") || at(p,i,"LABELNAME") || at(p,i,"BREAKNAME");
}
/* Keep the unit bound independent of the expression cursor. Error recovery
   can then skip just the failed statement without consuming the next rule. */
int device_option(const Parser *p,size_t i) {
    if (at(p,i,"TEMPLATE")||at(p,i,"SIGNATURE")) return 1;
    if ((at(p,i,"BY") && (at(p,i+1,"SHAPE")||at(p,i+1,"NET"))) ||
        (at(p,i,"NETLIST") && (at(p,i+1,"MODEL")||at(p,i+1,"ELEMENT")))) return 2;
    return at(p,i,"TEXT") && (at(p,i+1,"MODEL")||at(p,i+1,"PROPERTY")) && at(p,i+2,"LAYER") ? 3 : 0;
}
size_t unit_end(const Parser *p,size_t start,Mode mode,int expression) {
    size_t i=start,depth=0;
    size_t name_tail=name_end(p,start);
    size_t eq=nonl(p,name_tail),rhs=at(p,eq,"=") ? nonl(p,eq+1) : start;
    int modifiers=0,dfm_bracket=0,dfm=at(p,rhs,"DFM") && at(p,nonl(p,rhs+1),"PROPERTY");
    size_t head_end=rhs; const ManualCommand *manual=manual_at(p,rhs,&head_end);
    int copy_list=at(p,rhs,"DFM") && at(p,nonl(p,rhs+1),"COPY");
    int dv=at(p,rhs,"DFM") && at(p,nonl(p,rhs+1),"DV");
    size_t variant=dv ? nonl(p,nonl(p,rhs+1)+1) : rhs;
    size_t override_arg=dv && at(p,variant,"OVERRIDE") ? nonl(p,variant+1) : SIZE_MAX;
    int boolean_list=has(p,rhs,F_PREFIX_BOOLEAN_OPS) && at(p,eq,"=");
    int density=at(p,rhs,"DENSITY")||(at(p,rhs,"NET")&&at(p,nonl(p,rhs+1),"AREA"));
    int fixed=(at(p,start,"LAYER") && at(p,start+1,"RESOLUTION")) || (at(p,start,"SNAP") && at(p,start+1,"OFFGRID")) || at(p,start,"POLYGON");
    int directive=name_tail<=start+1 && has(p,start,F_DIRECTIVE_HEAD) && !has(p,start,PREFIX_FLAGS|F_TOP_LEVEL_EXPLICIT_HEADS) &&
                  !at(p,nonl(p,name_tail),"=");
    while (i<p->limit) {
        Tag t=p->t[i].tag;
        if (i==rhs && manual && manual->route==M_OPERATION) { i=head_end; continue; }
        if (!depth && (t==T_PP||at(p,i,"{")||at(p,i,"}"))) break;
        if (!depth && t==T_AT) { if (mode==TOP && !expression) i++; break; }
        if (at(p,i,"]")||at(p,i,")")) { if (!depth) break; depth--; i++; continue; }
        if (at(p,i,"[")||at(p,i,"(")) {
            if (dfm && !depth && at(p,i,"[")) dfm_bracket=1;
            depth++; i++; continue;
        }
        if (!depth && t==T_NL) {
            size_t j=nonl(p,i);
            if (expression && has(p,j,F_MODIFIER_STARTERS) && infix_line(p,j) && !at(p,name_end(p,j),"BY")) break;
            if (manual && manual->name && !strcmp(manual->name,"EXPAND TEXT") && !starts_line(p,j) &&
                (i==head_end || at(p,j,"BY") || at(p,i-1,"BY") || at(p,j,"PRIMARY") || at(p,j,"CASE") ||
                 at(p,i-1,"PRIMARY") || at(p,i-1,"CASE") || (part(p,j) && at(p,nonl(p,name_end(p,j)),"BY")))) {
                i=j; continue;
            }
            if (expression && i>start && at(p,i-1,"NET") && at(p,j,"INTERACT")) { i=j; continue; }
            if (at(p,rhs,"PATHCHK") && pathchk_option(p,j)) { i=j; continue; }
            if (at(p,start,"DEVICE") && device_option(p,j)) { i=j; continue; }
            if (dfm_bracket && at(p,j,"(")) break;
            if (j==override_arg && (at(p,j,"CMACRO")||at(p,j,"FMACRO"))) { i=j; continue; }
            if (boolean_list && at(p,j,"(") && p->t[j].a.column>p->t[start].a.column && !infix_line(p,j)) { i=j; continue; }
            if (boolean_list && part(p,j) && p->t[j].a.column>p->t[rhs].a.column && !starts_line(p,j) && !op_start(p,j)) {
                size_t after=name_end(p,j);
                if (after>=p->limit || p->t[after].tag==T_NL || at(p,after,"}")) { i=j; continue; }
            }
            if ((dv && at(p,j,"DVPARAMS")) || ((density || dv) && at(p,j,"RDB") &&
                (mode!=TOP || at(p,variant,"ANALYZE") || p->t[j].a.column>p->t[start].a.column))) { i=j; continue; }
            if (copy_list && j<p->limit &&
                !starts_line(p,j) && !op_start(p,j) && !infix_line(p,j) && (at(p,j,"(")||part(p,j))) { i=j; continue; }
            if (at(p,rhs,"EXTENT") && i==rhs+1 && part(p,j)) {
                size_t next=name_end(p,j);
                if (has(p,next,F_INFIX_BP) || at(p,next,"NOT") || at(p,next,"=")) break;
            }
            if (dfm && part(p,j) && infix_line(p,j)) break;
            if (fixed && can_expr(p,j) && !starts_line(p,j) && !op_start(p,j) &&
                !(at(p,start,"SNAP") && i>start+2)) { i=j; continue; }
            if (at(p,rhs,"SNAP") && j<p->limit && p->t[j].tag==T_NUM && !starts_line(p,j)) { i=j; continue; }
            if (dfm && can_expr(p,j) && !starts_line(p,j) && !op_start(p,j) &&
                (!part(p,j) || (name_end(p,j)<p->limit && p->t[name_end(p,j)].tag!=T_NL))) { i=j; continue; }
            if ((directive && at(p,j,"[") && !at(p,nonl(p,j+1),"PROPERTY")) ||
                (expression && i>start && (at(p,j,"?")||at(p,j,":")))) { i=j; continue; }
            if (expression && i>start && j<p->limit &&
                (has(p,i-1,F_ARITHMETIC_BP|F_INFIX_BP|F_COMPARISON_SYMBOLS) || at(p,i-1,"=") || at(p,i-1,"?") || at(p,i-1,":") ||
                 (!starts(p,j,TOP) && (has(p,j,F_ARITHMETIC_BP|F_COMPARISON_SYMBOLS) ||
                  ((has(p,j,F_INFIX_BP|F_MODIFIER_STARTERS)||at(p,j,"[")) && !op_start(p,j)) ||
                  (has(p,i-1,PREFIX_FLAGS) && !op_start(p,j)))))) { i=j; continue; }
            break;
        }
        if (!depth && i>=name_tail && i>start && p->t[i].tag==T_ID && !at(p,i-1,"=") &&
            !at(p,i-1,":") && !at(p,i-1,"::")) {
            if (at(p,start,"DEVICE") && device_option(p,i)) { i+=(size_t)device_option(p,i); continue; }
            if (((at(p,i,"CMACRO")||at(p,i,"FMACRO")) && expression && (has(p,i-1,F_INFIX_BP|PREFIX_FLAGS)||at(p,i-1,"("))) ||
                (at(p,i,"CMACRO") && (at(p,start,"DEVICE")||i==override_arg))) { i++; continue; }
            int split=directive ? (at(p,nonl(p,name_end(p,i)),"=") || rule_brace(p,i)!=SIZE_MAX ||
                (has(p,i,F_DIRECTIVE_SAME_LINE_HEADS) && has(p,nonl(p,i+1),F_DIRECTIVE_SECONDARY_WORDS))) : starts(p,i,mode);
            if (split && !(expression && (has(p,i,F_MODIFIER_STARTERS)||has(p,i-1,PREFIX_FLAGS))) &&
                !(at(p,start,"VARIABLE") && at(p,i,"INCLUDE"))) break;
            if (expression && modifiers && i+1<p->limit && p->t[i+1].tag!=T_NL && op_start(p,i) &&
                !has(p,i,F_MODIFIER_STARTERS) && !at(p,i-1,"BY") && !compound_modifier_at(p,i-1)) break;
        }
        if (!depth && i>rhs && has(p,i,F_COMPARISON_SYMBOLS|F_MODIFIER_STARTERS)) modifiers=1;
        i++;
    }
    return i;
}
/* The grammar may claim a new line at a statement boundary, never across
   an enclosing delimiter, preprocessor boundary, or narrowed expression. */
void statement_lookahead(const Parser *p,Parser *look) {
    *look=*p;
    if (p->limit==p->window.end && p->limit<p->window.ceiling && p->t[p->limit].tag==T_NL)
        look->limit=p->window.ceiling;
}
void claim_token(Parser *p,const Parser *look,size_t token) {
    if (token>=look->limit) return;
    if (token>=p->limit) {
        size_t end=unit_end(look,token,p->window.mode,p->window.expression);
        p->limit=p->window.end=end>token ? end : token+1;
    } else if (!p->window.claimed) return;
    /* Recovery skips confirmed syntax, not the rest of a speculative unit. */
    if (p->window.claimed<=token) p->window.claimed=token+1;
}
V *scalar(Parser *p) {
    size_t a=p->i;
    if (a>=p->limit) syntax(p,"Expected an argument");
    if (take(p,"[")) {
        size_t depth=1;
        while (p->i<p->limit && depth) {
            if (take(p,"[")) depth++; else if (take(p,"]")) depth--; else p->i++;
        }
        return strv(p->d,pack(p,a,p->i,2,0,0));
    }
    if (at(p,a,"(")) return expr(p,0,SCALAR);
    p->i++;
    if (p->t[a].tag==T_STR) return quotedv(p->d,spelling(p,a));
    return p->t[a].tag==T_NUM ? numv(p->d,raw(p,a)) : strv(p->d,spelling(p,a));
}
V *pair(Doc *d,V *a,V *b) { V *v=list(d); add(d,v,a); add(d,v,b); return v; }
