#ifndef SPEEDTEST_JSON_H
#define SPEEDTEST_JSON_H

/*
 * Bounded JSON reader for the CAICT control plane and a string escaper for
 * the state file. The parser is a small recursive-descent implementation; it
 * caps nesting at 64 levels and stores numbers as their original literals so
 * integer fields such as `port` survive without floating-point rounding.
 */

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

typedef enum {
    JSON_NULL,
    JSON_BOOL,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT,
} json_type_t;

/* Opaque DOM node; free the whole tree with json_free(). */
typedef struct json_value json_value;

/* Parses one complete document. Returns NULL on malformed input or OOM. */
json_value *json_parse(const char *text, size_t len);
void json_free(json_value *v);

json_type_t json_type_of(const json_value *v);
/* Return NULL when the node has a different type. */
const char *json_string(const json_value *v);
const char *json_number(const json_value *v);
size_t json_array_len(const json_value *v);
const json_value *json_array_get(const json_value *v, size_t index);
/* Linear lookup; returns NULL when the key is absent. */
const json_value *json_object_get(const json_value *v, const char *key);

/* Copies a scalar field (string, number or bool) as text. */
bool json_field_text(const json_value *v, const char *key, char *out, size_t outlen);

/* Appends a JSON string literal with escaping. */
bool json_escape_append(sbuf_t *b, const char *s);

#endif
