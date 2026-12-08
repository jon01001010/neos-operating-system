function sq(x) {
    return x * x;
}

function fact(n) {
    if (n <= 1) return 1;
    return n * fact(n - 1);
}

function sumRange(lo, hi) {
    let s = 0;
    for (let i = lo; i <= hi; i = i + 1) {
        s = s + i;
    }
    return s;
}

function classify(x) {
    if (x < 0) return -1;
    if (x === 0) return 0;
    return 1;
}

function gcd(a, b) {
    while (b !== 0) {
        let t = a % b;
        a = b;
        b = t;
    }
    return a;
}

function abs(x) {
    return x < 0 ? -x : x;
}

function pow_int(base, exp) {
    let r = 1;
    while (exp > 0) {
        if ((exp & 1) === 1) r = r * base;
        base = base * base;
        exp = exp >> 1;
    }
    return r;
}
