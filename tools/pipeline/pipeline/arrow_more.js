// arrow_more.js — exercise HOFs and captures in more shapes

/** @param {number[]} arr */
function squares(arr) {
    return arr.map(x => x * x);
}

/** @param {number[]} arr */
function product(arr) {
    return arr.reduce((acc, x) => acc * x, 1);
}

/** @param {number[]} arr */
function count_evens(arr) {
    return arr.filter(x => x % 2 == 0).reduce((a, b) => a + 1, 0);
}

/** @param {number[]} arr */
function within(arr, lo, hi) {
    return arr.filter(x => x >= lo && x <= hi);
}

/** @param {number[]} arr */
function offset_all(arr, base) {
    // Two captured vars: base from enclosing scope, and bias computed inside
    let bias = base * 2;
    return arr.map(x => x + base + bias);
}

/** @param {number[]} arr */
function chain_demo(arr) {
    // map → filter → reduce, three HOFs in one expression
    return arr.map(x => x + 10).filter(x => x > 15).reduce((s, x) => s + x, 0);
}
