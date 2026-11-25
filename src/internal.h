#ifndef SVRF_INTERNAL_H
#define SVRF_INTERNAL_H
#include "svrf.h"
#include <setjmp.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef svrf_result Doc;
typedef svrf_value V;
typedef svrf_string Str;
typedef svrf_position Pos;
typedef svrf_span Span;
typedef enum {
#define NODE(id, ...) N_##id,
#include "nodes.inc"
#undef NODE
    N_COUNT
} Kind;
struct svrf_value { svrf_type type; };
typedef struct { V v; Kind kind; Span span; V *fields[]; } Node;
typedef struct { V v; size_t n, cap; V **items; } List;
typedef struct { V v; int quoted; Str s; } Atom;
typedef struct Page Page;
typedef struct Sources Sources;
typedef struct Hidden Hidden;
typedef struct Temp { struct Temp *next; void *data; } Temp;
typedef struct { Page *page; size_t used; } Mark;
struct svrf_result {
    char *src;
    char *input;
    Str filename;
    Sources *sources;
    size_t size, input_size;
    V *root;
    svrf_diagnostic *diag;
    size_t nd, dc;
    Page *pages;
    Temp *temps;
    svrf_options options;
    int validating, valid;
    Hidden *hidden;
    svrf_policy_counts policy;
    V *resolved;
    size_t *feature_counts;
    size_t matched_features;
    jmp_buf failure;
};
typedef struct { const char *text; uint64_t flags; int bp; } Word;
#include "flags.inc"
typedef enum { T_END, T_NL, T_ID, T_NUM, T_STR, T_SYM, T_PP, T_AT, T_PAYLOAD, T_TVF, T_BAD,
               T_TVF_HEADER, T_TVF_TCL, T_TVF_UNCLOSED } Tag;
typedef struct { Pos a, b; const Word *word; Tag tag; } Token;
typedef struct Handler { jmp_buf jump; } Handler;
typedef struct MacroArity { struct MacroArity *next; Str name; size_t count; } MacroArity;
typedef enum { TOP, RULE, MACRO, PROPERTY, DFM_FILL, DFM_MAT, PERC, RATIO_CLAUSE } Mode;
typedef struct { size_t end, ceiling, claimed; Mode mode; int expression; } StatementWindow;
typedef struct {
    Doc *d;
    Token *t;
    size_t i, n, limit, depth;
    int probe;
    Handler *handler;
    MacroArity *arities;
    StatementWindow window;
} Parser;
typedef enum { LAYER, SCALAR, MODIFIER, DFM_EXPR } Context;

