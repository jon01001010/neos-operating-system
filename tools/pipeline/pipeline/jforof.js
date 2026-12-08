function sum_arr() {
  let arr = [1, 2, 3, 4, 5];
  let total = 0;
  for (let x of arr) {
    total = total + x;
  }
  return total;   // 15
}

function product_arr() {
  let arr = [2, 3, 4];
  let p = 1;
  for (let n of arr) p = p * n;
  return p;       // 24
}

function count_arr() {
  let arr = [10, 20, 30, 40];
  let count = 0;
  for (let x of arr) count = count + 1;
  return count;   // 4
}

function sum_chars() {
  let s = "ABC";
  let total = 0;
  for (let c of s) total = total + c;
  return total;   // 65+66+67 = 198
}
