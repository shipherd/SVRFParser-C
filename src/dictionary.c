#include "internal.h"

static const ManualCommand trie[]={
#include "dictionary.inc"
};

static int compare(Str s,const char *word,size_t n) {
    size_t i;
    for (i=0;i<s.size && i<n;i++) {
        unsigned char c=(unsigned char)s.data[i];
        if (c>='a' && c<='z') c=(unsigned char)(c-'a'+'A');
        if (c!=(unsigned char)word[i]) return (int)c-(unsigned char)word[i];
    }
    return s.size<n ? -1 : s.size!=n;
}
static const ManualCommand *step(const ManualCommand *m,Str word) {
    size_t lo=m->first,hi=lo+m->count;
    while (lo<hi) {
        size_t mid=lo+(hi-lo)/2;
        int c=compare(word,trie[mid].word,strlen(trie[mid].word));
        if (!c) return trie+mid;
        if (c<0) hi=mid; else lo=mid+1;
    }
    return NULL;
}
const ManualCommand *manual_at(const Parser *p,size_t i,size_t *end) {
    const ManualCommand *m=trie,*result=NULL;
    while (i<p->limit && p->t[i].tag==T_ID && m->count) {
        const ManualCommand *next=p->t[i].word ? step(m,lit(p->t[i].word->text)) : NULL;
        m=next ? next : step(m,raw(p,i));
        if (!m) break;
        if (m->name) { result=m; *end=i+1; }
        size_t j=nonl(p,i+1);
        if (j>i+1 && (at(p,j+1,"=")||at(p,j+1,"{"))) break;
        i=j;
    }
    return result;
}
static Str item(const V *keys,const V *args,size_t i) {
    size_t nk=svrf_count(keys);
    const V *v=i<nk ? svrf_at(keys,i) : svrf_at(args,i-nk);
    return svrf_typeof(v)==SVRF_STRING && !((const Atom *)v)->quoted ? svrf_text(v) : (Str){0};
}
enum { EXACT=1, PREFIX=2, LENGTH=4 };
static int forms(const ManualCommand *m,const V *keys,const V *args,size_t skip,Str next) {
    const char *s=m->forms;
    int result=0;
    size_t actual=svrf_count(keys)+svrf_count(args)-skip,n=actual+(next.size!=0);
    if (!s) return 0;
    for (;;) {
        size_t j=0; int good=1;
        while (*s && *s!=';') {
            const char *word=s;
            while (*s && *s!=';' && *s!=' ') s++;
            if (j<n && compare(j==actual ? next : item(keys,args,skip+j),word,(size_t)(s-word))) good=0;
            j++; if (*s==' ') s++;
        }
        if (j==n) result|=LENGTH;
        if (good && j>=n) result|=PREFIX;
        if (good && j==n) return result|EXACT;
        if (!*s) return result;
        s++;
    }
}
int manual_option(const ManualCommand *m,const V *args,Str next) {
    return (forms(m,NULL,args,0,next)&PREFIX)!=0;
}
typedef struct { const char *group; size_t n; const char *words[3]; } DefaultOption;
static const DefaultOption default_options[]={
#include "defaults.inc"
};
static Str default_word(const V *args,size_t i,Str next,int quoted) {
    return i==svrf_count(args) ? (quoted ? (Str){0} : next) : item(NULL,args,i);
}
int defaults_match(const V *args,Str next,int quoted,int partial) {
    size_t n=svrf_count(args)+(partial!=0),start=1,i,k,j;
    const char *group;
    unsigned char good[4]={0};
    Str first=default_word(args,0,next,quoted);
    if (equals(first,"RDB")) {
        Str second=n>1 ? default_word(args,1,next,quoted) : (Str){0};
        if (equals(second,"GDS") || equals(second,"OASIS")) { group="LAYOUT"; start=2; }
        else group="RDB";
    } else if (equals(first,"FILL")) group="FILL";
    else if (equals(first,"DV")) group="DV";
    else return 0;
    if (n==start) return partial;
    good[n%4]=1;
    for (i=n;i-- > start;) {
        good[i%4]=0;
        for (k=0;k<sizeof(default_options)/sizeof(*default_options);k++) {
            const DefaultOption *o=default_options+k;
            if (strcmp(group,o->group) || (i+o->n>n ? !partial : !good[(i+o->n)%4])) continue;
            for (j=0;j<o->n && i+j<n;j++)
                if (*o->words[j]!='*' && !equals(default_word(args,i+j,next,quoted),o->words[j])) break;
            if (j==o->n || i+j==n) { good[i%4]=1; break; }
        }
    }
    return good[start%4];
}
void manual_validate(Doc *d,V *v) {
    const V *keys=get(v,"keywords"),*args=get(v,"arguments");
    size_t i,n=svrf_count(keys)+svrf_count(args),end=0;
    const ManualCommand *m=trie,*last=NULL;
    for (i=0;i<n && m->count;i++) {
        m=step(m,item(keys,args,i)); if (!m) break;
        if (m->name) { last=m; end=i+1; }
    }
    if (last && n-end<last->min_args) {
        diagnostic(d,"semantic.directive.missing_argument",join(d,lit("Missing arguments for "),lit(last->name)),
                   SVRF_ERROR,svrf_node_span(v));
    } else if (last && !strcmp(last->name,"DFM DEFAULTS") && !defaults_match(args,(Str){0},0,0)) {
        diagnostic(d,"semantic.directive.invalid_value",lit("Invalid options for DFM DEFAULTS"),SVRF_ERROR,svrf_node_span(v));
    } else if (last && last->forms) {
        int ok=forms(last,keys,args,end,(Str){0});
        if (!(ok&EXACT)) diagnostic(d,end==n ? "semantic.directive.missing_argument" :
                    ok&LENGTH ? "semantic.directive.invalid_value" : "semantic.directive.argument_shape",
                    join(d,lit("Invalid arguments for "),lit(last->name)),SVRF_ERROR,svrf_node_span(v));
    }
}
