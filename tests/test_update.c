/* test_update.c — the merge of an update into a module's file
 * (shell_host.c: merge_update, the footer's `changed:` line).
 *
 * The shell is compiled in whole (its static functions are tested);
 * everything it uses but these do not is dropped by the linker.
 *
 * usage: updatetest file.nb [file.nb ...]
 *   Every file given is first written as the shell writes a new
 *   module's file (code, data blocks and footer unchanged, plus an empty
 *   `changed:` line); then the merge rules are checked on clock.nb,
 *   notes.nb and ide.nb from modules/shell.
 */
#include "../shell/shell_host.c"

static int fails;
static void check(const char* what, int ok) {
    if (!ok) fails++;
    if (!ok || getenv("VERBOSE")) printf("  %-60s %s\n", what, ok ? "OK" : "FAIL");
}

static char* slurp(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char* s = malloc((size_t)n + 1);
    if (s && fread(s, 1, (size_t)n, f) != (size_t)n) { free(s); s = NULL; }
    if (s) s[n] = 0;
    fclose(f);
    return s;
}

/* Two parsed files hold the same footer and data blocks. */
static int same_content(const app_t* a, const app_t* b) {
    if (a->n_c10 != b->n_c10 || a->n_blk != b->n_blk) return 0;
    for (int i = 0; i < a->n_c10; i++)
        if (strcmp(a->c10[i].key, b->c10[i].key) || strcmp(a->c10[i].val, b->c10[i].val)) return 0;
    for (int i = 0; i < a->n_blk; i++) {
        int j = data_find((app_t*)b, a->blk[i].name, 0);
        if (j < 0 || a->blk[i].len != b->blk[j].len ||
            (a->blk[i].len && memcmp(a->blk[i].text, b->blk[j].text, (size_t)a->blk[i].len)))
            return 0;
    }
    return 1;
}

/* A file text with footer key set to val (and chg as its changed: list;
 * NULL: no changed: line). */
static char* with(const char* text, const char* key, const char* val, const char* chg) {
    app_t* a = parse_module_file(text);
    int i;
    for (i = 0; i < a->n_c10; i++) if (!strcmp(a->c10[i].key, key)) break;
    c10_put(a, i, key, strlen(key), val, strlen(val));
    if (chg) { a->chg_legacy = 0; chg_set_from(a, chg, strlen(chg)); }
    else { a->chg_legacy = 1; a->chg[0] = 0; }
    int len;
    char* out = compose_alloc(a, &len);
    free_module_file(a);
    return out;
}
static char* with_block(const char* text, const char* blk, const char* body) {
    app_t* a = parse_module_file(text);
    int i = data_find(a, blk, 1);
    data_set(a, i, body, (int)strlen(body));
    int len;
    char* out = compose_alloc(a, &len);
    free_module_file(a);
    return out;
}
static char* replace(const char* text, const char* from, const char* to) {
    const char* p = strstr(text, from);
    if (!p) return strdup(text);
    char* out = malloc(strlen(text) + strlen(to) + 1);
    memcpy(out, text, (size_t)(p - text));
    strcpy(out + (p - text), to);
    strcat(out, p + strlen(from));
    return out;
}
static const char* val(const char* text, const char* key) {
    static char ring[4][CAS10_VAL];
    static int r;
    app_t* a = parse_module_file(text);
    char* out = ring[r++ & 3];
    snprintf(out, CAS10_VAL, "%s", cas10_get(a, key) ? cas10_get(a, key) : "(none)");
    free_module_file(a);
    return out;
}
static int changed_has(const char* text, const char* tok) {
    app_t* a = parse_module_file(text);
    int r = !a->chg_legacy && chg_has(a, tok);
    free_module_file(a);
    return r;
}
static const char* block(const char* text, const char* name) {
    static char out[DATA_BLOCK_MAX + 1];
    app_t* a = parse_module_file(text);
    int i = data_find(a, name, 0);
    snprintf(out, sizeof out, "%s", i >= 0 && a->blk[i].text ? a->blk[i].text : "(none)");
    free_module_file(a);
    return out;
}

