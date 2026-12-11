/* Bounded JSON parser and JSON string escaper. */
#include "json.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Bounds recursion so hostile input cannot exhaust the stack. */
#define JSON_MAX_DEPTH 64

/*
 * DOM node. Strings and numbers share `text`; numbers keep their literal
 * spelling so integer fields (ports, ids) do not lose precision.
 */
struct json_value {
    json_type_t type;
    union {
        bool boolean;
        char *text; /* JSON_STRING value or JSON_NUMBER literal */
        struct {
            json_value **items;
            size_t len;
            size_t cap;
        } array;
        struct {
            char **keys;
            json_value **values;
            size_t len;
            size_t cap;
        } object;
    } u;
};

/*
 * Cursor over one input buffer. `depth` bounds recursion; `failed` turns all
 * subsequent parse attempts into NULL without unwinding error codes.
 */
typedef struct {
    const char *s;
    size_t len;
    size_t pos;
    int depth;
    bool failed;
} json_parser;

/* Skips JSON whitespace (space, tab, CR, LF). */
static void json_skip_ws(json_parser *p)
{
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            p->pos++;
        else
            break;
    }
}

/* Allocates a zeroed value of the requested type. */
static json_value *json_new(json_type_t type)
{
    json_value *v = calloc(1, sizeof(*v));
    if (v != NULL)
        v->type = type;
    return v;
}

