/* json_shim.c — pipeline-land stand-in for json.nb.
 *
 * On the real NEos substrate, json.nb exposes a token-based JSON
 * parser. Tokens live in the kernel; programs access by index.
 *
 * Mirror of json.nb's public API:
 *   json_init() — init token table
 *   json_parse(addr, length) — parse buffer; tokens addressable after
 *   json_type(idx) — type of token at idx
 *   json_int(idx) — int value at int token
 *   json_count() — total tokens
 *   json_key(idx) — for property token, idx of key token
 *   json_val(idx) — for property token, idx of value token
 *   json_reset() — clear
 *
 * Two extensions assumed for the pipeline (would be added to json.nb on
 * substrate side; pipeline-side they're implemented here):
 *   json_str_len(idx) — for string token, length in bytes
 *   json_str_addr(idx) — for string token, byte address (into original
 *     buffer or interned copy)
 *
 * Type codes (matching the documented behavior; v1 of this shim):
 *   0 = invalid     1 = null
 *   2 = bool        3 = number-int    4 = number-float
 *   5 = string      6 = array         7 = object
 *   8 = property (key:value pair inside an object)
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define MAX_TOKENS  4096

typedef struct {
    int type;
    int start;      /* byte offset in buffer */
    int end;        /* byte offset (exclusive) */
    int parent;     /* parent token idx, -1 if root */
    int first_child; /* first child token idx, -1 if none */
    int next_sibling;/* next sibling idx, -1 if last */
    long ival;      /* parsed int value, if type==3 */
    int  key_idx;   /* for type==8 (property), idx of key token */
    int  val_idx;   /* for type==8 (property), idx of value token */
} jtok_t;

static jtok_t  g_toks[MAX_TOKENS];
static int     g_count = 0;
static const char *g_buf = NULL;
static int     g_buflen = 0;

void json_init(void) {
    g_count = 0;
    g_buf = NULL;
    g_buflen = 0;
}

void json_reset(void) {
    g_count = 0;
}

/* Internal: allocate a token slot */
static int new_tok(int type, int start) {
    if (g_count >= MAX_TOKENS) return -1;
    int idx = g_count++;
    g_toks[idx].type = type;
    g_toks[idx].start = start;
    g_toks[idx].end = -1;
    g_toks[idx].parent = -1;
    g_toks[idx].first_child = -1;
    g_toks[idx].next_sibling = -1;
    g_toks[idx].ival = 0;
    g_toks[idx].key_idx = -1;
    g_toks[idx].val_idx = -1;
    return idx;
}

/* Parser state */
static int p_pos = 0;