extern const char *const kind_names[];
extern const char *const *const field_names[];
extern const size_t field_counts[];
void *alloc_mem(Doc *d, size_t size);
void *alloc_array(Doc *d, size_t n, size_t elem);
size_t doubled(Doc *d, size_t cap, size_t elem);
Mark arena_mark(Doc *d);
void arena_reset(Doc *d, Mark mark);
Temp *temp_new(Doc *d);
void temp_resize(Doc *d, Temp *t, size_t size);
void temp_drop(Doc *d, Temp *t);
Str lit(const char *s);
Str sub(Str s, size_t a, size_t b);
int equal(Str a, Str b);
int equals(Str a, const char *b);
Str upper(Doc *d, Str s);
Str join(Doc *d, Str a, Str b);
V *strv(Doc *d, Str s);
V *quotedv(Doc *d, Str s);
V *numv(Doc *d, Str s);
V *boolv(int value);
V *list(Doc *d);
void add(Doc *d, V *array, V *item);
V *node(Doc *d, Kind kind, Span span);
void field(V *n, const char *key, V *val);
V *get(V *n, const char *key);
V *array_field(Doc *d, V *n, const char *key);
int is_node(const V *v, Kind k);
void diagnostic(Doc *d, const char *code, Str msg, svrf_severity level, Span span);
const Word *lookup(Str raw);
int alpha_(unsigned char c);
int digit_(unsigned char c);
size_t utf8_width(const unsigned char *s,size_t n,int *valid);
Temp *lex(Doc *d, Pos start, size_t end, int recover, Token **out, size_t *n, size_t *bad);
void advance_position(const unsigned char *s,Pos *p,size_t end);
V *named_dfm_spec(Parser *p);
Str raw(const Parser *p, size_t i);
Str spelling(const Parser *p, size_t i);
Str decoded(Doc *d, Str s);
int at(const Parser *p, size_t i, const char *s);
int has(const Parser *p, size_t i, uint64_t flags);
size_t nonl(const Parser *p, size_t i);
Span range(const Parser *p, size_t a, size_t end);
void enter(Parser *p);
void leave(Parser *p);
V *program(Parser *p);
V *expr(Parser *p, int bp, Context ctx);
V *macro_invocation(Parser *p,int dv_operand);
int device_option(const Parser *p,size_t i);
int can_expr(const Parser *p, size_t i);
size_t name_end(const Parser *p, size_t i);
Str name(Parser *p, int preserve_case);
void syntax(Parser *p, const char *msg);
int take(Parser *p,const char *s);
void expect(Parser *p,const char *s);
int part(const Parser *p,size_t i);
int op_start(const Parser *p,size_t i);
typedef struct { const char *words[5], *name, *strategy; } OperationSpec;
const OperationSpec *operation_at(const Parser *p,size_t a,size_t *end);
int compound_modifier_at(const Parser *p,size_t i);
size_t rule_brace(const Parser *p,size_t i);
size_t unit_end(const Parser *p,size_t i,Mode mode,int expression);
void statement_lookahead(const Parser *p,Parser *look);
void claim_token(Parser *p,const Parser *look,size_t token);
enum { PACK_SKIPPED=3, PACK_GAPS }; /* PACK_GAPS retains token adjacency, including in filenames. */
Str pack(Parser *p,size_t a,size_t b,int spaces,int decode,int caps);
V *operation_clause(Parser *p,size_t a,size_t b);
V *scalar(Parser *p);
V *pair(Doc *d,V *a,V *b);
V *sequence(Parser *p,Mode mode,const char *close,int branch);
int starts_line(const Parser *p,size_t i);
int domain_item(const Parser *p,size_t i,Mode mode);
V *domain_statement(Parser *p,Mode mode);
V *domain_header(Parser *p,int perc);
int fill_continuation(V *n,int previous);
svrf_status read_bytes(const char *path,char **out,size_t *len);
void expand_source(Doc *d,const svrf_validation_options *options);
void validate_tree(Doc *d);
void record_opaque(Doc *d,V *n);
void apply_policy(Doc *d,const svrf_validation_options *opts);
void build_profile(Doc *d);
int manifest_matches(const svrf_manifest *m,Str filename,Str symbol);
Str normalized_path(Doc *d,Str path);
int same_file(Str a,Str b);
int pathlike(Str s);
int is_document(const Doc *d,Str id);
typedef int (*SvrfKnownVariable)(void *ctx,Str name);
void directive_values(Doc *d,V *node,Str key,SvrfKnownVariable known,void *ctx);
typedef enum { M_NONE,M_OPERATION,M_STATEMENT,M_CLOSED } ManualRoute;
typedef struct {
    const char *word; size_t first,count; const char *name,*forms; ManualRoute route; unsigned min_args;
} ManualCommand;
const ManualCommand *manual_at(const Parser *p,size_t start,size_t *end);
int manual_option(const ManualCommand *m,const V *args,Str next);
int defaults_match(const V *args,Str next,int quoted,int partial);
void manual_validate(Doc *d,V *v);
size_t closing_crypt(const unsigned char *s,size_t i,size_t n);
typedef enum { TVF_DONE, TVF_LITERAL, TVF_TCL, TVF_UNCLOSED } TvfPart;
int tvf_script(Str s);
int pathchk_option(const Parser *p,size_t i);
TvfPart tvf_next(Str s,size_t *cursor,size_t *begin,size_t *end);
int tvf_bounds(const unsigned char *s,size_t i,size_t n,size_t *open,size_t *end);
#define PREFIX_FLAGS (F_GENERIC_PREFIX_OPS|F_UNARY_OPS|F_PREFIX_BOOLEAN_OPS|F_MEASUREMENT_OPS|F_EDGE_BINARY_PREFIX_OPS)
#endif