/* Encodes one Unicode code point as UTF-8 into the buffer. */
static bool utf8_append(sbuf_t *b, uint32_t cp)
{
    char buf[4];
    size_t n;
    if (cp <= 0x7f) {
        buf[0] = (char)cp;
        n = 1;
    } else if (cp <= 0x7ff) {
        buf[0] = (char)(0xc0 | (cp >> 6));
        buf[1] = (char)(0x80 | (cp & 0x3f));
        n = 2;
    } else if (cp <= 0xffff) {
        buf[0] = (char)(0xe0 | (cp >> 12));
        buf[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        buf[2] = (char)(0x80 | (cp & 0x3f));
        n = 3;
    } else if (cp <= 0x10ffff) {
        buf[0] = (char)(0xf0 | (cp >> 18));
        buf[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
        buf[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
        buf[3] = (char)(0x80 | (cp & 0x3f));
        n = 4;
    } else {
        return false;
    }
    return sbuf_append(b, buf, n);
}

/* Converts one hexadecimal digit, or returns -1. */
static int hex_val(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* Parses a quoted string, decoding escapes and surrogate pairs. */
static char *json_parse_string_raw(json_parser *p)
{
    /* p->s[p->pos] == '"' */
    p->pos++;
    sbuf_t b;
    sbuf_init(&b);
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->s[p->pos++];
        if (c == '"') {
            char *out = b.data != NULL ? sbuf_steal(&b) : st_strdup("");
            if (out == NULL)
                p->failed = true;
            return out;
        }
        if (c < 0x20) {
            p->failed = true;
            break;
        }
        if (c != '\\') {
            if (!sbuf_append_char(&b, (char)c)) {
                p->failed = true;
                break;
            }
            continue;
        }
        if (p->pos >= p->len) {
            p->failed = true;
            break;
        }
        char esc = p->s[p->pos++];
        switch (esc) {
        case '"': if (!sbuf_append_char(&b, '"')) p->failed = true; break;
        case '\\': if (!sbuf_append_char(&b, '\\')) p->failed = true; break;
        case '/': if (!sbuf_append_char(&b, '/')) p->failed = true; break;
        case 'b': if (!sbuf_append_char(&b, '\b')) p->failed = true; break;
        case 'f': if (!sbuf_append_char(&b, '\f')) p->failed = true; break;
        case 'n': if (!sbuf_append_char(&b, '\n')) p->failed = true; break;
        case 'r': if (!sbuf_append_char(&b, '\r')) p->failed = true; break;
        case 't': if (!sbuf_append_char(&b, '\t')) p->failed = true; break;
        case 'u': {
            if (p->pos + 4 > p->len) {
                p->failed = true;
                break;
            }
            uint32_t cp = 0;
            for (int i = 0; i < 4; i++) {
                int h = hex_val(p->s[p->pos++]);
                if (h < 0) {
                    p->failed = true;
                    break;
                }
                cp = (cp << 4) | (uint32_t)h;
            }
            if (p->failed)
                break;
            if (cp >= 0xd800 && cp <= 0xdbff) {
                /* Combine a UTF-16 surrogate pair before encoding UTF-8. */
                if (p->pos + 6 <= p->len && p->s[p->pos] == '\\' &&
                    p->s[p->pos + 1] == 'u') {
                    uint32_t lo = 0;
                    size_t save = p->pos;
                    p->pos += 2;
                    bool ok = true;
                    for (int i = 0; i < 4; i++) {
                        int h = hex_val(p->s[p->pos++]);
                        if (h < 0) {
                            ok = false;
                            break;
                        }
                        lo = (lo << 4) | (uint32_t)h;
                    }
                    if (ok && lo >= 0xdc00 && lo <= 0xdfff)
                        cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                    else
                        p->pos = save;
                }
            }
            if (!utf8_append(&b, cp))
                p->failed = true;
            break;
        }
        default:
            p->failed = true;
            break;
        }
        if (p->failed)
            break;
    }
    if (!p->failed)
        p->failed = true; /* unterminated string */
    sbuf_free(&b);
    return NULL;
}

static json_value *json_parse_value(json_parser *p);

/* Parses an array into a growing value vector. */
static json_value *json_parse_array(json_parser *p)
{
    json_value *v = json_new(JSON_ARRAY);
    if (v == NULL) {
        p->failed = true;
        return NULL;
    }
    p->pos++; /* '[' */
    json_skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == ']') {
        p->pos++;
        return v;
    }
    for (;;) {
        json_value *item = json_parse_value(p);
        if (item == NULL) {
            json_free(v);
            return NULL;
        }
        if (v->u.array.len == v->u.array.cap) {
            size_t cap = v->u.array.cap ? v->u.array.cap * 2 : 8;
            json_value **items = realloc(v->u.array.items, cap * sizeof(*items));
            if (items == NULL) {
                json_free(item);
                json_free(v);
                p->failed = true;
                return NULL;
            }
            v->u.array.items = items;
            v->u.array.cap = cap;
        }
        v->u.array.items[v->u.array.len++] = item;
        json_skip_ws(p);
        if (p->pos >= p->len) {
            p->failed = true;
            json_free(v);
            return NULL;
        }
        char c = p->s[p->pos++];
        if (c == ']')
            return v;
        if (c != ',') {
            p->failed = true;
            json_free(v);
            return NULL;
        }
        json_skip_ws(p);
    }
}

/* Parses an object into parallel key/value vectors. */
static json_value *json_parse_object(json_parser *p)
{
    json_value *v = json_new(JSON_OBJECT);
    if (v == NULL) {
        p->failed = true;
        return NULL;
    }
    p->pos++; /* '{' */
    json_skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == '}') {
        p->pos++;
        return v;
    }
    for (;;) {
        if (p->pos >= p->len || p->s[p->pos] != '"') {
            p->failed = true;
            json_free(v);
            return NULL;
        }
        char *key = json_parse_string_raw(p);
        if (key == NULL) {
            json_free(v);
            return NULL;
        }
        json_skip_ws(p);
        if (p->pos >= p->len || p->s[p->pos] != ':') {
            free(key);
            p->failed = true;
            json_free(v);
            return NULL;
        }
        p->pos++;
        json_value *item = json_parse_value(p);
        if (item == NULL) {
            free(key);
            json_free(v);
            return NULL;
        }
        if (v->u.object.len == v->u.object.cap) {
            size_t cap = v->u.object.cap ? v->u.object.cap * 2 : 8;
            char **keys = realloc(v->u.object.keys, cap * sizeof(*keys));
            if (keys == NULL) {
                free(key);
                json_free(item);
                json_free(v);
                p->failed = true;
                return NULL;
            }
            v->u.object.keys = keys;
            json_value **values = realloc(v->u.object.values, cap * sizeof(*values));
            if (values == NULL) {
                free(key);
                json_free(item);
                json_free(v);
                p->failed = true;
                return NULL;
            }
            v->u.object.values = values;
            v->u.object.cap = cap;
        }
        v->u.object.keys[v->u.object.len] = key;
        v->u.object.values[v->u.object.len] = item;
        v->u.object.len++;
        json_skip_ws(p);
        if (p->pos >= p->len) {
            p->failed = true;
            json_free(v);
            return NULL;
        }
        char c = p->s[p->pos++];
        if (c == '}')
            return v;
        if (c != ',') {
            p->failed = true;
            json_free(v);
            return NULL;
        }
        json_skip_ws(p);
    }
}

/* Parses a number and keeps its original literal text. */
static json_value *json_parse_number(json_parser *p)
{
    size_t start = p->pos;
    if (p->pos < p->len && p->s[p->pos] == '-')
        p->pos++;
    size_t digits = 0;
    while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') {
        p->pos++;
        digits++;
    }
    if (digits == 0) {
        p->failed = true;
        return NULL;
    }
    if (p->pos < p->len && p->s[p->pos] == '.') {
        p->pos++;
        size_t frac = 0;
        while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') {
            p->pos++;
            frac++;
        }
        if (frac == 0) {
            p->failed = true;
            return NULL;
        }
    }
    if (p->pos < p->len && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
        p->pos++;
        if (p->pos < p->len && (p->s[p->pos] == '+' || p->s[p->pos] == '-'))
            p->pos++;
        size_t exp = 0;
        while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') {
            p->pos++;
            exp++;
        }
        if (exp == 0) {
            p->failed = true;
            return NULL;
        }
    }
    json_value *v = json_new(JSON_NUMBER);
    if (v == NULL) {
        p->failed = true;
        return NULL;
    }
    v->u.text = st_strndup(p->s + start, p->pos - start);
    if (v->u.text == NULL) {
        free(v);
        p->failed = true;
        return NULL;
    }
    return v;
}

