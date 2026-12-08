/* p35: C nested deeper than NB's 32 blocks, not by a switch: loops in
 * loops in ifs (24 loops, each with an if: about 50 WebAssembly blocks),
 * 45 ifs inside each other with elses, a goto out of the middle and a
 * continue of an outer loop from deep inside, a switch at the bottom of a
 * deep nest, and values carried through the nest (?: with calls). The
 * translation lays the deepest part out as parts in a loop. */
static int g(int x) { return x * 3 + 1; }
static int h(int x) { return x ^ 0x55; }
int loops24(int n) {
    int s = 0;
    for (int v0 = 0; v0 < n; v0++)
      for (int v1 = 0; v1 < 2; v1++) if (v1 != v0 || s > 1000000)
      for (int v2 = 0; v2 < 2; v2++) if (v2 != v1 || s > 1000000)
      for (int v3 = 0; v3 < 2; v3++) if (v3 != v2 || s > 1000000)
      for (int v4 = 0; v4 < 2; v4++) if (v4 != v3 || s > 1000000)
      for (int v5 = 0; v5 < 2; v5++) if (v5 != v4 || s > 1000000)
      for (int v6 = 0; v6 < 2; v6++) if (v6 != v5 || s > 1000000)
      for (int v7 = 0; v7 < 2; v7++) if (v7 != v6 || s > 1000000)
      for (int v8 = 0; v8 < 2; v8++) if (v8 != v7 || s > 1000000)
      for (int v9 = 0; v9 < 2; v9++) if (v9 != v8 || s > 1000000)
      for (int v10 = 0; v10 < 2; v10++) if (v10 != v9 || s > 1000000)
      for (int v11 = 0; v11 < 2; v11++) if (v11 != v10 || s > 1000000)
      for (int v12 = 0; v12 < 2; v12++) if (v12 != v11 || s > 1000000)
      for (int v13 = 0; v13 < 2; v13++) if (v13 != v12 || s > 1000000)
      for (int v14 = 0; v14 < 2; v14++) if (v14 != v13 || s > 1000000)
      for (int v15 = 0; v15 < 2; v15++) if (v15 != v14 || s > 1000000)
      for (int v16 = 0; v16 < 2; v16++) if (v16 != v15 || s > 1000000)
      for (int v17 = 0; v17 < 2; v17++) if (v17 != v16 || s > 1000000)
      for (int v18 = 0; v18 < 2; v18++) if (v18 != v17 || s > 1000000)
      for (int v19 = 0; v19 < 2; v19++) if (v19 != v18 || s > 1000000)
      for (int v20 = 0; v20 < 2; v20++) if (v20 != v19 || s > 1000000)
      for (int v21 = 0; v21 < 2; v21++) if (v21 != v20 || s > 1000000)
      for (int v22 = 0; v22 < 2; v22++) if (v22 != v21 || s > 1000000)
      for (int v23 = 0; v23 < 2; v23++) if (v23 != v22 || s > 1000000)
        s += v0 + v1 + v2 + v3 + v4 + v5 + v6 + v7 + v8 + v9 + v10 + v11 + v12 + v13 + v14 + v15 + v16 + v17 + v18 + v19 + v20 + v21 + v22 + v23;
    return s;
}
int ifs45(int x, int y) {
    int r = 0;
    if ((x >> 0) & 1 || y > 0) { r += 1 * (y & 7);
    if ((x >> 1) & 1 || y > 1) { r += 2 * (y & 7);
    if ((x >> 2) & 1 || y > 2) { r += 3 * (y & 7);
    if ((x >> 3) & 1 || y > 3) { r += 4 * (y & 7);
    if ((x >> 4) & 1 || y > 4) { r += 5 * (y & 7);
    if ((x >> 5) & 1 || y > 5) { r += 6 * (y & 7);
    if ((x >> 6) & 1 || y > 6) { r += 7 * (y & 7);
    if ((x >> 7) & 1 || y > 7) { r += 8 * (y & 7);
    if ((x >> 8) & 1 || y > 8) { r += 9 * (y & 7);
    if ((x >> 9) & 1 || y > 9) { r += 10 * (y & 7);
    if ((x >> 10) & 1 || y > 10) { r += 11 * (y & 7);
    if ((x >> 11) & 1 || y > 11) { r += 12 * (y & 7);
    if ((x >> 12) & 1 || y > 12) { r += 13 * (y & 7);
    if ((x >> 13) & 1 || y > 13) { r += 14 * (y & 7);
    if ((x >> 14) & 1 || y > 14) { r += 15 * (y & 7);
    if ((x >> 15) & 1 || y > 15) { r += 16 * (y & 7);
    if ((x >> 16) & 1 || y > 16) { r += 17 * (y & 7);
    if ((x >> 17) & 1 || y > 17) { r += 18 * (y & 7);
    if ((x >> 18) & 1 || y > 18) { r += 19 * (y & 7);
    if ((x >> 19) & 1 || y > 19) { r += 20 * (y & 7);
    if ((x >> 20) & 1 || y > 20) { r += 21 * (y & 7);
    if ((x >> 21) & 1 || y > 21) { r += 22 * (y & 7);
    if ((x >> 22) & 1 || y > 22) { r += 23 * (y & 7);
    if ((x >> 23) & 1 || y > 23) { r += 24 * (y & 7);
    if ((x >> 24) & 1 || y > 24) { r += 25 * (y & 7);
    if ((x >> 25) & 1 || y > 25) { r += 26 * (y & 7);
    if ((x >> 26) & 1 || y > 26) { r += 27 * (y & 7);
    if ((x >> 27) & 1 || y > 27) { r += 28 * (y & 7);
    if ((x >> 28) & 1 || y > 28) { r += 29 * (y & 7);
    if ((x >> 29) & 1 || y > 29) { r += 30 * (y & 7);
    if ((x >> 30) & 1 || y > 30) { r += 31 * (y & 7);
    if ((x >> 0) & 1 || y > 31) { r += 32 * (y & 7);
    if ((x >> 1) & 1 || y > 32) { r += 33 * (y & 7);
    if ((x >> 2) & 1 || y > 33) { r += 34 * (y & 7);
    if ((x >> 3) & 1 || y > 34) { r += 35 * (y & 7);
    if ((x >> 4) & 1 || y > 35) { r += 36 * (y & 7);
    if ((x >> 5) & 1 || y > 36) { r += 37 * (y & 7);
    if ((x >> 6) & 1 || y > 37) { r += 38 * (y & 7);
    if ((x >> 7) & 1 || y > 38) { r += 39 * (y & 7);
    if ((x >> 8) & 1 || y > 39) { r += 40 * (y & 7);
    if ((x >> 9) & 1 || y > 40) { r += 41 * (y & 7);
    if ((x >> 10) & 1 || y > 41) { r += 42 * (y & 7);
    if ((x >> 11) & 1 || y > 42) { r += 43 * (y & 7);
    if ((x >> 12) & 1 || y > 43) { r += 44 * (y & 7);
    if ((x >> 13) & 1 || y > 44) { r += 45 * (y & 7);
        r = r * 3 + (x & y);
    } else { r -= 44; if (r < -1044) return r; }
    } else { r -= 43; if (r < -1043) return r; }
    } else { r -= 42; if (r < -1042) return r; }
    } else { r -= 41; if (r < -1041) return r; }
    } else { r -= 40; if (r < -1040) return r; }
    } else { r -= 39; if (r < -1039) return r; }
    } else { r -= 38; if (r < -1038) return r; }
    } else { r -= 37; if (r < -1037) return r; }
    } else { r -= 36; if (r < -1036) return r; }
    } else { r -= 35; if (r < -1035) return r; }
    } else { r -= 34; if (r < -1034) return r; }
    } else { r -= 33; if (r < -1033) return r; }
    } else { r -= 32; if (r < -1032) return r; }
    } else { r -= 31; if (r < -1031) return r; }
    } else { r -= 30; if (r < -1030) return r; }
    } else { r -= 29; if (r < -1029) return r; }
    } else { r -= 28; if (r < -1028) return r; }
    } else { r -= 27; if (r < -1027) return r; }
    } else { r -= 26; if (r < -1026) return r; }
    } else { r -= 25; if (r < -1025) return r; }
    } else { r -= 24; if (r < -1024) return r; }
    } else { r -= 23; if (r < -1023) return r; }
    } else { r -= 22; if (r < -1022) return r; }
    } else { r -= 21; if (r < -1021) return r; }
    } else { r -= 20; if (r < -1020) return r; }
    } else { r -= 19; if (r < -1019) return r; }
    } else { r -= 18; if (r < -1018) return r; }
    } else { r -= 17; if (r < -1017) return r; }
    } else { r -= 16; if (r < -1016) return r; }
    } else { r -= 15; if (r < -1015) return r; }
    } else { r -= 14; if (r < -1014) return r; }
    } else { r -= 13; if (r < -1013) return r; }
    } else { r -= 12; if (r < -1012) return r; }
    } else { r -= 11; if (r < -1011) return r; }
    } else { r -= 10; if (r < -1010) return r; }
    } else { r -= 9; if (r < -1009) return r; }
    } else { r -= 8; if (r < -1008) return r; }
    } else { r -= 7; if (r < -1007) return r; }
    } else { r -= 6; if (r < -1006) return r; }
    } else { r -= 5; if (r < -1005) return r; }
    } else { r -= 4; if (r < -1004) return r; }
    } else { r -= 3; if (r < -1003) return r; }
    } else { r -= 2; if (r < -1002) return r; }
    } else { r -= 1; if (r < -1001) return r; }
    } else { r -= 0; if (r < -1000) return r; }
    return r;
}
int search(int n, int target) {
    int found = -1, steps = 0;
    for (int a = 0; a < n; a++) {
      for (int b = 0; b < n; b++) {
        if (b > a + 3) continue;
        for (int c = 0; c < n; c++) {
          for (int d = 0; d < 4; d++) {
            for (int e = 0; e < 3; e++) {
              for (int f = 0; f < 3; f++) {
                for (int g2 = 0; g2 < 2; g2++) {
                  for (int h2 = 0; h2 < 2; h2++) {
                    for (int i = 0; i < 2; i++) {
                      for (int j = 0; j < 2; j++) {
                        for (int k = 0; k < 2; k++) {
                          for (int l = 0; l < 2; l++) {
                            steps++;
                            if (((a * 7 + b * 5 + c * 3 + d + e + f) & 15) == 15 && l) continue;
                            if (a * 1000 + b * 100 + c * 10 + d + e + f + g2 + h2 + i + j + k + l == target) {
                              found = a * 100 + b * 10 + c; goto done;
                            }
                            if (k && j && i && h2 && g2 && f == 2 && e == 2 && d == 3 && c == n - 1 && b > 2) break;
                          }
                        }
                      }
                    }
                  }
                }
              }
            }
          }
        }
      }
    }
done:
    return found * 100000 + steps % 100000;
}
int deep_switch(int n, int m) {
    int s = 0;
    for (int w0 = 0; w0 < n; w0++) if ((w0 + m) % 3 != 2)
    for (int w1 = 0; w1 < 2; w1++) if ((w1 + m) % 3 != 2)
    for (int w2 = 0; w2 < 2; w2++) if ((w2 + m) % 3 != 2)
    for (int w3 = 0; w3 < 2; w3++) if ((w3 + m) % 3 != 2)
    for (int w4 = 0; w4 < 2; w4++) if ((w4 + m) % 3 != 2)
    for (int w5 = 0; w5 < 2; w5++) if ((w5 + m) % 3 != 2)
    for (int w6 = 0; w6 < 2; w6++) if ((w6 + m) % 3 != 2)
    for (int w7 = 0; w7 < 2; w7++) if ((w7 + m) % 3 != 2)
    for (int w8 = 0; w8 < 2; w8++) if ((w8 + m) % 3 != 2)
    for (int w9 = 0; w9 < 2; w9++) if ((w9 + m) % 3 != 2)
    for (int w10 = 0; w10 < 2; w10++) if ((w10 + m) % 3 != 2)
    for (int w11 = 0; w11 < 2; w11++) if ((w11 + m) % 3 != 2)
    for (int w12 = 0; w12 < 2; w12++) if ((w12 + m) % 3 != 2)
    for (int w13 = 0; w13 < 2; w13++) if ((w13 + m) % 3 != 2)
        switch ((w0 + w5 + w9 + w13 + m) % 7) {
        case 0: s += (w0 ? g(s & 255) : h(s & 255)) + 0; break;
        case 1: s += (w1 ? g(s & 255) : h(s & 255)) + 1; break;
        case 2: s += (w2 ? g(s & 255) : h(s & 255)) + 2; break;
        case 3: s += (w3 ? g(s & 255) : h(s & 255)) + 3; break;
        case 4: s += (w4 ? g(s & 255) : h(s & 255)) + 4; break;
        case 5: s += (w5 ? g(s & 255) : h(s & 255)) + 5; break;
        default: s ^= w1 * 17 + w12; if (s > 100000) goto out;
        }
out:
    return s;
}
