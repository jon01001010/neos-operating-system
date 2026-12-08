function make_arr() {
    let a = [10, 20, 30];
    return a.length;
}

/** @param {number[]} a */
function sum_arr(a) {
    let s = 0;
    let i = 0;
    while (i < a.length) {
        s = s + a[i];
        i = i + 1;
    }
    return s;
}

function fill_squares(n) {
    let a = [];
    let i = 0;
    while (i < n) {
        a.push(i * i);
        i = i + 1;
    }
    return a;
}

/** @param {number[]} a */
function double_idx(a, i) {
    a[i] = a[i] * 2;
    return a[i];
}

/** @param {number[]} a */
function pop_one(a) {
    return a.pop();
}

function chained() {
    let a = [1, 2, 3, 4, 5];
    return sum_arr(a);
}

function squared_sum(n) {
    return sum_arr(fill_squares(n));
}
