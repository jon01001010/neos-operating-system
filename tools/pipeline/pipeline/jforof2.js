function find_first_big() {
  let arr = [3, 1, 4, 1, 5, 9, 2, 6];
  for (let x of arr) {
    if (x > 5) return x;
  }
  return -1;     // 9
}

function sum_evens() {
  let arr = [1, 2, 3, 4, 5, 6];
  let total = 0;
  for (let x of arr) {
    if (x % 2 == 1) continue;
    total = total + x;
  }
  return total;  // 2+4+6 = 12
}

function break_at_3() {
  let arr = [1, 2, 3, 4, 5];
  let last = 0;
  for (let x of arr) {
    if (x == 3) break;
    last = x;
  }
  return last;   // 2
}
