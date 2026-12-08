/* cjson_neos.c: NEos's calls to cJSON (third_party/cjson, Dave Gamble's
 * cJSON 1.7.18, MIT licence, unchanged), made into the module cjson.nb by
 * tools/pipeline/c2nb.sh (--public cjson_neos.c: only these functions are
 * exported; cJSON's own API stays inside the module).
 *
 * Another module has its own memory, so a cJSON pointer means nothing to
 * it. Everything here takes text and gives text:
 *
 *   cjson_valid(text)                       1 if text is JSON, else 0
 *   cjson_pretty(text, out, max)            cJSON_Print: indented (tabs)
 *   cjson_minify(text, out, max)            cJSON_PrintUnformatted
 *   cjson_get(text, path, out, max)         the value at path: a string's
 *                                           characters, else its JSON
 *   cjson_set(text, path, value, out, max)  the document with the value at
 *                                           path set (value: JSON; text
 *                                           that is not JSON is a string)
 *   cjson_count(text, path)                 items of the array or object
 *                                           at path; -2 not one
 *   cjson_patch(text, patch, out, max)      RFC 6902 JSON Patch applied
 *   cjson_diff(from, to, out, max)          the JSON Patch from -> to
 *   cjson_merge(text, patch, out, max)      RFC 7386 merge patch applied
 *
 * A path is `a.b[2].c` (keys case-sensitive; "" or "." the whole
 * document), or a JSON Pointer (RFC 6901) when it starts with '/':
 * `/a/b/2/c` (any key, ~1 for '/', ~0 for '~').
 *
 * Results: the whole length is returned; at most max-1 bytes and a 0 go
 * into out (the kernel copies 4 KB a call). The result is also kept: a
 * longer one is read in pieces with cjson_result(off, out, max). out 0
 * (from the terminal: `call cjson_pretty "..." 0 0`) prints the result
 * instead, a tab as two spaces. Errors: -1 the text is not JSON (or the
 * patch/value is not), -2 no such path, -3 the operation failed, -4 out
 * of memory.
 *
 * Longer documents than one call carries: cjson_clear(), then
 * cjson_append(piece) as often as needed (each up to 4 KB), and give ""
 * as the text: the kept document is used. cjson_set and cjson_patch and
 * cjson_merge on "" change the kept document too.
 *
 * Typing JSON in NEos's terminal: an argument is in double quotes, so a
 * text with no double quote in it may use 'single quotes' for JSON's.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "cJSON_Utils.h"

static char *doc;              /* the kept document (cjson_append) */
static size_t doc_len, doc_cap;
static char *last;             /* the last result (cjson_result) */
static size_t last_len;

/* the text to parse: the kept document for "", single quotes as double
 * where the text has no double quote; a copy the caller frees */
static char *text_of(const char *text)
{
    const char *t = (text && *text) ? text : (doc ? doc : "");
    char *c = strdup(t);
    if (c && !strchr(c, '"'))
        for (char *p = c; *p; p++) if (*p == '\'') *p = '"';
    return c;
}

static cJSON *parse_text(const char *text)
{
    char *c = text_of(text);
    if (!c) return NULL;
    cJSON *j = cJSON_Parse(c);
    free(c);
    return j;
}

/* the result: kept, copied into out (or printed); its whole length */
static int give(char *s, char *out, int max)
{
    if (!s) return -4;
    free(last);
    last = s;
    last_len = strlen(s);
    if (out && max > 0) {
        size_t n = last_len < (size_t)max - 1 ? last_len : (size_t)max - 1;
        memcpy(out, s, n);
        out[n] = 0;
    } else if (!out) {
        for (const char *p = s; *p; p++) {
            if (*p == '\t') fputs("  ", stdout);
            else putchar(*p);
        }
        putchar('\n');
    }
    return (int)last_len;
}

/* a document changed from the kept one: kept again */
static void keep(const char *text, const char *s)
{
    if (text && *text) return;
    free(doc);
    doc = strdup(s);
    doc_len = doc ? strlen(doc) : 0;
    doc_cap = doc ? doc_len + 1 : 0;
}

