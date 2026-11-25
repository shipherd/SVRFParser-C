#include "internal.h"

static const struct { const char *key; Word word; } words[] = {
#include "words.inc"
};
int alpha_(unsigned char c) { return (c>='a'&&c<='z') || (c>='A'&&c<='Z') || c=='_'; }
int digit_(unsigned char c) { return c>='0' && c<='9'; }
static unsigned char fold(unsigned char c) { return c>='a'&&c<='z' ? (unsigned char)(c-32) : c; }
static int icmp(Str s,const char *u) {
    size_t i;
    for (i=0;i<s.size && u[i];i++) {
        int diff=(int)fold((unsigned char)s.data[i])-(unsigned char)u[i];
        if (diff) return diff;
    }
    return i<s.size ? 1 : -(int)(unsigned char)u[i];
}
const Word *lookup(Str s) {
    size_t lo=0,hi=sizeof(words)/sizeof(*words);
    while (lo<hi) {
        size_t mid=lo+(hi-lo)/2;
        int c=icmp(s,words[mid].key);
        if (!c) return &words[mid].word;
        if (c<0) hi=mid; else lo=mid+1;
    }
    return NULL;
}
/* Invalid UTF-8 consumes the longest prefix that could start a scalar, as
   in the reference file decoder's replacement-error mode. */
