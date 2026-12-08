/* p33: function pointers in structs (a small object system: a class is
 * a table of methods, an object points at its class, a subclass
 * overrides some methods and calls its parent's), a qsort written in C
 * with a comparison callback (several comparisons: ints up and down,
 * structs by key, strings), and callbacks with a context pointer (each
 * over a list, a fold, an event table). */
typedef struct shape shape;
typedef struct {
    const char *name;
    int (*area)(const shape *);
    int (*perimeter)(const shape *);
    void (*scale)(shape *, int);
    long long (*id)(const shape *);
    double (*ratio)(const shape *);
} shape_class;
struct shape { const shape_class *cls; int w, h; };

static int rect_area(const shape *s) { return s->w * s->h; }
static int rect_perim(const shape *s) { return 2 * (s->w + s->h); }
static void rect_scale(shape *s, int k) { s->w *= k; s->h *= k; }
static long long rect_id(const shape *s) { return ((long long)s->w << 32) | (unsigned)s->h; }
static double rect_ratio(const shape *s) { return s->h ? (double)s->w / s->h : 0.0; }
static const shape_class RECT = { "rect", rect_area, rect_perim, rect_scale, rect_id, rect_ratio };

/* a square: a rect whose scale keeps it square, perimeter its own */
static int square_perim(const shape *s) { return 4 * s->w; }
static void square_scale(shape *s, int k) { RECT.scale(s, k); s->h = s->w; }
static const shape_class SQUARE = { "square", rect_area, square_perim, square_scale, rect_id, rect_ratio };

/* a right triangle: area halves the rect's */
static int tri_area(const shape *s) { return RECT.area(s) / 2; }
static int isqrt(int v) { int r = 0; while ((r + 1) * (r + 1) <= v) r++; return r; }
static int tri_perim(const shape *s) { return s->w + s->h + isqrt(s->w * s->w + s->h * s->h); }
static long long tri_id(const shape *s) { return -rect_id(s); }
static const shape_class TRI = { "tri", tri_area, tri_perim, rect_scale, tri_id, rect_ratio };

static const shape_class *const CLASSES[3] = { &RECT, &SQUARE, &TRI };
static shape pool[8];

void make(int i, int cls, int w, int h) {
    shape *s = &pool[i & 7];
    s->cls = CLASSES[(unsigned)cls % 3]; s->w = w; s->h = cls == 1 ? w : h;
}
int area(int i) { const shape *s = &pool[i & 7]; return s->cls->area(s); }
int perimeter(int i) { const shape *s = &pool[i & 7]; return s->cls->perimeter(s); }
void scale(int i, int k) { shape *s = &pool[i & 7]; s->cls->scale(s, k); }
long long id(int i) { const shape *s = &pool[i & 7]; return s->cls->id(s); }
double ratio(int i) { const shape *s = &pool[i & 7]; return s->cls->ratio(s); }
int name_char(int i, int k) { return pool[i & 7].cls->name[k & 3]; }
int total_area(void) { int t = 0; for (int i = 0; i < 8; i++) if (pool[i].cls) t += pool[i].cls->area(&pool[i]); return t; }

/* qsort, in C, with a comparison callback */
static void swap_bytes(char *a, char *b, int n) { while (n--) { char t = *a; *a++ = *b; *b++ = t; } }
static void my_qsort(void *base, int n, int size, int (*cmp)(const void *, const void *)) {
    char *b = base;
    if (n < 2) return;
    char *pivot = b + (n / 2) * size;
    swap_bytes(pivot, b + (n - 1) * size, size);
    pivot = b + (n - 1) * size;
    int store = 0;
    for (int i = 0; i < n - 1; i++)
        if (cmp(b + i * size, pivot) < 0) { swap_bytes(b + i * size, b + store * size, size); store++; }
    swap_bytes(b + store * size, pivot, size);
    my_qsort(b, store, size, cmp);
    my_qsort(b + (store + 1) * size, n - store - 1, size, cmp);
}
static int up(const void *a, const void *b) { int x = *(const int *)a, y = *(const int *)b; return (x > y) - (x < y); }
static int down(const void *a, const void *b) { return up(b, a); }
static int by_abs(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b; x = x < 0 ? -x : x; y = y < 0 ? -y : y; return x - y ? x - y : up(a, b);
}
struct pair { int key; long long val; };
static int by_key(const void *a, const void *b) { return ((const struct pair *)a)->key - ((const struct pair *)b)->key; }
static int my_strcmp(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return (unsigned char)*a - (unsigned char)*b; }
static int by_str(const void *a, const void *b) { return my_strcmp(*(const char *const *)a, *(const char *const *)b); }

static int nums[32];
int sort_nums(int how, int seed) {
    static int (*const cmps[3])(const void *, const void *) = { up, down, by_abs };
    unsigned r = (unsigned)seed;
    for (int i = 0; i < 32; i++) { r = r * 1103515245u + 12345u; nums[i] = (int)(r >> 16) % 2001 - 1000; }
    my_qsort(nums, 32, sizeof nums[0], cmps[(unsigned)how % 3]);
    int h = 0;
    for (int i = 0; i < 32; i++) h = h * 33 + nums[i];
    return h;
}
int nums_at(int i) { return nums[i & 31]; }
long long sort_pairs(int seed) {
    struct pair ps[12];
    unsigned r = (unsigned)seed;
    for (int i = 0; i < 12; i++) { r = r * 69069u + 1u; ps[i].key = (int)(r >> 20); ps[i].val = (long long)r * (i + 1); }
    my_qsort(ps, 12, sizeof ps[0], by_key);
    long long h = 0;
    for (int i = 0; i < 12; i++) h = h * 1000003 + ps[i].val + ps[i].key;
    return h;
}
int sort_words(int k) {
    const char *w[9] = { "pear", "apple", "fig", "banana", "kiwi", "apricot", "date", "cherry", "app" };
    my_qsort(w, 9, sizeof w[0], by_str);
    return w[(unsigned)k % 9][0] * 256 + w[(unsigned)k % 9][1];
}

/* callbacks with a context pointer */
typedef void (*visit)(void *ctx, int v);
static void each(const int *xs, int n, visit f, void *ctx) { for (int i = 0; i < n; i++) f(ctx, xs[i]); }
struct stats { int n, sum, max; };
static void add_stat(void *c, int v) { struct stats *s = c; s->n++; s->sum += v; if (v > s->max) s->max = v; }
static void count_even(void *c, int v) { if (!(v & 1)) ++*(int *)c; }
int stats_of(int how) {
    static const int xs[10] = { 4, -7, 19, 0, 8, 8, -2, 33, 5, 12 };
    struct stats s = { 0, 0, -1000 };
    int even = 0;
    each(xs, 10, add_stat, &s);
    each(xs, 10, count_even, &even);
    return how == 0 ? s.sum : how == 1 ? s.max : how == 2 ? s.n : even;
}
/* an event table: handlers registered at run time, fired in order */
typedef int (*handler)(int);
static handler handlers[16];
static int nh;
static int h_double(int x) { return x * 2; }
static int h_inc(int x) { return x + 1; }
static int h_neg(int x) { return -x; }
static int h_sq(int x) { return x * x; }
void on(int which) { static const handler hs[4] = { h_double, h_inc, h_neg, h_sq }; if (nh < 16) handlers[nh++] = hs[(unsigned)which % 4]; }
void off_all(void) { nh = 0; }
int fire(int x) { for (int i = 0; i < nh; i++) x = handlers[i](x); return x; }
