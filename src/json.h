/* Small JSON parser: Discord nests objects, so string searching isn't enough. */
#include <stdlib.h>
#include <string.h>
typedef struct J { char *key, *str; struct J *child, *next; char type; } J; /* o a s n l */

static void j_free(J *j) { while (j) { J *n = j->next; j_free(j->child); free(j->key); free(j->str); free(j); j = n; } }
static const char *j_ws(const char *p) { while (*p && strchr(" \t\r\n,:", *p)) p++; return p; }
static int j_hex(const char *p) {
    int v = 0;
    for (int i = 0; i < 4; i++) { char c = p[i];
        int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
        if (d < 0) return -1;
        v = v * 16 + d; }
    return v;
}
static char *j_string(const char **pp) {
    const char *p = *pp + 1, *e = p;
    while (*e && *e != '"') { if (*e == '\\' && e[1]) e++; e++; }
    char *out = malloc((size_t)(e - p) + 1), *o = out;
    if (!out) return NULL;
    while (p < e) {
        if (*p != '\\') { *o++ = *p++; continue; }
        char c = p[1]; p += 2;
        if (c == 'n') *o++ = '\n';
        else if (c == 't' || c == 'r') *o++ = ' ';
        else if (c == 'u') {
            int u = j_hex(p); if (u < 0) continue;
            p += 4;
            if (u >= 0xD800 && u < 0xDC00 && p[0] == '\\' && p[1] == 'u') { p += 6; continue; } /* emoji: font has none */
            if (u < 0x80) *o++ = (char)u;
            else if (u < 0x800) { *o++ = (char)(0xC0 | u >> 6); *o++ = (char)(0x80 | (u & 63)); }
            else { *o++ = (char)(0xE0 | u >> 12); *o++ = (char)(0x80 | (u >> 6 & 63)); *o++ = (char)(0x80 | (u & 63)); }
        } else *o++ = c;
    }
    *o = 0; *pp = *e ? e + 1 : e;
    return out;
}
static J *j_value(const char **pp, int depth) {
    const char *p = j_ws(*pp);
    if (!*p || depth > 32) return NULL;
    J *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    if (*p == '{' || *p == '[') {
        j->type = *p == '{' ? 'o' : 'a'; p++;
        J **tail = &j->child;
        for (;;) {
            p = j_ws(p);
            if (!*p || *p == '}' || *p == ']') { if (*p) p++; break; }
            char *key = NULL;
            if (j->type == 'o') { if (*p != '"') break; key = j_string(&p); }
            J *c = j_value(&p, depth + 1);
            if (!c) { free(key); break; }
            c->key = key; *tail = c; tail = &c->next;
        }
    } else if (*p == '"') { j->type = 's'; j->str = j_string(&p); }
    else {
        size_t n = strcspn(p, ",}] \t\r\n");
        if (!n) { free(j); return NULL; }
        j->type = 'l'; j->str = calloc(1, n + 1); if (j->str) memcpy(j->str, p, n); p += n;
    }
    *pp = p;
    return j;
}
static J *j_parse(const char *s) { return s ? j_value(&s, 0) : NULL; }
static J *j_get(const J *j, const char *k) {
    for (J *c = j ? j->child : NULL; c; c = c->next) if (c->key && !strcmp(c->key, k)) return c;
    return NULL;
}
/* String or number as text; "" for missing/null. */
static const char *j_s(const J *j, const char *k) {
    J *v = j_get(j, k);
    return v && v->str && strcmp(v->str, "null") ? v->str : "";
}