size_t utf8_width(const unsigned char *s,size_t n,int *valid) {
    unsigned c=s[0], lo=128,hi=191;
    size_t len=1,i;
    *valid=1;
    if (c<128) return 1;
    if (c>=194 && c<=223) len=2;
    else if (c>=224 && c<=239) { len=3; if (c==224) lo=160; if (c==237) hi=159; }
    else if (c>=240 && c<=244) { len=4; if (c==240) lo=144; if (c==244) hi=143; }
    else { *valid=0; return 1; }
    for (i=1;i<len;i++) {
        if (i>=n || s[i]<lo || s[i]>hi) { *valid=0; return i; }
        lo=128; hi=191;
    }
    return len;
}
void advance_position(const unsigned char *s,Pos *p,size_t end) {
    while (p->byte<end) {
        unsigned c=s[p->byte++];
        p->offset++;
        if (c=='\r' || c=='\n') {
            if (c=='\r' && p->byte<end && s[p->byte]=='\n') { p->byte++; p->offset++; }
            p->line++; p->column=1;
        } else {
            if (c>=128) {
                int valid;
                p->byte+=utf8_width(s+p->byte-1,end-p->byte+1,&valid)-1;
            }
            p->column++;
        }
    }
}
typedef struct { Doc *d; Temp *mem; size_t n,cap; } Tokens;
static void emit(Tokens *v,Pos a,Pos b,Tag tag,const Word *w) {
    Token *t;
    if (v->n==v->cap) {
        v->cap=doubled(v->d,v->cap,sizeof(Token));
        temp_resize(v->d,v->mem,v->cap*sizeof(Token));
    }
    t=(Token *)v->mem->data+v->n++;
    t->a=a; t->b=b; t->tag=tag; t->word=w;
}
static int newline(unsigned c) { return c=='\r'||c=='\n'; }
static size_t nl_end(const unsigned char *s,size_t i,size_t n) {
    return i+1+(s[i]=='\r' && i+1<n && s[i+1]=='\n');
}
size_t closing_crypt(const unsigned char *s,size_t i,size_t n) {
    while (i<n) {
        size_t j=i;
        while (j<n && (s[j]==' '||s[j]=='\t')) j++;
        if (n-j>=9 && !icmp((Str){(const char *)s+j,9},"#ENDCRYPT") &&
            (j+9==n || !(alpha_(s[j+9])||digit_(s[j+9])))) return i;
        while (j<n && !newline(s[j])) j++;
        i=j<n ? nl_end(s,j,n) : n;
    }
    return n;
}
static size_t white(const unsigned char *s,size_t i,size_t n) {
    while (i<n && (s[i]==' '||s[i]=='\t'||s[i]=='\r'||s[i]=='\n'||s[i]=='\f')) i++;
    return i;
}
static int head_word(const unsigned char *s,size_t i,size_t n,const char *w) {
    size_t len=strlen(w);
    return n-i>len && !icmp((Str){(const char *)s+i,len},w) && white(s,i+len,n)>i+len;
}
int tvf_bounds(const unsigned char *s,size_t i,size_t n,size_t *open,size_t *end) {
    size_t a;
    if (!head_word(s,i,n,"TVF")) return 0;
    i=white(s,i+3,n); if (!head_word(s,i,n,"FUNCTION")) return 0;
    i=white(s,i+8,n);
    if (head_word(s,i,n,"EDGE")) i=white(s,i+4,n);
    else if (head_word(s,i,n,"ERROR")) i=white(s,i+5,n);
    a=i;
    if (i<n && (s[i]=='"'||s[i]=='\'')) {
        unsigned char quote=s[i++];
        while (i<n && s[i]!=quote) { if (s[i]=='\\' && i+1<n) i++; i++; }
        if (i==n) return 0;
        i++;
    } else while (i<n && white(s,i,n)==i && s[i]!='[' && s[i]!=']' && s[i]!='{' && s[i]!='}') i++;
    if (i==a) return 0;
    i=white(s,i,n); if (i==n || s[i]!='[') return 0;
    a=i; i=white(s,i+1,n); if (n-i<2 || s[i]!='/' || s[i+1]!='*') return 0;
    *open=a; i+=2;
    while (n-i>=2 && !(s[i]=='*' && s[i+1]=='/')) i++;
    if (n-i<2) { *end=SIZE_MAX; return 1; }
    i=white(s,i+2,n); *end=i<n && s[i]==']' ? i+1 : SIZE_MAX; return 1;
}
static int suffix_ok(const unsigned char *s,size_t i,size_t n) {
    return i==n || (!alpha_(s[i]) && s[i]!='.');
}
static size_t number_end(const unsigned char *s,size_t i,size_t n) {
    size_t j=i,k,min,exp;
    while (j<n && digit_(s[j])) j++;
    if (j>i && j<n && alpha_(s[j])) {
        k=j+1;
        if (fold(s[j])!='E') return i;
        if (k<n && (s[k]=='+'||s[k]=='-')) k++;
        if (k==n || !digit_(s[k])) return i;
    }
    k=j;
    if (k<n && s[k]=='.') {
        k++; min=k+(i==j);
        while (k<n && digit_(s[k])) k++;
    } else min=i+1;
    if (k<min) return i;
    if (k<n && fold(s[k])=='E') {
        size_t first=k+1;
        if (first<n && (s[first]=='+'||s[first]=='-')) first++;
        exp=first;
        while (exp<n && digit_(s[exp])) exp++;
        if (exp>first && suffix_ok(s,exp,n)) return exp;
        if (exp-first>1) return exp-1;
    }
    if (suffix_ok(s,k,n)) return k;
    if (k>min) return k-1;
    if (j>i && suffix_ok(s,j,n)) return j;
    return j>i+1 ? j-1 : i;
}
int tvf_script(Str s) {
    return s.size>=5 && !icmp(sub(s,0,5),"#!TVF") &&
           (s.size==5 || (s.data[5] && strchr(" \t\r\n",s.data[5])));
}
/* Only literal commands at a known Tcl command boundary may contribute SVRF. */
TvfPart tvf_next(Str s,size_t *cursor,size_t *begin,size_t *end) {
    size_t i=*cursor,j,depth;
    const char *p=s.data;
    for (;;) {
        while (i<s.size && p[i] && strchr(" \t\r\n;",p[i])) i++;
        *begin=i;
        if (i==s.size) return TVF_DONE;
        if (p[i]!='#') break;
        while (i<s.size && !newline((unsigned char)p[i])) i++;
        if (p[i-1]=='\\') return TVF_TCL;
    }
    if (s.size-i>=2 && p[i]==':' && p[i+1]==':') i+=2;
    if (s.size-i<14 || memcmp(p+i,"tvf::VERBATIM",13)) return TVF_TCL;
    i+=13;
    if (p[i]!=' ' && p[i]!='\t') return TVF_TCL;
    while (i<s.size && (p[i]==' ' || p[i]=='\t')) i++;
    if (i==s.size || p[i++]!='{') return TVF_TCL;
    j=i; depth=1;
    while (i<s.size && depth) {
        char ch=p[i++];
        if (ch=='\\' && i<s.size) {
            if (newline((unsigned char)p[i])) return TVF_TCL;
            i++;
        } else if (ch=='{') depth++;
        else if (ch=='}') depth--;
    }
    if (depth) return TVF_UNCLOSED;
    *end=i-1;
    while (i<s.size && (p[i]==' ' || p[i]=='\t')) i++;
    if (i<s.size && p[i]!=';' && !newline((unsigned char)p[i])) return TVF_TCL;
    *begin=j; *cursor=i; return TVF_LITERAL;
}
static Pos lex_range(Tokens *v,Pos pos,size_t n,int recover,size_t *bad) {
    Doc *d=v->d;
    size_t tvf_open=SIZE_MAX,tvf_end=SIZE_MAX;
    const unsigned char *s=(const unsigned char *)d->src;
    while (pos.byte<n) {
        size_t i=pos.byte,j=i+1,k;
        unsigned char c=s[i];
        unsigned next=j<n ? s[j] : 0;
        Pos a=pos;
        Tag tag=T_BAD;
        const Word *word=NULL;
        if (c==' '||c=='\t'||c=='\f') {
            while (j<n && (s[j]==' '||s[j]=='\t'||s[j]=='\f')) j++;
            advance_position(s,&pos,j); continue;
        }
        if (i==tvf_open) { tag=tvf_end==SIZE_MAX ? T_BAD : T_TVF; j=tvf_end==SIZE_MAX ? n : tvf_end; tvf_open=SIZE_MAX; }
        else if (newline(c)) { tag=T_NL; j=nl_end(s,i,n); }
        else if (c=='/' && next=='/') {
            while (j<n && !newline(s[j])) j++;
            advance_position(s,&pos,j); continue;
        } else if (c=='/' && next=='*') {
            k=j+1;
            while (k+1<n && !(s[k]=='*'&&s[k+1]=='/')) k++;
            if (k+1<n) { advance_position(s,&pos,k+2); continue; }
            tag=T_SYM;
        } else if (c=='"'||c=='\'') {
            tag=T_STR;
            while (j<n && !newline(s[j])) {
                unsigned ch=s[j++];
                if (ch==c) break;
                if (ch=='\\' && j<n) j=newline(s[j]) ? nl_end(s,j,n) : j+1;
            }
        } else if (c=='#' && alpha_((unsigned char)next)) {
            tag=T_PP;
            while (j<n && (alpha_(s[j])||digit_(s[j]))) j++;
        } else if ((digit_(c)||c=='.') && (k=number_end(s,i,n))>i) { tag=T_NUM; j=k; }
        else if (alpha_(c)||digit_(c)) {
            tag=T_ID;
            while (j<n && (alpha_(s[j])||digit_(s[j])||s[j]=='.')) j++;
            if (j<n && s[j]=='?') j++;
            if (j-i==3 && fold(c)=='T') tvf_bounds(s,i,n,&tvf_open,&tvf_end);
        } else if (c=='@') {
            tag=T_AT; while (j<n && !newline(s[j])) j++;
        } else if (((c=='<'||c=='>'||c=='='||c=='!')&&next=='=') ||
                   ((c=='&'||c=='|'||c==':')&&next==c)) { tag=T_SYM; j++; }
        else if (c && strchr("{}[](),=<>+-*/^%?:$~!;.",c)) tag=T_SYM;
        else if (c>=128) { int valid; j=i+utf8_width(s+i,n-i,&valid); }
        if (tag==T_ID || tag==T_SYM) word=lookup((Str){d->src+i,j-i});
        advance_position(s,&pos,j);
        emit(v,a,pos,tag,word);
        if (tag==T_BAD) {
            (*bad)++;
            if (!recover) {
                diagnostic(d,"lexer.unexpected_character",lit("Unexpected character"),SVRF_ERROR,(Span){a,pos});
                longjmp(d->failure,SVRF_LEX_ERROR);
            }
        }
        if (tag==T_PP && (j-i==8) && (!icmp((Str){d->src+i,8},"#ENCRYPT") ||
                                        !icmp((Str){d->src+i,8},"#DECRYPT"))) {
            size_t end=closing_crypt(s,j,n),body=end;
            if (j<end && newline(s[j])) advance_position(s,&pos,nl_end(s,j,end));
            if (end<n && body>pos.byte && newline(s[body-1])) {
                if (s[--body]=='\n' && body>pos.byte && s[body-1]=='\r') body--;
            }
            a=pos;
            if (pos.byte<body) { advance_position(s,&pos,body); emit(v,a,pos,T_PAYLOAD,NULL); }
            advance_position(s,&pos,end);
        }
    }
    return pos;
}
Temp *lex(Doc *d,Pos pos,size_t n,int recover,Token **out,size_t *count,size_t *bad) {
    Tokens v={d,temp_new(d),0,0};
    const unsigned char *s=(const unsigned char *)d->src;
    Str input={d->src,n};
    *bad=0;
    if (!pos.byte && !recover && tvf_script(input)) {
        size_t cursor=0,begin,end;
        TvfPart kind;
        Pos header=pos;
        advance_position(s,&pos,5); emit(&v,header,pos,T_TVF_HEADER,NULL);
        while ((kind=tvf_next(input,&cursor,&begin,&end))==TVF_LITERAL) {
            advance_position(s,&pos,begin);
            pos=lex_range(&v,pos,end,0,bad); emit(&v,pos,pos,T_NL,NULL);
        }
        if (kind!=TVF_DONE) {
            Pos first;
            advance_position(s,&pos,begin); first=pos;
            /* A one-character diagnostic, with character rather than byte columns. */
            if (s[begin]>=128) { int valid; begin+=utf8_width(s+begin,n-begin,&valid); }
            else begin++;
            advance_position(s,&pos,begin);
            emit(&v,first,pos,kind==TVF_TCL ? T_TVF_TCL : T_TVF_UNCLOSED,NULL);
        }
        advance_position(s,&pos,n);
    } else pos=lex_range(&v,pos,n,recover,bad);
    emit(&v,pos,pos,T_END,NULL);
    *out=v.mem->data; *count=v.n;
    return v.mem;
}
Str raw(const Parser *p,size_t i) {
    const Token *t=&p->t[i];
    Str s={p->d->src+t->a.byte,t->b.byte-t->a.byte}; return s;
}
Str decoded(Doc *d,Str s) {
    size_t i=1,n=0;
    char *out;
    if (!s.size) return s;
    if (!memchr(s.data,'\\',s.size)) {
        return sub(s,1,s.size-(s.size>1 && s.data[s.size-1]==s.data[0]));
    }
    out=alloc_mem(d,s.size);
    while (i<s.size) {
        char ch=s.data[i++];
        if (ch==s.data[0]) break;
        if (ch=='\\' && i<s.size) {
            ch=s.data[i++];
            if (ch=='n') ch='\n';
            else if (ch=='r') ch='\r';
            else if (ch=='t') ch='\t';
            else if (ch=='\r') { ch='\n'; if (i<s.size && s.data[i]=='\n') i++; }
        }
        out[n++]=ch;
    }
    return (Str){out,n};
}
Str spelling(const Parser *p,size_t i) {
    const Token *t=p->t+i;
    if (t->word) return lit(t->word->text);
    if (t->tag==T_STR) return decoded(p->d,raw(p,i));
    if (t->tag==T_ID || t->tag==T_PP) return upper(p->d,raw(p,i));
    return raw(p,i);
}
int at(const Parser *p,size_t i,const char *s) {
    const Token *t;
    if (i>=p->limit) return 0;
    t=p->t+i;
    if (t->tag!=T_ID && t->tag!=T_SYM && t->tag!=T_PP) return 0;
    return t->word ? !strcmp(t->word->text,s) : !icmp(raw(p,i),s);
}
int has(const Parser *p,size_t i,uint64_t f) {
    return i<p->limit && p->t[i].word && (p->t[i].word->flags&f)!=0;
}
size_t nonl(const Parser *p,size_t i) { while (i<p->limit && p->t[i].tag==T_NL) i++; return i; }
Span range(const Parser *p,size_t i,size_t end) {
    Span s={p->t[i].a, end>i ? p->t[end-1].b : p->t[i].a}; return s;
}
