#include "internal.h"

typedef struct {
    Doc *d; V *node; Str key,*args; size_t n;
    SvrfKnownVariable known; void *ctx;
} Args;
static int word(const Args *a,size_t i,const char *s) {
    return i<a->n && equals(a->args[i],s);
}
/* The vocabulary lists below are space-delimited words, never patterns. */
static int among(const Args *a,size_t i,const char *set) {
    const char *p=set,*q;
    if (i>=a->n) return 0;
    while (*p) {
        q=strchr(p,' '); if (!q) q=p+strlen(p);
        if (equal(a->args[i],(Str){p,(size_t)(q-p)})) return 1;
        p=q+(*q!=0);
    }
    return 0;
}
static int phrase(const Args *a,size_t *i,const char *first,const char *second) {
    if (!word(a,*i,first)||!word(a,*i+1,second)) return 0;
    *i+=2; return 1;
}
enum { POS=1, NONNEG=2, INT_ONLY=4, MIN80=8 };
static int number(Args *a,size_t i,int flags) {
    char small[96],*p,*end;
    Str s;
    double x,absval;
    if (i>=a->n || !a->args[i].size) return 0;
    s=a->args[i]; p=s.size<sizeof(small) ? small : alloc_mem(a->d,s.size+1);
    memcpy(p,s.data,s.size); p[s.size]=0; x=strtod(p,&end);
    if (end!=p+s.size) return a->known(a->ctx,s);
    absval=x<0 ? -x : x;
    return (!(flags&POS)||x>0) && (!(flags&NONNEG)||x>=0) && (!(flags&MIN80)||x>=80) &&
        (!(flags&INT_ONLY)||absval>=9007199254740992.0||(absval>=0 && absval==(double)(uint64_t)absval));
}
static void report(Args *a,const char *code,const char *why) {
    diagnostic(a->d,code,join(a->d,join(a->d,a->key,lit(": ")),lit(why)),SVRF_ERROR,svrf_node_span(a->node));
}
static void shape(Args *a,const char *why) { report(a,"semantic.directive.argument_shape",why); }
static void invalid(Args *a,const char *why) { report(a,"semantic.directive.invalid_value",why); }

