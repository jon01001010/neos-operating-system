/* p5: a global counter kept between calls; a table in the data segment */
static int counter = 7;
static const short table[5] = { -3, 100, -2000, 30000, 5 };
int bump(int by) { counter += by; return counter; }
int get_counter(void) { return counter; }
int table_at(int i) { return table[i]; }   /* signed 16-bit loads */