static void skip_ws(void) {
    while (p_pos < g_buflen) {
        char c = g_buf[p_pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p_pos++;
        else break;
    }
}

/* Forward decl */
static int parse_value(int parent);

static int parse_string(int parent) {
    if (g_buf[p_pos] != '"') return -1;
    int start = p_pos;
    p_pos++;
    while (p_pos < g_buflen && g_buf[p_pos] != '"') {
        if (g_buf[p_pos] == '\\' && p_pos + 1 < g_buflen) p_pos += 2;
        else p_pos++;
    }
    if (p_pos >= g_buflen) return -1;
    p_pos++; /* consume closing quote */
    int idx = new_tok(5, start);
    g_toks[idx].end = p_pos;
    g_toks[idx].parent = parent;
    return idx;
}

static int parse_number(int parent) {
    int start = p_pos;
    int is_float = 0;
    if (g_buf[p_pos] == '-') p_pos++;
    while (p_pos < g_buflen && isdigit((unsigned char)g_buf[p_pos])) p_pos++;
    if (p_pos < g_buflen && g_buf[p_pos] == '.') {
        is_float = 1;
        p_pos++;
        while (p_pos < g_buflen && isdigit((unsigned char)g_buf[p_pos])) p_pos++;
    }
    if (p_pos < g_buflen && (g_buf[p_pos] == 'e' || g_buf[p_pos] == 'E')) {
        is_float = 1;
        p_pos++;
        if (g_buf[p_pos] == '+' || g_buf[p_pos] == '-') p_pos++;
        while (p_pos < g_buflen && isdigit((unsigned char)g_buf[p_pos])) p_pos++;
    }
    int idx = new_tok(is_float ? 4 : 3, start);
    g_toks[idx].end = p_pos;
    g_toks[idx].parent = parent;
    if (!is_float) {
        char buf[32];
        int n = p_pos - start;
        if (n >= 31) n = 31;
        memcpy(buf, &g_buf[start], n);
        buf[n] = 0;
        g_toks[idx].ival = atol(buf);
    }
    return idx;
}

static int parse_array(int parent) {
    int idx = new_tok(6, p_pos);
    g_toks[idx].parent = parent;
    p_pos++; /* skip [ */
    skip_ws();
    int prev_child = -1;
    while (p_pos < g_buflen && g_buf[p_pos] != ']') {
        int child = parse_value(idx);
        if (child < 0) return -1;
        if (g_toks[idx].first_child < 0) g_toks[idx].first_child = child;
        if (prev_child >= 0) g_toks[prev_child].next_sibling = child;
        prev_child = child;
        skip_ws();
        if (p_pos < g_buflen && g_buf[p_pos] == ',') { p_pos++; skip_ws(); }
    }
    if (p_pos < g_buflen) p_pos++; /* skip ] */
    g_toks[idx].end = p_pos;
    return idx;
}

static int parse_object(int parent) {
    int idx = new_tok(7, p_pos);
    g_toks[idx].parent = parent;
    p_pos++; /* skip { */
    skip_ws();
    int prev_child = -1;
    while (p_pos < g_buflen && g_buf[p_pos] != '}') {
        /* Parse "key": value as a property token */
        int prop = new_tok(8, p_pos);
        g_toks[prop].parent = idx;
        int key = parse_string(prop);
        if (key < 0) return -1;
        g_toks[prop].key_idx = key;
        skip_ws();
        if (g_buf[p_pos] != ':') return -1;
        p_pos++;
        skip_ws();
        int val = parse_value(prop);
        if (val < 0) return -1;
        g_toks[prop].val_idx = val;
        g_toks[prop].end = p_pos;

        if (g_toks[idx].first_child < 0) g_toks[idx].first_child = prop;
        if (prev_child >= 0) g_toks[prev_child].next_sibling = prop;
        prev_child = prop;
        skip_ws();
        if (p_pos < g_buflen && g_buf[p_pos] == ',') { p_pos++; skip_ws(); }
    }
    if (p_pos < g_buflen) p_pos++; /* skip } */
    g_toks[idx].end = p_pos;
    return idx;
}

static int parse_value(int parent) {
    skip_ws();
    if (p_pos >= g_buflen) return -1;
    char c = g_buf[p_pos];
    if (c == '{') return parse_object(parent);
    if (c == '[') return parse_array(parent);
    if (c == '"') return parse_string(parent);
    if (c == '-' || (c >= '0' && c <= '9')) return parse_number(parent);
    if (c == 't' && p_pos + 4 <= g_buflen && memcmp(&g_buf[p_pos], "true", 4) == 0) {
        int idx = new_tok(2, p_pos);
        g_toks[idx].parent = parent;
        g_toks[idx].ival = 1;
        p_pos += 4;
        g_toks[idx].end = p_pos;
        return idx;
    }
    if (c == 'f' && p_pos + 5 <= g_buflen && memcmp(&g_buf[p_pos], "false", 5) == 0) {
        int idx = new_tok(2, p_pos);
        g_toks[idx].parent = parent;
        g_toks[idx].ival = 0;
        p_pos += 5;
        g_toks[idx].end = p_pos;
        return idx;
    }
    if (c == 'n' && p_pos + 4 <= g_buflen && memcmp(&g_buf[p_pos], "null", 4) == 0) {
        int idx = new_tok(1, p_pos);
        g_toks[idx].parent = parent;
        p_pos += 4;
        g_toks[idx].end = p_pos;
        return idx;
    }
    return -1;
}

void json_parse(int addr, int length) {
    g_buf = (const char *)(uintptr_t)addr;
    g_buflen = length;
    p_pos = 0;
    g_count = 0;
    parse_value(-1);
}

int json_type(int idx) {
    if (idx < 0 || idx >= g_count) return 0;
    return g_toks[idx].type;
}

int json_int(int idx) {
    if (idx < 0 || idx >= g_count) return 0;
    return (int)g_toks[idx].ival;
}

int json_count(void) {
    return g_count;
}

int json_key(int idx) {
    if (idx < 0 || idx >= g_count) return -1;
    return g_toks[idx].key_idx;
}

int json_val(int idx) {
    if (idx < 0 || idx >= g_count) return -1;
    return g_toks[idx].val_idx;
}

/* Extensions (pipeline-side additions, plausibly to be promoted to json.nb): */

int json_str_len(int idx) {
    if (idx < 0 || idx >= g_count) return 0;
    if (g_toks[idx].type != 5) return 0;
    /* Length is end - start - 2 (strip the two quote chars) */
    return g_toks[idx].end - g_toks[idx].start - 2;
}

int json_str_addr(int idx) {
    if (idx < 0 || idx >= g_count) return 0;
    if (g_toks[idx].type != 5) return 0;
    /* Inside-quote start: start + 1 */
    return (int)(uintptr_t)(&g_buf[g_toks[idx].start + 1]);
}

int json_obj_field(int obj_idx, int key_len, int key_addr) {
    if (obj_idx < 0 || obj_idx >= g_count) return -1;
    if (g_toks[obj_idx].type != 7) return -1;
    const char *target = (const char *)(uintptr_t)key_addr;
    int child = g_toks[obj_idx].first_child;
    while (child >= 0) {
        if (g_toks[child].type == 8) {
            int k = g_toks[child].key_idx;
            int klen = json_str_len(k);
            if (klen == key_len) {
                int kaddr_int = json_str_addr(k);
                const char *kaddr = (const char *)(uintptr_t)kaddr_int;
                if (memcmp(kaddr, target, klen) == 0) {
                    return g_toks[child].val_idx;
                }
            }
        }
        child = g_toks[child].next_sibling;
    }
    return -1;
}

/* Array indexing: arr_idx, n → child val idx or -1 */
int json_arr_get(int arr_idx, int n) {
    if (arr_idx < 0 || arr_idx >= g_count) return -1;
    if (g_toks[arr_idx].type != 6) return -1;
    int child = g_toks[arr_idx].first_child;
    int i = 0;
    while (child >= 0) {
        if (i == n) return child;
        child = g_toks[child].next_sibling;
        i++;
    }
    return -1;
}

int json_arr_len(int arr_idx) {
    if (arr_idx < 0 || arr_idx >= g_count) return 0;
    if (g_toks[arr_idx].type != 6) return 0;
    int child = g_toks[arr_idx].first_child;
    int n = 0;
    while (child >= 0) { n++; child = g_toks[child].next_sibling; }
    return n;
}