int main(int argc, char** argv) {
    char kept[256];
    int len, bad = 0;
    /* 1. A new module's file keeps its code, blocks and footer. */
    for (int f = 1; f < argc; f++) {
        char* t = slurp(argv[f]);
        if (!t) { printf("%s: cannot read\n", argv[f]); bad++; continue; }
        char* m = merge_update(NULL, t, &len, kept, sizeof kept);
        int ok = m != NULL;
        if (ok) {
            app_t* a = parse_module_file(t);
            app_t* b = parse_module_file(m);
            size_t cl = code_length(t);
            ok = code_length(m) == cl && !memcmp(t, m, cl) && same_content(a, b) &&
                 !b->chg_legacy && !b->chg[0] && strlen(m) == (size_t)len;
            free_module_file(a);
            free_module_file(b);
        }
        if (!ok) {
            printf("  %s: not written back as it was\n", argv[f]);
            bad++;
            if (getenv("DUMP") && m) { FILE* o = fopen(getenv("DUMP"), "wb"); fputs(m, o); fclose(o); }
        }
        free(m);
        free(t);
    }
    if (bad) fails++;
    printf("update: %d files written as new modules, %d differ\n", argc - 1, bad);

    char* clock = slurp("modules/shell/clock.nb");
    char* notes = slurp("modules/shell/notes.nb");
    char* ide = slurp("modules/shell/ide.nb");
    if (!clock || !notes || !ide) { printf("update: run from the top directory\n"); return 2; }

    /* 2. The user set sides 4 (recorded); the update ships sides 6 and
     *    new code: sides stays 4, the code is the update's. */
    char* fresh = merge_update(NULL, clock, &len, kept, sizeof kept);
    char* t1 = with(fresh, "sides", "4", "sides");
    char* t2 = with(fresh, "x", "300", "sides x");
    char* user = with(t2, "sides", "4", "sides x");
    char* upd0 = replace(clock, "// description:", "// description: NEW TEXT");
    char* upd = with(upd0, "sides", "6", NULL);
    char* m = merge_update(user, upd, &len, kept, sizeof kept);
    check("clock: sides kept (4)", !strcmp(val(m, "sides"), "4"));
    check("clock: x kept (300)", !strcmp(val(m, "x"), "300"));
    check("clock: new description arrives", strstr(m, "// description: NEW TEXT") != NULL);
    check("clock: changed lists sides and x", changed_has(m, "sides") && changed_has(m, "x"));
    check("clock: kept says x sides", !strcmp(kept, "x sides"));
    check("clock: an unchanged key takes the update's",
          !strcmp(val(m, "y"), val(upd, "y")));
    char* m2 = merge_update(m, upd, &len, kept, sizeof kept);
    check("clock: merging again changes nothing", !strcmp(m2, m));
    free(m2); free(t1);

    /* 3. A legacy file (no changed:): every value is kept; a key the
     *    update adds arrives; what was kept and differs is listed. */
    char* legacy = with(clock, "x", "123", NULL);
    char* upd2 = with(upd, "brand_new_key", "7", NULL);
    m2 = merge_update(legacy, upd2, &len, kept, sizeof kept);
    check("legacy: x kept (123)", !strcmp(val(m2, "x"), "123"));
    check("legacy: sides kept (the old 4)", !strcmp(val(m2, "sides"), val(clock, "sides")));
    check("legacy: a new key arrives", !strcmp(val(m2, "brand_new_key"), "7"));
    check("legacy: changed lists x and sides, not y",
          changed_has(m2, "x") && changed_has(m2, "sides") && !changed_has(m2, "y") &&
          !changed_has(m2, "brand_new_key"));
    free(m2);
    char* legacy2 = with(clock, "old_only", "5", NULL);
    m2 = merge_update(legacy2, clock, &len, kept, sizeof kept);
    check("legacy: a key only the old file has is kept", !strcmp(val(m2, "old_only"), "5") &&
          changed_has(m2, "old_only"));
    free(m2);
    /* a key only in the old file, not listed: dropped */
    char* nl = with(fresh, "old_only", "5", "");
    m2 = merge_update(nl, clock, &len, kept, sizeof kept);
    check("a key only the old file has, not changed, is dropped", !strcmp(val(m2, "old_only"), "(none)"));
    free(m2);
    /* the shell writes "*" for a legacy file that then changed */
    {
        app_t* a = parse_module_file(clock);
        chg_add(a, "x");
        char* t = compose_alloc(a, &len);
        check("legacy file that changed: writes changed: * x", strstr(t, "// changed: * x") != NULL);
        app_t* b = parse_module_file(t);
        check("and reads it back as legacy with x", b->chg_legacy && chg_has(b, "x"));
        free_module_file(a); free_module_file(b); free(t);
    }

    /* 4. ide: a new toolbar value the user never changed arrives. */
    char* ide_user = merge_update(NULL, ide, &len, kept, sizeof kept);
    char* ide_user2 = with(ide_user, "x", "40", "x");
    char* ide_upd = with(ide, "toolbar", "run save new", NULL);
    m2 = merge_update(ide_user2, ide_upd, &len, kept, sizeof kept);
    check("ide: the new toolbar arrives", !strcmp(val(m2, "toolbar"), "run save new"));
    check("ide: x kept", !strcmp(val(m2, "x"), "40"));
    free(m2);

    /* 5. Data blocks. */
    char* nf = merge_update(NULL, notes, &len, kept, sizeof kept);
    char* nu = with_block(nf, "notes", "my own text\nline two");
    char* nu2 = with(nu, "x", "0", "block:notes");
    char* nupd = with_block(notes, "notes", "shipped text");
    m2 = merge_update(nu2, nupd, &len, kept, sizeof kept);
    check("notes: a changed block keeps the user's text", !strcmp(block(m2, "notes"), "my own text\nline two"));
    check("notes: it stays listed", changed_has(m2, "block:notes"));
    free(m2);
    char* nu3 = with(nu, "x", "0", "");
    m2 = merge_update(nu3, nupd, &len, kept, sizeof kept);
    check("notes: an unchanged block takes the update's", !strcmp(block(m2, "notes"), "shipped text"));
    free(m2);
    char* extra = with_block(nu2, "mine", "only mine");
    char* extra2 = with(extra, "x", "0", "block:notes block:mine");
    m2 = merge_update(extra2, nupd, &len, kept, sizeof kept);
    check("a changed block only the old file has is kept", !strcmp(block(m2, "mine"), "only mine") &&
          strstr(val(m2, "data"), "mine") != NULL);
    free(m2);
    char* kv_old = with(with_block(nf, "notes", "a: 1\nb: 2"), "x", "0", "block:notes");
    char* kv_new = with_block(notes, "notes", "a: 9\nc: 3");
    m2 = merge_update(kv_old, kv_new, &len, kept, sizeof kept);
    check("a key: value block keeps its lines and gains new keys", !strcmp(block(m2, "notes"), "a: 1\nb: 2\nc: 3"));
    free(m2);

    /* 4. No cap on a block (the person, 2026-12-07): 100 KB of lines go
     *    in whole, are read back at any offset, are written into the
     *    module file and come back the same from it. */
    {
        int big = 100000;
        char* body = malloc((size_t)big + 1);
        for (int k = 0; k < big; k++) body[k] = (k % 61 == 60) ? '\n' : (char)('a' + k % 26);
        body[big] = 0;
        app_t* a = parse_module_file(notes);
        int i = data_find(a, "big", 1);
        data_put(a, "big", body, big);
        check("a 100 KB block goes in whole", i >= 0 && a->blk[i].len == big);
        char piece[100];
        int k = data_read_at(a, i, 70000, piece, sizeof piece);
        check("and reads back past 64 KB", k == 100 && !memcmp(piece, body + 70000, 100));
        int flen;
        char* file = compose_alloc(a, &flen);
        app_t* b = parse_module_file(file);
        int j = data_find(b, "big", 0);
        check("and comes back the same from the file",
              j >= 0 && b->blk[j].len == big && !memcmp(b->blk[j].text, body, (size_t)big));
        free_module_file(a); free_module_file(b); free(file); free(body);
    }

    printf("update: merge rules %s\n", fails ? "FAILED" : "all OK");
    return fails ? 1 : 0;
}