/* Matches true, false or null at the cursor. */
static bool match_literal(json_parser *p, const char *lit)
{
    size_t n = strlen(lit);
    if (p->pos + n > p->len || memcmp(p->s + p->pos, lit, n) != 0)
        return false;
    p->pos += n;
    return true;
}

/* Dispatches on the next token and enforces the depth limit. */
static json_value *json_parse_value(json_parser *p)
{
    /* Bound recursion so hostile input cannot exhaust the stack. */
    if (++p->depth > JSON_MAX_DEPTH) {
        p->failed = true;
        return NULL;
    }
    json_skip_ws(p);
    json_value *v = NULL;
    if (p->pos >= p->len) {
        p->failed = true;
        return NULL;
    }
    char c = p->s[p->pos];
    if (c == '"') {
        char *s = json_parse_string_raw(p);
        if (s != NULL) {
            v = json_new(JSON_STRING);
            if (v != NULL) {
                v->u.text = s;
            } else {
                free(s);
                p->failed = true;
            }
        }
    } else if (c == '{') {
        v = json_parse_object(p);
    } else if (c == '[') {
        v = json_parse_array(p);
    } else if (c == 't') {
        if (match_literal(p, "true")) {
            v = json_new(JSON_BOOL);
            if (v != NULL)
                v->u.boolean = true;
            else
                p->failed = true;
        } else {
            p->failed = true;
        }
    } else if (c == 'f') {
        if (match_literal(p, "false")) {
            v = json_new(JSON_BOOL);
            if (v != NULL)
                v->u.boolean = false;
            else
                p->failed = true;
        } else {
            p->failed = true;
        }
    } else if (c == 'n') {
        if (match_literal(p, "null")) {
            v = json_new(JSON_NULL);
            if (v == NULL)
                p->failed = true;
        } else {
            p->failed = true;
        }
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        v = json_parse_number(p);
    } else {
        p->failed = true;
    }
    p->depth--;
    return v;
}

/* Parses exactly one document with no trailing data. */
json_value *json_parse(const char *text, size_t len)
{
    if (text == NULL)
        return NULL;
    json_parser p = { .s = text, .len = len };
    json_value *v = json_parse_value(&p);
    if (v == NULL || p.failed) {
        json_free(v);
        return NULL;
    }
    json_skip_ws(&p);
    if (p.pos != p.len) {
        json_free(v);
        return NULL;
    }
    return v;
}