static void gates(Args *a) {
    size_t i=1,n=a->n,end=n,scope_count; unsigned seen=0;
    if (!n) { report(a,"semantic.directive.missing_argument","expected ALL, SIMPLE or NONE"); return; }
    if (word(a,0,"TOLERANCE")) {
        int string;
        if (n<4) { shape(a,"expected component, property and tolerance"); return; }
        while (end && among(a,end-1,"LAYOUT SOURCE")) end--;
        scope_count=n-end;
        if (scope_count>2 || (scope_count==2 && !word(a,end,"LAYOUT")) ||
            (scope_count==2 && !word(a,end+1,"SOURCE"))) { invalid(a,"expected LAYOUT then SOURCE"); return; }
        i=3;
        while (i<end && !among(a,i,"STRING SERIES PARALLEL") && !number(a,i,NONNEG)) i++;
        if (i==end) { shape(a,"missing numeric tolerance or STRING clause"); return; }
        if (number(a,i,NONNEG)) { if (i+1!=end) invalid(a,"unexpected arguments after tolerance"); return; }
        string=word(a,i,"STRING"); if (string) i++;
        while (i<end) {
            unsigned bit=word(a,i,"SERIES") ? 1u : word(a,i,"PARALLEL") ? 2u : 0u;
            if (!bit || (seen&bit)) { invalid(a,"expected distinct SERIES or PARALLEL clauses"); return; }
            seen|=bit; i++;
            if (!string && (i>=end||!number(a,i++,NONNEG))) { invalid(a,"expected a non-negative tolerance"); return; }
        }
    } else {
        if (!among(a,0,"ALL SIMPLE NONE")) { invalid(a,"expected ALL, SIMPLE or NONE"); return; }
        phrase(a,&i,"MIX","SUBTYPES"); if (word(a,i,"XALSO")) i++;
        phrase(a,&i,"WITHIN","TOLERANCE"); phrase(a,&i,"WITH","SUBSTRATE");
        if (phrase(a,&i,"CELL","LIST")) { if (i==n) { shape(a,"CELL LIST requires a name"); return; } i++; }
        if (i!=n) invalid(a,"invalid gate recognition option or option order");
    }
}
static void netlist(Args *a) {
    size_t i=0,n=a->n;
    if (phrase(a,&i,"MUTUAL","RESISTANCE")||phrase(a,&i,"VIRTUAL","CONNECT")||phrase(a,&i,"GROUNDNET","GLOBAL")||
        phrase(a,&i,"EXPORT","PORTS")||(word(a,0,"NOXREF")&&word(a,1,"NET")&&word(a,2,"NAMES")&&(i=3))||
        (word(a,0,"LPE")&&word(a,1,"IGNORE")&&word(a,2,"IDEALNET")&&(i=3))||
        (word(a,0,"CREATE")&&word(a,1,"SMASHED")&&word(a,2,"DEVICE")&&word(a,3,"NAMES")&&(i=4))) {
        if (n!=i+1) shape(a,"expected exactly one trailing value");
        else if (!among(a,i,"YES NO")) invalid(a,"expected YES or NO");
    } else if (word(a,0,"GROUNDLAYER")) {
        if (n<3 || !(n%2)) shape(a,"expected layer/net pairs");
    } else if (word(a,0,"UNSHORT")&&word(a,1,"DEVICE")&&word(a,2,"PINS")) {
        if (n!=4) shape(a,"expected exactly one value");
        else if (!word(a,3,"NO")&&!number(a,3,POS)) invalid(a,"expected NO or a positive value");
    } else if (word(a,0,"UPPERCASE")) {
        static const char *const fields[]={"KEYWORDS","MODELNAMES","PARAMETERS"};
        size_t k=0;
        if (n<3) { shape(a,"expected a field and a YES/NO value"); return; }
        for (i=1;i<n;i+=2) {
            while (k<3 && !word(a,i,fields[k])) k++;
            if (k==3 || !among(a,i+1,"YES NO")) { invalid(a,"expected ordered fields with YES or NO"); return; }
            k++;
        }
    } else if (word(a,0,"POSITION")&&word(a,1,"FILE")) {
        if (n!=3) shape(a,"POSITION FILE requires one value");
    } else if (word(a,0,"CONNECTION")&&word(a,1,"SECTION")) {
        if (n!=3 && n!=4) shape(a,"expected YES [INST_LOC] or NO");
        else if (!among(a,2,"YES NO") || (n==4 && (!word(a,2,"YES")||!word(a,3,"INST_LOC")))) invalid(a,"expected YES [INST_LOC] or NO");
    } else if (word(a,0,"LINEWRAP")) {
        if (n!=2) shape(a,"LINEWRAP expects a single value");
        else if (!word(a,1,"NO")&&!number(a,1,INT_ONLY|MIN80)) invalid(a,"expected NO or an integer of at least 80");
    }
}
static void pex_report(Args *a) {
    size_t i=1,n=a->n,start;
    if (word(a,0,"NETSUMMARY")) {
        if (i==n) { shape(a,"NETSUMMARY requires an output filename"); return; }
        i++;
        if (among(a,i,"ALL FULL LOCAL")) i++;
        if (among(a,i,"DETAIL SUMMARY")) i++;
        if (among(a,i,"LAYOUT SOURCE")) {
            start=++i;
            while (i<n && !among(a,i,"NETFILE CELL SCALE COLUMNS")) i++;
            if (i==start) { shape(a,"expected a net name"); return; }
        } else if (word(a,i,"NETFILE")) {
            if (++i==n||among(a,i,"NETFILE LAYOUT SOURCE CELL SCALE COLUMNS")) { shape(a,"NETFILE requires a filename"); return; }
            i++;
        }
        if (word(a,i,"CELL")) { if (++i==n) { shape(a,"CELL requires a name"); return; } i++; }
        if (word(a,i,"SCALE")) {
            if (++i==n) { shape(a,"SCALE requires a value"); return; }
            if (!number(a,i++,0)) { invalid(a,"SCALE requires a number or variable"); return; }
        }
        if (word(a,i,"COLUMNS")) { if (!among(a,++i,"BASIC ADVANCED")) { invalid(a,"expected BASIC or ADVANCED"); return; } i++; }
    } else if (word(a,0,"POINT2POINT")) {
        if (among(a,i,"UNIT_LENGTH DBU")) i++;
        if (i==n) { shape(a,"POINT2POINT requires an input file"); return; }
        i++;
        if (i<n && !among(a,i,"SOURCENAMES LAYOUTNAMES SAMEPORT")) i++;
        if (among(a,i,"SOURCENAMES LAYOUTNAMES")) {
            int source=word(a,i++,"SOURCENAMES");
            if (word(a,i,"CALIBREVIEW")) { if (!source) { invalid(a,"CALIBREVIEW requires SOURCENAMES"); return; } i++; }
        }
        if (word(a,i,"SAMEPORT")) { if (!among(a,++i,"OPEN SHORT")) { invalid(a,"expected OPEN or SHORT"); return; } i++; }
    } else return;
    if (i!=n) invalid(a,"unexpected or out-of-order report option");
}
static void results_db(Args *a) {
    size_t i,fmt=SIZE_MAX,compression=SIZE_MAX,strict=SIZE_MAX;
    unsigned seen=0; int oasis,gds,pipe;
    if (!a->n) return;
    if (word(a,0,"LIBNAME")) { if (a->n!=2) shape(a,"LIBNAME requires exactly one name"); return; }
    for (i=1;i<a->n;i++) {
        unsigned bit;
        if (among(a,i,"GDS GDS2 GDSII ASCII OASIS")) { bit=1; fmt=i; }
        else if (word(a,i,"INDEX")) { bit=2; if (!word(a,fmt,"OASIS")) { invalid(a,"INDEX requires OASIS"); return; } }
        else if (word(a,i,"NOVIEW")) { bit=4; if (!(seen&2)) { invalid(a,"NOVIEW requires INDEX"); return; } }
        else if (among(a,i,"PREFIX APPEND")) {
            bit=word(a,i,"PREFIX") ? 8u : 16u;
            if (++i==a->n) { shape(a,"expected a string after PREFIX or APPEND"); return; }
        } else if (among(a,i,"CBLOCK NOCBLOCK")) {
            bit=32; compression=i;
            if (word(a,i,"CBLOCK")&&among(a,i+1,"BEST_SPEED BEST_COMPRESSION")) i++;
        } else if (among(a,i,"STRICT NOSTRICT")) { bit=64; strict=i; }
        else if (word(a,i,"AUTOMAP")) bit=128;
        else if (word(a,i,"SNAPREDUCE")) bit=256;
        else if (among(a,i,"TOP COMBINE PSEUDO USER")) { bit=512; if (word(a,i,"USER")&&word(a,i+1,"MERGED")) i++; }
        else { invalid(a,"unrecognized results database option"); return; }
        if (seen&bit) { invalid(a,"duplicate results database setting"); return; }
        seen|=bit;
    }
    pipe=a->args[0].size>=5&&!memcmp(a->args[0].data,"PIPE ",5);
    oasis=word(a,fmt,"OASIS"); gds=among(a,fmt,"GDS GDS2 GDSII");
    if (!oasis && compression!=SIZE_MAX) invalid(a,"compression requires OASIS");
    if (!oasis && strict!=SIZE_MAX) invalid(a,"strictness requires OASIS");
    if (pipe&&!oasis&&!gds) invalid(a,"PIPE cannot output ASCII");
    if (pipe&&oasis&&(word(a,compression,"CBLOCK")||word(a,strict,"STRICT"))) invalid(a,"PIPE cannot use CBLOCK or STRICT");
    if ((seen&24)&&!oasis&&!gds) invalid(a,"PREFIX and APPEND require GDS or OASIS");
}
static void simple_values(Args *a) {
    Str k=a->key; size_t n=a->n,i=0;
    if (equals(k,"LVS IGNORE PORTS")) { if (n!=1||!among(a,0,"YES NO")) invalid(a,"expected YES or NO"); }
    else if (equals(k,"LVS SOFTCHK")) {
        if ((n>=2 && !among(a,1,"LOWER CONTACT UPPER"))||(n==3 && !word(a,2,"ALL"))) invalid(a,"expected a layer, optional side and optional ALL");
    } else if (equals(k,"LVS SPICE STRICT")) {
        if ((n&&!word(a,0,"WL"))||(n>=2&&!among(a,1,"NO YES NONE"))) invalid(a,"expected WL followed by NO, YES or NONE");
    } else if (equals(k,"LVS REPORT OPTION NONE")) { if (n) invalid(a,"NONE must appear alone"); }
    else if (equals(k,"LVS REPORT OPTION")) {
        for (i=0;i<n;i++) {
            if (word(a,i,"NONE") && n==1) return;
            if (!among(a,i,"A AV B BPE BPW BV BX C CV D E E1 EB EC EERC EO ES F FX G H I IM LPE LPW MC N NCA NE NOK NP NSC O P PG PMV R RA RD S SP SPE UP V W X XC XR Y")) {
                invalid(a,"unknown report option or NONE combined with other options"); return;
            }
        }
    } else if (equals(k,"DRC INCREMENTAL CONNECT")) {
        if (n!=2 || !word(a,0,"WARNING") || !among(a,1,"ENABLE DISABLE")) invalid(a,"expected YES/NO or WARNING ENABLE/DISABLE");
    } else if (equals(k,"DRC SUMMARY REPORT")||equals(k,"ERC SUMMARY REPORT")||equals(k,"ERC RESULTS DATABASE")) {
        if (!n) return;
        i=1;
        if (equals(k,"ERC RESULTS DATABASE")) { if (word(a,i,"ASCII")) i++; if (among(a,i,"TOP PSEUDO")) i++; }
        else { if (among(a,i,"APPEND REPLACE")) i++; if (word(a,i,"HIER")) i++; if (equals(k,"DRC SUMMARY REPORT")&&word(a,i,"EXECUTED")) i++; }
        if (i!=n) invalid(a,"unexpected or out-of-order report option");
    } else if (equals(k,"DRC RESULTS DATABASE PRECISION")) {
        if (n!=1 && n!=2) shape(a,"expected a positive number or two positive integers");
        else if (!number(a,0,POS|(n==2 ? INT_ONLY : 0)) || (n==2&&!number(a,1,POS|INT_ONLY))) invalid(a,"invalid precision");
    } else if (equals(k,"DRC MAGNIFY RESULTS")) {
        if (!n) return;
        if (among(a,0,"X Y")) {
            unsigned seen=0;
            for (i=0;i<n;i+=2) {
                unsigned bit=word(a,i,"X") ? 1u : word(a,i,"Y") ? 2u : 0u;
                if (!bit || (seen&bit) || !number(a,i+1,POS)) { invalid(a,"expected distinct X/Y axes with positive values"); return; }
                seen|=bit;
            }
        } else if (n>2) shape(a,"expected one value and optional PLACE");
        else if (!number(a,0,POS)||(n==2&&!word(a,1,"PLACE"))) invalid(a,"expected a positive value and optional PLACE");
    } else if (equals(k,"DRC MAGNIFY DENSITY")||equals(k,"DRC MAGNIFY NAR")) {
        if (n&&!number(a,0,POS)) invalid(a,"expected a positive value");
    } else if (equals(k,"DRC MAXIMUM RESULTS")||equals(k,"DRC MAXIMUM RESULTS NAR")||equals(k,"ERC MAXIMUM RESULTS")) {
        if (!n) return;
        i=equals(k,"DRC MAXIMUM RESULTS")&&word(a,0,"ESTIMATE");
        if (n!=i+1) shape(a,"expected exactly one limit");
        else if (!word(a,i,"ALL")&&!number(a,i,NONNEG|INT_ONLY)) invalid(a,"expected ALL or a non-negative integer");
    }
}
void directive_values(Doc *d,V *node,Str key,SvrfKnownVariable known,void *ctx) {
    Args a={d,node,key,NULL,0,known,ctx};
    V *args=get(node,"arguments"),*keys=get(node,"keywords");
    size_t i,n=svrf_count(args),nk=svrf_count(keys);
    int recognize=nk>=3 && equals(svrf_text(svrf_at(keys,0)),"LVS") &&
        equals(svrf_text(svrf_at(keys,1)),"RECOGNIZE") && equals(svrf_text(svrf_at(keys,2)),"GATES");
    size_t head=recognize ? nk-3 : 0;
    if (head>SIZE_MAX-n) longjmp(d->failure,SVRF_NO_MEMORY);
    a.n=head+n; a.args=alloc_array(d,a.n,sizeof(*a.args));
    for (i=0;i<head;i++) a.args[i]=svrf_text(svrf_at(keys,i+3));
    for (i=0;i<n;i++) {
        const V *v=svrf_at(args,i);
        if (is_node(v,N_NumberLiteral)||is_node(v,N_StringLiteral)) v=svrf_field(v,"value");
        else if (is_node(v,N_LayerRef)) v=svrf_field(v,"name");
        if (svrf_typeof(v)!=SVRF_NUMBER && svrf_typeof(v)!=SVRF_STRING) return;
        a.args[head+i]=upper(d,svrf_text(v));
    }
    if (recognize) gates(&a);
    else if (equals(key,"RESOLUTION")) {
        if ((n!=1 && n!=2) || !number(&a,0,POS|INT_ONLY) || (n==2 && !number(&a,1,POS|INT_ONLY)))
            invalid(&a,"RESOLUTION expects one or two positive grid integers");
    }
    else if (equals(key,"PEX NETLIST")) netlist(&a);
    else if (equals(key,"PEX REPORT")) pex_report(&a);
    else if (equals(key,"DRC RESULTS DATABASE")) results_db(&a);
    else simple_values(&a);
}
