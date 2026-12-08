/* p13: structs and arrays of structs in the module's memory */
struct item { int id; short qty; unsigned char flags; char tag; int price; };
static struct item stock[8];
static int n_items;
int add_item(int id, int qty, int price, int flags) {
    if (n_items >= 8) return -1;
    struct item *it = &stock[n_items];
    it->id = id; it->qty = (short)qty; it->price = price;
    it->flags = (unsigned char)flags; it->tag = (char)('a' + n_items);
    return n_items++;
}
int total_value(void) {
    int t = 0;
    for (int i = 0; i < n_items; i++) t += stock[i].qty * stock[i].price;
    return t;
}
int find_qty(int id) {
    for (int i = 0; i < n_items; i++) if (stock[i].id == id) return stock[i].qty;
    return -1;
}
int flags_of(int i) { return i >= 0 && i < n_items ? stock[i].flags + (stock[i].tag << 8) : -1; }
/* (a struct of 8 bytes is copied as one 64-bit value: that waits for
 * part 3, i64; see p8) */