/* Recursively frees a value tree. */
void json_free(json_value *v)
{
    if (v == NULL)
        return;
    switch (v->type) {
    case JSON_STRING:
    case JSON_NUMBER:
        free(v->u.text);
        break;
    case JSON_ARRAY:
        for (size_t i = 0; i < v->u.array.len; i++)
            json_free(v->u.array.items[i]);
        free(v->u.array.items);
        break;
    case JSON_OBJECT:
        for (size_t i = 0; i < v->u.object.len; i++) {
            free(v->u.object.keys[i]);
            json_free(v->u.object.values[i]);
        }
        free(v->u.object.keys);
        free(v->u.object.values);
        break;
    default:
        break;
    }
    free(v);
}

/* Returns the node type, JSON_NULL for a NULL pointer. */
json_type_t json_type_of(const json_value *v)
{
    return v != NULL ? v->type : JSON_NULL;
}

/* Returns the string payload, or NULL for another type. */
const char *json_string(const json_value *v)
{
    return v != NULL && v->type == JSON_STRING ? v->u.text : NULL;
}

/* Returns the number literal, or NULL for another type. */
const char *json_number(const json_value *v)
{
    return v != NULL && v->type == JSON_NUMBER ? v->u.text : NULL;
}

/* Returns the array length, or 0 for another type. */
size_t json_array_len(const json_value *v)
{
    return v != NULL && v->type == JSON_ARRAY ? v->u.array.len : 0;
}

/* Returns an array element, or NULL when out of range. */
const json_value *json_array_get(const json_value *v, size_t index)
{
    if (v == NULL || v->type != JSON_ARRAY || index >= v->u.array.len)
        return NULL;
    return v->u.array.items[index];
}

/* Linear key lookup; returns NULL when the key is absent. */
const json_value *json_object_get(const json_value *v, const char *key)
{
    if (v == NULL || v->type != JSON_OBJECT || key == NULL)
        return NULL;
    for (size_t i = 0; i < v->u.object.len; i++) {
        if (strcmp(v->u.object.keys[i], key) == 0)
            return v->u.object.values[i];
    }
    return NULL;
}

/* Copies a scalar object field as text. */
bool json_field_text(const json_value *v, const char *key, char *out, size_t outlen)
{
    const json_value *field = json_object_get(v, key);
    if (field == NULL || outlen == 0)
        return false;
    const char *text = NULL;
    /* Numbers are copied as their literal; bools become true/false. */
    switch (field->type) {
    case JSON_STRING:
    case JSON_NUMBER:
        text = field->u.text;
        break;
    case JSON_BOOL:
        text = field->u.boolean ? "true" : "false";
        break;
    default:
        return false;
    }
    snprintf(out, outlen, "%s", text);
    st_trim(out);
    return true;
}

/* Appends a quoted, escaped JSON string. */
bool json_escape_append(sbuf_t *b, const char *s)
{
    if (!sbuf_append_char(b, '"'))
        return false;
    if (s != NULL) {
        for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
            switch (*p) {
            case '"': if (!sbuf_append_str(b, "\\\"")) return false; break;
            case '\\': if (!sbuf_append_str(b, "\\\\")) return false; break;
            case '\b': if (!sbuf_append_str(b, "\\b")) return false; break;
            case '\f': if (!sbuf_append_str(b, "\\f")) return false; break;
            case '\n': if (!sbuf_append_str(b, "\\n")) return false; break;
            case '\r': if (!sbuf_append_str(b, "\\r")) return false; break;
            case '\t': if (!sbuf_append_str(b, "\\t")) return false; break;
            default:
                if (*p < 0x20) {
                    /* Escape control characters as \u00XX. */
                    if (!sbuf_appendf(b, "\\u%04x", *p))
                        return false;
                } else if (!sbuf_append_char(b, (char)*p)) {
                    return false;
                }
                break;
            }
        }
    }
    return sbuf_append_char(b, '"');
}