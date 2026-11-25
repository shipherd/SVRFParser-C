#include "internal.h"

typedef enum { EMIT, OPERAND, NAME, CONNECT_NAME, QUOTE, ARG, LITERAL, COMMENT, DFM_MOD, MOD } Style;
typedef struct { const V *v; Str s; Style style; } Action;
typedef struct { FILE *f; Action *stack; size_t n,cap; int failed; } Print;
static void push(Print *p,Action x) {
    if (p->failed) return;
    if (p->n==p->cap) {
        Action *buf;
        if (p->cap>SIZE_MAX/sizeof(*buf)/2) { p->failed=1; return; }
        p->cap=p->cap ? p->cap*2 : 32;
        buf=realloc(p->stack,p->cap*sizeof(*buf));
        if (!buf) { p->failed=1; return; } p->stack=buf;
    }
    p->stack[p->n++]=x;
}
static void write_bytes(Print *p,Str s) { if (s.size && fwrite(s.data,1,s.size,p->f)!=s.size) p->failed=1; }
static void put(Print *p,const char *s) { push(p,(Action){NULL,lit(s),LITERAL}); }
static void emit(Print *p,const V *v,Style style) { if (v) push(p,(Action){v,{NULL,0},style}); }
static void items(Print *p,const V *l,const char *before,const char *between,Style style) {
    size_t i;
    for (i=0;i<svrf_count(l);i++) { put(p,i ? between : before); emit(p,svrf_at(l,i),style); }
}
static int safe_name(Str s,int mixed) {
    size_t i;
    if (!s.size || !alpha_((unsigned char)s.data[0])) return 0;
    for (i=0;i<s.size;i++) {
        unsigned char c=(unsigned char)s.data[i];
        if (!alpha_(c) && !digit_(c) && c!='.') return 0;
        if (c>='a'&&c<='z'&&!mixed) return 0;
    }
    return 1;
}
static void quote(Print *p,Str s,Style style) {
    size_t i;
    int quoted=style==QUOTE || (style==NAME && !safe_name(s,0));
    if (style==CONNECT_NAME) quoted=!safe_name(s,0) || lookup(s)!=NULL;
    if (style==MOD && safe_name(s,1) && !safe_name(s,0)) quoted=1;
    if (style==ARG) for (i=0;i<s.size;i++)
        if ((s.data[i]>='a'&&s.data[i]<='z') || strchr(" .\\/\t\r\n\"",s.data[i])) { quoted=1; break; }
    if (!quoted && style!=COMMENT) { write_bytes(p,s); return; }
    if (quoted) write_bytes(p,lit("\""));
    for (i=0;i<s.size;i++) {
        char c=s.data[i];
        const char *esc=NULL;
        if (style==COMMENT) { if (c=='^') esc="\\^"; }
        else {
            if (c=='\\') esc="\\\\"; else if (c=='"') esc="\\\"";
            else if (c=='\n') esc="\\n"; else if (c=='\r') esc="\\r"; else if (c=='\t') esc="\\t";
        }
        write_bytes(p,esc ? lit(esc) : sub(s,i,i+1));
    }
    if (quoted) write_bytes(p,lit("\""));
}
static int complex_operand(const V *v) { return is_node(v,N_BinaryOp)||is_node(v,N_ConstrainedExpr)||is_node(v,N_DRCOp); }
static void body(Print *p,const V *l,const char *close) { items(p,l,"\n  ","\n  ",EMIT); put(p,"\n"); put(p,close); }
static void expand(Print *p,Action a) {
    const V *v=a.v,*l,*r,*s;
    size_t i;
    if (a.s.data) { write_bytes(p,a.s); return; }
    if (svrf_typeof(v)==SVRF_STRING) { quote(p,svrf_text(v),((const Atom *)v)->quoted ? QUOTE : a.style); return; }
    if (svrf_typeof(v)==SVRF_NUMBER) { write_bytes(p,svrf_text(v)); return; }
    if (svrf_typeof(v)==SVRF_ARRAY) {
        if (svrf_count(v)==2) { emit(p,svrf_at(v,0),EMIT); put(p," "); emit(p,svrf_at(v,1),OPERAND); }
        return;
    }
    if (svrf_typeof(v)!=SVRF_NODE) return;
    if (a.style==OPERAND && complex_operand(v)) { put(p,"("); emit(p,v,EMIT); put(p,")"); return; }
    if (a.style==DFM_MOD && !is_node(v,N_Constraint)) {
        put(p,"[");
        emit(p,is_node(v,N_ConstrainedExpr) ? svrf_field(v,"expr") : v,EMIT);
        put(p,"]");
        if (is_node(v,N_ConstrainedExpr)) {
            items(p,svrf_field(v,"constraints")," "," ",EMIT); items(p,svrf_field(v,"modifiers")," "," ",EMIT);
        }
        return;
    }
#define F(key) svrf_field(v,key)
#define E(key) emit(p,F(key),EMIT)
#define N(key) emit(p,F(key),NAME)
#define A(key,prefix,sep,style) items(p,F(key),prefix,sep,style)
    switch (((const Node *)v)->kind) {
    case N_Program: A("statements","","\n",EMIT); break;
    case N_DeviceAuxLayers:
        for (i=0;i<svrf_count(F("layers"));i++) {
            put(p,i ? " <" : "<"); emit(p,svrf_at(F("layers"),i),NAME); put(p,">");
        } break;
    case N_PropertyDeclaration: E("keyword"); A("properties"," ",", ",NAME); break;
    case N_OperationClause: E("text"); break;
    case N_Define: put(p,"#DEFINE "); N("name"); if (F("value")) { put(p," "); E("value"); } break;
    case N_IfDef: case N_IfDefExp:
        put(p,is_node(v,N_IfDefExp) ? "#IFDEF_EXP " : svrf_boolean(F("negated")) ? "#IFNDEF " : "#IFDEF ");
        if (svrf_text(F("name")).size && svrf_text(F("name")).data[0]=='$') E("name"); else N("name");
        if (F("value")) { put(p," "); E("value"); }
        A("then_body","\n","\n",EMIT);
        if (svrf_count(F("else_body"))) { put(p,"\n#ELSE"); A("else_body","\n","\n",EMIT); }
        put(p,"\n#ENDIF"); break;
    case N_Include: put(p,svrf_boolean(F("preprocessor")) ? "#INCLUDE " : "INCLUDE "); emit(p,F("path"),QUOTE); break;
    case N_TvfScript: E("content"); break;
    case N_EncryptedBlock: {
        Str text=svrf_text(F("content"));
        E("directive"); put(p,"\n"); E("content");
        put(p,text.size && text.data[text.size-1]=='\r' ? "\r\n#ENDCRYPT" : "\n#ENDCRYPT"); break;
    }
    case N_LayerDef:
        put(p,"LAYER "); emit(p,F("name"),equals(svrf_text(F("name")),"MAP")||equals(svrf_text(F("name")),"RESOLUTION") ? QUOTE : NAME);
        A("numbers"," "," ",EMIT); break;
    case N_LayerMap:
        put(p,"LAYER MAP ");
        if (svrf_typeof(F("gds_num"))==SVRF_ARRAY) A("gds_num",""," ",EMIT); else E("gds_num");
        put(p," "); E("map_type"); put(p," ");
        if (svrf_typeof(F("type_num"))==SVRF_ARRAY) A("type_num",""," ",EMIT); else E("type_num");
        put(p," "); E("internal_num");
        if (F("target_texttype")) { put(p," "); E("target_texttype"); }
        break;
    case N_VariableDef: put(p,"VARIABLE "); N("name"); if (svrf_boolean(F("environment"))) put(p," ENVIRONMENT"); else A("values"," "," ",EMIT); break;
    case N_DfmSpec:
        put(p,"DFM SPEC "); E("kind"); if (svrf_text(F("variant")).size) { put(p," "); E("variant"); }
        put(p," "); emit(p,F("name"),equals(svrf_text(F("variant")),"REDUNDANCY COUNT") ? QUOTE : NAME);
        A("arguments"," "," ",EMIT); A("body","\n","\n",EMIT); break;
    case N_LocalSvrf:
        put(p,"DFM SPEC SVRF "); N("name"); put(p," (");
        for (i=0;i<svrf_count(F("inputs"));i++) {
            l=svrf_at(F("inputs"),i); if (i) put(p," "); emit(p,svrf_at(l,0),NAME);
            if (svrf_boolean(svrf_at(l,1))) put(p,"(NODAL)");
        }
        put(p," : "); A("outputs",""," ",NAME); put(p,")");
        if (svrf_count(F("variables"))) {
            put(p," VARIABLES [");
            for (i=0;i<svrf_count(F("variables"));i++) {
                l=svrf_at(F("variables"),i); if (i) put(p," "); emit(p,svrf_at(l,0),NAME);
                if (svrf_at(l,1)) { put(p," = "); emit(p,svrf_at(l,1),EMIT); }
            }
            put(p,"]");
        }
        put(p,svrf_boolean(F("wrapped")) ? " [/*" : " ["); A("body","\n","\n",EMIT);
        put(p,svrf_boolean(F("wrapped")) ? "\n*/]" : "\n]"); if (svrf_boolean(F("center"))) put(p," CENTER");
        break;
    case N_DfmClause:
        A("keywords",""," ",EMIT); A("arguments",svrf_count(F("keywords")) ? " " : ""," ",EMIT); break;
    case N_PercLoad: put(p,"PERC LOAD "); N("function"); A("body","\n","\n",EMIT); break;
    case N_PercGroup: put(p,"("); A("items",""," ",EMIT); put(p,")"); break;
    case N_Directive:
        A("keywords",""," ",EMIT);
        if (equals(svrf_text(svrf_at(F("keywords"),0)),"TVF") && equals(svrf_text(svrf_at(F("keywords"),1)),"FUNCTION")) {
            for (i=0;i<svrf_count(F("arguments"));i++) {
                l=svrf_at(F("arguments"),i); put(p," ");
                emit(p,l,i+2==svrf_count(F("arguments")) ? (equals(svrf_text(l),"EDGE")||equals(svrf_text(l),"ERROR") ? QUOTE : NAME) : EMIT);
            }
            break;
        }
        for (i=0;i<svrf_count(F("arguments"));i++) {
            const V *arg=svrf_at(F("arguments"),i);
            put(p,is_node(arg,N_Include) ? "\n" : " ");
            if (svrf_typeof(arg)==SVRF_STRING && !((const Atom *)arg)->quoted) {
                Str val=svrf_text(arg);
                if (val.size>=2 && val.data[0]=='[' && val.data[val.size-1]==']') { emit(p,arg,EMIT); continue; }
            }
            if (svrf_typeof(arg)==SVRF_NODE && !is_node(arg,N_Include) && !is_node(arg,N_UnaryOp) &&
                !is_node(arg,N_StringLiteral) && !is_node(arg,N_PercGroup) && !is_node(arg,N_OperationClause)) {
                put(p,"("); emit(p,arg,EMIT); put(p,")");
            } else emit(p,arg,equals(svrf_text(svrf_at(F("keywords"),0)),"#PRAGMA") ? QUOTE : ARG);
        }
        if (F("property_block")) { put(p,"\n"); E("property_block"); }
        break;
    case N_LayerAssignment: N("name"); put(p," = "); E("expression"); break;
    case N_RuleCheckBlock:
        N("name"); put(p," {");
        for (i=0;i<svrf_count(F("comments"));i++) { put(p,"\n  @ "); items(p,svrf_at(F("comments"),i),"","",COMMENT); }
        body(p,F("body"),"}"); break;
    case N_Connect:
        put(p,svrf_boolean(F("soft")) ? "SCONNECT" : "CONNECT"); A("layers"," "," ",CONNECT_NAME);
        if (F("via_layer")) { put(p," BY "); emit(p,F("via_layer"),CONNECT_NAME); }
        if (F("link_name")) { put(p," LINK "); emit(p,F("link_name"),QUOTE); }
        if (svrf_boolean(F("abut_also"))) put(p," ABUT ALSO");
        break;
    case N_Device: {
        size_t tail,j;
        put(p,"DEVICE ");
        if (F("device_type")) { N("device_type"); put(p,"("); N("device_name"); put(p,")"); } else N("device_name");
        if (svrf_text(F("seed_layer")).size) { put(p," "); N("seed_layer"); }
        for (i=0;i<svrf_count(F("pins"));i++) {
            l=svrf_at(F("pins"),i); put(p," "); emit(p,svrf_at(l,0),NAME);
            if (svrf_at(l,1)) { put(p,"("); emit(p,svrf_at(l,1),NAME); put(p,")"); }
        }
        for (tail=0;tail<svrf_count(F("aux_layers"));tail++) {
            l=svrf_at(F("aux_layers"),tail);
            if (svrf_text(l).size && svrf_text(l).data[0]=='[') break;
            put(p," <"); emit(p,l,NAME); put(p,">");
        }
        for (i=0;i<svrf_count(F("swap_lists"));i++) {
            l=svrf_at(F("swap_lists"),i); put(p," (");
            if (svrf_typeof(svrf_at(l,0))==SVRF_ARRAY) {
                for (j=0;j<svrf_count(l);j++) {
                    put(p,j ? " [" : "["); items(p,svrf_at(l,j),""," ",NAME); put(p,"]");
                }
            } else items(p,l,""," ",NAME);
            put(p,")");
        }
        if (F("connection_mode")) { put(p," BY "); E("connection_mode"); }
        if (F("cmacro")) { put(p," CMACRO "); E("cmacro"); A("cmacro_args"," "," ",OPERAND); }
        for (i=0;i<svrf_count(F("netlist_options"));i++) {
            l=svrf_at(F("netlist_options"),i); put(p," NETLIST "); emit(p,svrf_at(l,0),EMIT); put(p," "); emit(p,svrf_at(l,1),NAME);
        }
        if (F("text_model_layer")) { put(p," TEXT MODEL LAYER "); N("text_model_layer"); }
        if (svrf_count(F("text_property_layers"))) { put(p," TEXT PROPERTY LAYER"); A("text_property_layers"," "," ",NAME); }
        if (F("signature")) {
            l=F("signature"); put(p," SIGNATURE ");
            if (svrf_at(l,0)) emit(p,svrf_at(l,0),QUOTE); else put(p,"?");
            items(p,svrf_at(l,1)," "," ",NAME);
        }
        if (F("template")) { put(p," TEMPLATE "); N("template"); }
        for (;tail<svrf_count(F("aux_layers"));tail++) {
            l=svrf_at(F("aux_layers"),tail);
            if (svrf_text(l).size && svrf_text(l).data[0]=='[') { put(p," "); emit(p,l,EMIT); }
            else { put(p," <"); emit(p,l,NAME); put(p,">"); }
        }
        break;
    }
    case N_DMacro: put(p,"DMACRO "); N("name"); A("params"," "," ",NAME); put(p," {"); body(p,F("body"),"}"); break;
    case N_MacroCall:
        E("kind"); put(p," "); N("name");
        if (equals(svrf_text(F("kind")),"FMACRO")) { put(p,"("); A("arguments",""," ",OPERAND); put(p,")"); }
        else A("arguments"," "," ",OPERAND);
        break;
    case N_PropertyBlock: put(p,"[PROPERTY "); A("properties","",", ",NAME); body(p,F("body"),"]"); break;
    case N_Group: put(p,"GROUP "); N("name"); A("members"," "," ",EMIT); break;
    case N_Attach: put(p,"ATTACH "); N("layer"); put(p," "); N("net"); break;
    case N_TraceProperty: put(p,"TRACE PROPERTY "); E("device"); A("args"," "," ",EMIT); break;
    case N_BinaryOp:
        l=F("left"); r=F("right");
        if (equals(svrf_text(F("op")),"?:") && is_node(r,N_BinaryOp)) {
            const V *alt=svrf_field(r,"right");
            emit(p,l,OPERAND); put(p," ? "); emit(p,svrf_field(r,"left"),EMIT); put(p," : ");
            emit(p,alt,equals(svrf_text(svrf_field(alt,"op")),"?:") ? EMIT : OPERAND);
        } else if (equals(svrf_text(F("op")),"STAMP")) {
            put(p,"STAMP "); emit(p,l,OPERAND); if (r) { put(p," BY "); emit(p,r,OPERAND); }
        } else {
            Str op=svrf_text(F("op")); const Word *w=lookup(op);
            emit(p,l,is_node(l,N_BinaryOp) && w && (w->flags&F_ARITHMETIC_BP) && equal(op,svrf_text(svrf_field(l,"op"))) ? EMIT : OPERAND);
            put(p," "); E("op"); if (r) { put(p," "); emit(p,r,OPERAND); }
        }
        break;
    case N_UnaryOp: E("op"); put(p," "); emit(p,F("operand"),OPERAND); break;
    case N_VarRef: put(p,"^"); E("name"); break;
    case N_LayerRef: E("name"); break;
    case N_NumberLiteral: E("value"); break;
    case N_StringLiteral: emit(p,F("value"),QUOTE); break;
    case N_FuncCall: E("name"); put(p,"("); A("args","",", ",EMIT); put(p,")"); break;
    case N_BracketExpr: put(p,"["); A("items",""," ",EMIT); put(p,"]"); break;
    case N_Constraint: E("op"); put(p," "); emit(p,F("value"),OPERAND); break;
    case N_ConstrainedExpr:
        if (is_node(F("expr"),N_BinaryOp) && equals(svrf_text(svrf_field(F("expr"),"op")),"=")) { put(p,"["); E("expr"); put(p,"]"); }
        else E("expr");
        A("constraints"," "," ",EMIT); A("modifiers"," "," ",MOD); break;
    case N_DRCOp: {
        Str op=svrf_text(F("op")); const Word *w=lookup(op);
        const V *args=F("operands");
        if (equals(op,"PUSH") && equals(svrf_text(svrf_at(F("modifiers"),0)),"MEDIUM")) {
            put(p,"PUSH MEDIUM"); A("operands"," "," ",OPERAND); break;
        }
        if (svrf_count(args) && ((w && (w->flags&F_INFIX_BP) && !(w->flags&F_GENERIC_PREFIX_OPS)) ||
            equals(op,"NOT ENCLOSE RECTANGLE") || equals(op,"TOUCH EDGE") || equals(op,"COIN EDGE") || equals(op,"COINCIDENT EDGE"))) {
            emit(p,svrf_at(args,0),OPERAND); put(p," "); E("op");
            for (i=1;i<svrf_count(args);i++) { put(p," "); emit(p,svrf_at(args,i),OPERAND); }
        } else { E("op"); A("operands"," "," ",OPERAND); }
        A("constraints"," "," ",EMIT);
        for (i=0;i<svrf_count(F("modifiers"));i++) {
            const V *m=svrf_at(F("modifiers"),i);
            put(p,is_node(m,N_IfDef)||is_node(m,N_IfDefExp)||is_node(m,N_OperationClause) ? "\n" : " ");
            emit(p,m,equals(op,"DFM PROPERTY")||(op.size>13 && equals(sub(op,0,13),"DFM PROPERTY ")) ? DFM_MOD : MOD);
        }
        break;
    }
    case N_IfExpr:
        put(p,"IF ("); E("condition"); put(p,") {"); body(p,F("then_body"),"}");
        for (i=0;i<svrf_count(F("elseifs"));i++) {
            s=svrf_at(F("elseifs"),i); put(p,"\nELSE IF ("); emit(p,svrf_at(s,0),EMIT); put(p,") {"); body(p,svrf_at(s,1),"}");
        }
        if (svrf_count(F("else_body"))) { put(p,"\nELSE {"); body(p,F("else_body"),"}"); }
        break;
    case N_ErrorNode: E("skipped_text"); break;
    default: p->failed=1; break;
    }
#undef F
#undef E
#undef N
#undef A
}
int svrf_write_svrf(FILE *f,const V *v) {
    Print p={0};
    if (!f || svrf_typeof(v)!=SVRF_NODE) return -1;
    p.f=f; emit(&p,v,EMIT);
    while (p.n && !p.failed) {
        size_t lo,hi;
        Action current=p.stack[--p.n]; lo=p.n;
        expand(&p,current);
        for (hi=p.n;hi>lo && --hi>lo;lo++) { Action t=p.stack[lo]; p.stack[lo]=p.stack[hi]; p.stack[hi]=t; }
    }
    free(p.stack); return p.failed ? -1 : 0;
}
