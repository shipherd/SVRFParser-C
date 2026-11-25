#ifndef SVRF_H
#define SVRF_H

#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct svrf_result svrf_result;
typedef struct svrf_value svrf_value;
typedef struct svrf_manifest svrf_manifest;
typedef struct { const char *data; size_t size; } svrf_string;
typedef struct { size_t byte, offset, line, column; } svrf_position;
typedef struct { svrf_position begin, end; } svrf_span;
typedef enum { SVRF_OK, SVRF_LEX_ERROR, SVRF_PARSE_ERROR, SVRF_IO_ERROR,
               SVRF_NO_MEMORY, SVRF_LIMIT, SVRF_BAD_ARGUMENT } svrf_status;
typedef enum { SVRF_NULL, SVRF_BOOL, SVRF_NUMBER, SVRF_STRING, SVRF_ARRAY, SVRF_NODE } svrf_type;
typedef enum { SVRF_WARNING, SVRF_ERROR } svrf_severity;
typedef struct {
    svrf_string filename, source;
    svrf_span span;
    const svrf_string *include_stack;
    size_t include_depth;
} svrf_location;
typedef struct {
    const char *code;
    svrf_string message;
    svrf_severity severity;
    svrf_span span;
    svrf_location origin;
    svrf_string symbol;
    const char *reference_context;
    size_t occurrences;
} svrf_diagnostic;
typedef struct {
    size_t raw_unresolved, deduped_unresolved, manifest_resolved, remaining_unresolved;
} svrf_policy_counts;
typedef struct {
    int strict;
    size_t max_nesting; /* 0 selects the library default. */
} svrf_options;
/* A reader returns borrowed views valid until its next call. The identity is
   used for cycle detection; hosts may canonicalize symlinks here. */
typedef svrf_status (*svrf_include_reader)(void *context, svrf_string path,
    svrf_string *bytes, svrf_string *identity);
typedef struct {
    svrf_options parser;
    const char *run_directory;
    const char *filename;
    int skip_includes, ignore_commented_includes;
    svrf_include_reader reader;
    void *reader_context;
    int practical, keep_unclassified;
    const svrf_manifest *manifest;
    const char *const *companion_paths; /* host-enumerated candidates; no extension filter */
    size_t companion_count;
} svrf_validation_options;

/* The result owns the input and every view returned from it. On failure,
   *out can still contain diagnostics; always call svrf_free(*out). */
svrf_status svrf_parse(const char *bytes, size_t size, const svrf_options *options, svrf_result **out);
svrf_status svrf_parse_file(const char *path, const svrf_options *options, svrf_result **out);
svrf_status svrf_validate(const char *bytes, size_t size, const svrf_validation_options *options, svrf_result **out);
svrf_status svrf_validate_file(const char *path, const svrf_validation_options *options, svrf_result **out);
int svrf_valid(const svrf_result *result);
svrf_status svrf_manifest_parse(const char *json,size_t size,svrf_manifest **out);
svrf_status svrf_manifest_read(const char *path,svrf_manifest **out);
void svrf_manifest_free(svrf_manifest *manifest);
svrf_policy_counts svrf_policy(const svrf_result *result);
const svrf_value *svrf_resolved_symbols(const svrf_result *result);
svrf_location svrf_locate(const svrf_result *result, svrf_span aggregate);
void svrf_free(svrf_result *result);
const svrf_value *svrf_root(const svrf_result *result);
size_t svrf_diagnostic_count(const svrf_result *result);
const svrf_diagnostic *svrf_diagnostic_at(const svrf_result *result, size_t index);

svrf_type svrf_typeof(const svrf_value *value);
const char *svrf_node_kind(const svrf_value *value);
svrf_span svrf_node_span(const svrf_value *value);
const svrf_value *svrf_field(const svrf_value *node, const char *name);
size_t svrf_count(const svrf_value *value); /* array items or node fields */
const svrf_value *svrf_at(const svrf_value *value, size_t index);
const char *svrf_field_name(const svrf_value *node, size_t index);
svrf_string svrf_text(const svrf_value *value); /* string or number spelling */
int svrf_boolean(const svrf_value *value);
typedef enum { SVRF_VISIT_CHILDREN, SVRF_SKIP_CHILDREN, SVRF_STOP } svrf_visit;
typedef svrf_visit (*svrf_visitor)(void *context,const svrf_value *node);
/* Preorder, nodes only; SVRF_STOP is a successful early return. */
svrf_status svrf_walk(const svrf_value *root,svrf_visitor visitor,void *context);
size_t svrf_feature_count(const svrf_result *result,const char *name);
size_t svrf_profile_size(const svrf_result *result); /* distinct matched features */
int svrf_write_profile(FILE *stream,const svrf_result *result); /* validation profile */
svrf_string svrf_source(const svrf_result *result, svrf_span span);
svrf_string svrf_input(const svrf_result *result); /* original, unexpanded input */
int svrf_write_json(FILE *stream, const svrf_value *value); /* 0 on success */
int svrf_write_json_with_spans(FILE *stream,const svrf_value *value);
int svrf_write_svrf(FILE *stream, const svrf_value *node); /* canonical SVRF */
int svrf_write_diagnostics(FILE *stream, const svrf_result *result); /* JSON */
int svrf_write_diagnostics_with_origins(FILE *stream,const svrf_result *result); /* includes file paths and stacks */

#ifdef __cplusplus
}
#endif
#endif
