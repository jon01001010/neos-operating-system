/* p19: char and short, signed and unsigned: loads, stores, widening */
static signed char sc[4] = { -128, -1, 0, 127 };
static unsigned char uc[4] = { 255, 128, 1, 0 };
static short ss[4] = { -32768, -2, 300, 32767 };
static unsigned short us[4] = { 65535, 32768, 2, 0 };
int sc_at(int i) { return sc[i & 3]; }
int uc_at(int i) { return uc[i & 3]; }
int ss_at(int i) { return ss[i & 3]; }
int us_at(int i) { return us[i & 3]; }
int store_sc(int i, int v) { sc[i & 3] = (signed char)v; return sc[i & 3] * 3; }
int store_us(int i, int v) { us[i & 3] = (unsigned short)v; return us[i & 3] + 1; }
int narrow(int v) { signed char a = (signed char)v; unsigned char b = (unsigned char)v; short c = (short)v; unsigned short d = (unsigned short)v; return a + b + c + d; }
int sum_bytes(int n) {
    static const unsigned char raw[] = { 0x80, 0x7f, 0xff, 0x00, 0x10, 0xfe, 0x01, 0x81 };
    int s = 0;
    for (int i = 0; i < n && i < 8; i++) s += (signed char)raw[i] * 1000 + raw[i];
    return s;
}
