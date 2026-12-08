/* p21: nested loops with break and continue, a goto, early returns:
 * the control flow -O1/-O2 turns into blocks and branches */
int primes_below(int n) {
    int count = 0;
    for (int i = 2; i < n; i++) {
        int prime = 1;
        for (int d = 2; d * d <= i; d++) {
            if (i % d == 0) { prime = 0; break; }
        }
        if (!prime) continue;
        count++;
    }
    return count;
}
int find_pair(int target) {
    for (int a = 0; a < 50; a++) {
        if (a % 7 == 3) continue;
        for (int b = a; b < 50; b++) {
            if (b % 5 == 4) continue;
            if (a * b == target) return a * 100 + b;
            if (a * b > target) break;
        }
    }
    return -1;
}
int search(int key) {
    static const int grid[4][5] = { { 1, 2, 3, 4, 5 }, { 6, 7, 8, 9, 10 }, { 11, 12, 13, 14, 15 }, { 16, 17, 18, 19, 20 } };
    int r, c;
    for (r = 0; r < 4; r++)
        for (c = 0; c < 5; c++)
            if (grid[r][c] == key) goto found;
    return -1;
found:
    return r * 10 + c;
}
int collatz(int n) {
    int steps = 0;
    while (n != 1) {
        if (steps > 1000) return -1;
        if (n & 1) n = 3 * n + 1; else n >>= 1;
        steps++;
    }
    return steps;
}
int triangle(int n) {
    int s = 0, i = 0;
    do {
        int j = 0;
        while (1) {
            if (j > i) break;
            s += (i + j) & 1 ? j : -j;
            j++;
        }
        i++;
    } while (i < n);
    return s;
}