/* a dotted path's next step: a key into key (its length), or an index */
static const char *step(const char *p, char *key, size_t room, int *index)
{
    *index = -1;
    if (*p == '[') {
        char *e;
        long n = strtol(p + 1, &e, 10);
        if (e == p + 1 || *e != ']' || n < 0) return NULL;
        *index = (int)n;
        p = e + 1;
    } else {
        size_t n = 0;
        while (*p && *p != '.' && *p != '[') {
            if (n + 1 >= room) return NULL;
            key[n++] = *p++;
        }
        key[n] = 0;
        if (!n) return NULL;
    }
    if (*p == '.') p++;
    return p;
}

/* the item at path, or NULL; parent/key/index of its place for set */
static cJSON *find(cJSON *root, const char *path, cJSON **parent, char *key, size_t room, int *index)
{
    cJSON *at = root;
    *parent = NULL;
    *index = -1;
    if (key) key[0] = 0;
    if (!path || !*path || !strcmp(path, ".")) return root;
    if (*path == '/') {
        /* a JSON Pointer: cJSON_Utils's */
        return cJSONUtils_GetPointerCaseSensitive(root, path);
    }
    const char *p = path;
    char k[256];
    while (*p) {
        int i;
        p = step(p, k, sizeof k, &i);
        if (!p) return NULL;
        *parent = at;
        *index = i;
        if (key) { if (strlen(k) >= room) return NULL; strcpy(key, i < 0 ? k : ""); }
        if (!at) return NULL;
        if (i >= 0) at = cJSON_IsArray(at) ? cJSON_GetArrayItem(at, i) : NULL;
        else at = cJSON_IsObject(at) ? cJSON_GetObjectItemCaseSensitive(at, k) : NULL;
        if (!at && *p) { *parent = NULL; return NULL; }
    }
    return at;
}

int valid(const char *text)
{
    cJSON *j = parse_text(text);
    cJSON_Delete(j);
    return j != NULL;
}

int pretty(const char *text, char *out, int max)
{
    cJSON *j = parse_text(text);
    if (!j) return -1;
    char *s = cJSON_Print(j);
    cJSON_Delete(j);
    return give(s, out, max);
}

int minify(const char *text, char *out, int max)
{
    cJSON *j = parse_text(text);
    if (!j) return -1;
    char *s = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    return give(s, out, max);
}

int get(const char *text, const char *path, char *out, int max)
{
    cJSON *j = parse_text(text), *parent;
    int i;
    if (!j) return -1;
    cJSON *at = find(j, path, &parent, NULL, 0, &i);
    int r = -2;
    if (at) r = give(cJSON_IsString(at) ? strdup(at->valuestring) : cJSON_PrintUnformatted(at), out, max);
    cJSON_Delete(j);
    return r;
}

int count(const char *text, const char *path)
{
    cJSON *j = parse_text(text), *parent;
    int i;
    if (!j) return -1;
    cJSON *at = find(j, path, &parent, NULL, 0, &i);
    int r = at && (cJSON_IsArray(at) || cJSON_IsObject(at)) ? cJSON_GetArraySize(at) : -2;
    cJSON_Delete(j);
    return r;
}

/* value text: JSON, else the text as a string */
static cJSON *value_of(const char *value)
{
    cJSON *v = parse_text(value && *value ? value : "\"\"");
    return v ? v : cJSON_CreateString(value);
}

/* JSON Patch apply, for set on a pointer path, patch: 0 ok */
static int apply(cJSON *j, cJSON *patches)
{
    return cJSONUtils_ApplyPatchesCaseSensitive(j, patches);
}

