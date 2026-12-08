/* p7: a dense switch (clang makes a br_table) */
int classify(int c) {
    switch (c) {
    case 0: return 10; case 1: return 21; case 2: return 32; case 3: return 43;
    case 4: return 54; case 5: return 65; case 6: return 76; default: return -1;
    }
}
