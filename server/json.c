#include "dms.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

typedef struct {
    const char *s;
    size_t pos, len;
} jp;

static jnode *parse_value(jp *p);

static void skip_ws(jp *p)
{
    while (p->pos < p->len && isspace((unsigned char)p->s[p->pos])) p->pos++;
}

static jnode *jnew(jtype t)
{
    jnode *n = calloc(1, sizeof(jnode));
    n->type = t;
    return n;
}

void jfree(jnode *n)
{
    if (!n) return;
    free(n->str);
    for (int i = 0; i < n->n; i++) {
        jfree(n->items[i]);
        if (n->keys) free(n->keys[i]);
    }
    free(n->items);
    free(n->keys);
    free(n);
}

static char *parse_string_raw(jp *p)
{
    if (p->s[p->pos] != '"') return NULL;
    p->pos++;
    sbuf b;
    sb_init(&b);
    while (p->pos < p->len && p->s[p->pos] != '"') {
        char c = p->s[p->pos];
        if (c == '\\' && p->pos + 1 < p->len) {
            p->pos++;
            char e = p->s[p->pos];
            switch (e) {
            case 'n': sb_append(&b, "\n", 1); break;
            case 'r': sb_append(&b, "\r", 1); break;
            case 't': sb_append(&b, "\t", 1); break;
            case 'b': sb_append(&b, "\b", 1); break;
            case 'f': sb_append(&b, "\f", 1); break;
            case 'u': {
                if (p->pos + 4 >= p->len) { sb_free(&b); return NULL; }
                char hex[5] = {0};
                memcpy(hex, p->s + p->pos + 1, 4);
                unsigned int cp = (unsigned int)strtoul(hex, NULL, 16);
                p->pos += 4;
                /* encode UTF-8 (BMP only; surrogate pairs collapsed to '?') */
                if (cp >= 0xD800 && cp <= 0xDFFF) {
                    sb_append(&b, "?", 1);
                } else if (cp < 0x80) {
                    char ch = (char)cp; sb_append(&b, &ch, 1);
                } else if (cp < 0x800) {
                    char u[2] = {(char)(0xC0 | (cp >> 6)), (char)(0x80 | (cp & 0x3F))};
                    sb_append(&b, u, 2);
                } else {
                    char u[3] = {(char)(0xE0 | (cp >> 12)),
                                 (char)(0x80 | ((cp >> 6) & 0x3F)),
                                 (char)(0x80 | (cp & 0x3F))};
                    sb_append(&b, u, 3);
                }
                break;
            }
            default: sb_append(&b, &e, 1); break;
            }
            p->pos++;
        } else {
            sb_append(&b, &c, 1);
            p->pos++;
        }
    }
    if (p->pos >= p->len) { sb_free(&b); return NULL; }
    p->pos++; /* closing quote */
    return b.data;
}

static void jpush(jnode *n, char *key, jnode *val)
{
    n->items = realloc(n->items, sizeof(jnode *) * (size_t)(n->n + 1));
    n->items[n->n] = val;
    if (n->type == J_OBJ) {
        n->keys = realloc(n->keys, sizeof(char *) * (size_t)(n->n + 1));
        n->keys[n->n] = key;
    }
    n->n++;
}

static jnode *parse_value(jp *p)
{
    skip_ws(p);
    if (p->pos >= p->len) return NULL;
    char c = p->s[p->pos];
    if (c == '{') {
        p->pos++;
        jnode *n = jnew(J_OBJ);
        skip_ws(p);
        if (p->pos < p->len && p->s[p->pos] == '}') { p->pos++; return n; }
        for (;;) {
            skip_ws(p);
            char *key = parse_string_raw(p);
            if (!key) { jfree(n); return NULL; }
            skip_ws(p);
            if (p->pos >= p->len || p->s[p->pos] != ':') { free(key); jfree(n); return NULL; }
            p->pos++;
            jnode *v = parse_value(p);
            if (!v) { free(key); jfree(n); return NULL; }
            jpush(n, key, v);
            skip_ws(p);
            if (p->pos < p->len && p->s[p->pos] == ',') { p->pos++; continue; }
            if (p->pos < p->len && p->s[p->pos] == '}') { p->pos++; return n; }
            jfree(n);
            return NULL;
        }
    }
    if (c == '[') {
        p->pos++;
        jnode *n = jnew(J_ARR);
        skip_ws(p);
        if (p->pos < p->len && p->s[p->pos] == ']') { p->pos++; return n; }
        for (;;) {
            jnode *v = parse_value(p);
            if (!v) { jfree(n); return NULL; }
            jpush(n, NULL, v);
            skip_ws(p);
            if (p->pos < p->len && p->s[p->pos] == ',') { p->pos++; continue; }
            if (p->pos < p->len && p->s[p->pos] == ']') { p->pos++; return n; }
            jfree(n);
            return NULL;
        }
    }
    if (c == '"') {
        char *s = parse_string_raw(p);
        if (!s) return NULL;
        jnode *n = jnew(J_STR);
        n->str = s;
        return n;
    }
    if (!strncmp(p->s + p->pos, "true", 4)) {
        p->pos += 4;
        jnode *n = jnew(J_BOOL);
        n->boolean = 1;
        return n;
    }
    if (!strncmp(p->s + p->pos, "false", 5)) {
        p->pos += 5;
        jnode *n = jnew(J_BOOL);
        return n;
    }
    if (!strncmp(p->s + p->pos, "null", 4)) {
        p->pos += 4;
        return jnew(J_NULL);
    }
    if (c == '-' || isdigit((unsigned char)c)) {
        char *end = NULL;
        double d = strtod(p->s + p->pos, &end);
        if (end == p->s + p->pos) return NULL;
        p->pos = (size_t)(end - p->s);
        jnode *n = jnew(J_NUM);
        n->num = d;
        return n;
    }
    return NULL;
}

jnode *jparse(const char *s, size_t len)
{
    if (!s) return NULL;
    jp p = { s, 0, len };
    jnode *n = parse_value(&p);
    if (!n) return NULL;
    skip_ws(&p);
    return n;
}

jnode *jget(jnode *obj, const char *key)
{
    if (!obj || obj->type != J_OBJ) return NULL;
    for (int i = 0; i < obj->n; i++)
        if (!strcmp(obj->keys[i], key)) return obj->items[i];
    return NULL;
}

const char *jstr(jnode *n, const char *def)
{
    return (n && n->type == J_STR) ? n->str : def;
}

double jnum(jnode *n, double def)
{
    if (!n) return def;
    if (n->type == J_NUM) return n->num;
    if (n->type == J_STR) return atof(n->str);
    return def;
}

long jlong(jnode *n, long def)
{
    if (!n || n->type == J_NULL) return def;
    return (long)jnum(n, (double)def);
}

int jbool(jnode *n, int def)
{
    if (!n) return def;
    if (n->type == J_BOOL) return n->boolean;
    if (n->type == J_NUM) return n->num != 0;
    return def;
}
