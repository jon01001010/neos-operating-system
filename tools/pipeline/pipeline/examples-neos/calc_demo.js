function calc_sum_arr() {
  let arr = [1, 2, 3, 4, 5];
  let total = 0;
  for (let x of arr) {
    total = total + x;
  }
  return total;
}

function calc_max() {
  let arr = [3, 1, 4, 1, 5, 9, 2, 6];
  let m = arr[0];
  for (let x of arr) {
    if (x > m) m = x;
  }
  return m;
}

function calc_squares_sum(n) {
  let s = 0;
  for (let i = 0; i < n; i = i + 1) {
    s = s + i * i;
  }
  return s;
}