int set(const char *text, const char *path, const char *value, char *out, int max)
{
    cJSON *j = parse_text(text), *parent;
    char key[256];
    int i, r = -3;
    if (!j) return -1;
    cJSON *v = value_of(value);
    if (!v) { cJSON_Delete(j); return -4; }
    if (path && *path == '/') {
        /* a pointer: replace what is there, else add (cJSON_Utils) */
        cJSON *ops = cJSON_CreateArray();
        cJSONUtils_AddPatchToArray(ops, cJSONUtils_GetPointerCaseSensitive(j, path) ? "replace" : "add", path, v);
        cJSON_Delete(v);
        if (apply(j, ops) == 0) r = 0;
        cJSON_Delete(ops);
    } else {
        cJSON *at = find(j, path, &parent, key, sizeof key, &i);
        if (!parent) {
            if (at == j) { cJSON_Delete(j); j = v; r = 0; }       /* the whole document */
            else { cJSON_Delete(v); r = -2; }
        } else if (i >= 0) {
            if (!cJSON_IsArray(parent)) cJSON_Delete(v), r = -2;
            else if (at) r = cJSON_ReplaceItemInArray(parent, i, v) ? 0 : -3;
            else if (i == cJSON_GetArraySize(parent)) r = cJSON_AddItemToArray(parent, v) ? 0 : -3;
            else cJSON_Delete(v), r = -2;
        } else {
            if (!cJSON_IsObject(parent)) cJSON_Delete(v), r = -2;
            else if (at) r = cJSON_ReplaceItemInObjectCaseSensitive(parent, key, v) ? 0 : -3;
            else r = cJSON_AddItemToObject(parent, key, v) ? 0 : -3;
        }
    }
    if (r == 0) {
        char *s = cJSON_PrintUnformatted(j);
        if (s) keep(text, s);
        r = give(s, out, max);
    }
    cJSON_Delete(j);
    return r;
}

int patch(const char *text, const char *patches, char *out, int max)
{
    cJSON *j = parse_text(text);
    if (!j) return -1;
    cJSON *p = parse_text(patches);
    int r = -1;
    if (p) r = apply(j, p) == 0 ? 0 : -3;
    if (r == 0) {
        char *s = cJSON_PrintUnformatted(j);
        if (s) keep(text, s);
        r = give(s, out, max);
    }
    cJSON_Delete(p);
    cJSON_Delete(j);
    return r;
}

int diff(const char *from, const char *to, char *out, int max)
{
    cJSON *a = parse_text(from), *b = parse_text(to);
    int r = -1;
    if (a && b) {
        cJSON *p = cJSONUtils_GeneratePatchesCaseSensitive(a, b);
        r = p ? give(cJSON_PrintUnformatted(p), out, max) : -4;
        cJSON_Delete(p);
    }
    cJSON_Delete(a);
    cJSON_Delete(b);
    return r;
}

int merge(const char *text, const char *mpatch, char *out, int max)
{
    cJSON *j = parse_text(text), *p = parse_text(mpatch);
    int r = -1;
    if (j && p) {
        j = cJSONUtils_MergePatchCaseSensitive(j, p);
        char *s = j ? cJSON_PrintUnformatted(j) : NULL;
        if (s) keep(text, s);
        r = s ? give(s, out, max) : -4;
    }
    cJSON_Delete(p);
    cJSON_Delete(j);
    return r;
}

/* a piece of the last result from off: bytes given (0 at the end) */
int result(int off, char *out, int max)
{
    if (!last || off < 0 || (size_t)off >= last_len || max <= 0) { if (out && max > 0) out[0] = 0; return 0; }
    size_t n = last_len - (size_t)off;
    if (n > (size_t)max - 1) n = (size_t)max - 1;
    if (out) { memcpy(out, last + off, n); out[n] = 0; }
    else printf("%.*s\n", (int)n, last + off);
    return (int)n;
}

/* the kept document: emptied; a piece added; its length */
int clear(void)
{
    free(doc);
    doc = NULL;
    doc_len = doc_cap = 0;
    return 0;
}

int append(const char *piece)
{
    size_t n = strlen(piece);
    if (doc_len + n + 1 > doc_cap) {
        size_t cap = doc_cap ? doc_cap : 4096;
        while (cap < doc_len + n + 1) cap *= 2;
        char *d = realloc(doc, cap);
        if (!d) return -4;
        doc = d;
        doc_cap = cap;
    }
    memcpy(doc + doc_len, piece, n + 1);
    doc_len += n;
    return (int)doc_len;
}

/* cJSON's version, printed: a quick check from the terminal */
int version(void)
{
    printf("cJSON %s (translated by tools/pipeline)\n", cJSON_Version());
    return CJSON_VERSION_MAJOR * 10000 + CJSON_VERSION_MINOR * 100 + CJSON_VERSION_PATCH;
}
