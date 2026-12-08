/* p10: float (NB has f32) and double (NB has none) */
float fmadd(float a, float b, float c) { return a * b + c; }
int dbl_half(int x) { double d = x; return (int)(d / 2.0 + 0.25); }
