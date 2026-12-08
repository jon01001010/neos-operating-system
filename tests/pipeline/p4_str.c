/* p4: a static string in the data segment */
static const char msg[] = "hello, neos";
int str_len(void) { int n = 0; while (msg[n]) n++; return n; }
int str_at(int i) { return (unsigned char)msg[i]; }
int str_sum(void) { int s = 0; for (const char *p = msg; *p; p++) s += *p; return s; }
