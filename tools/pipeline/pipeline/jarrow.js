function double_all(arr) {
  return arr.map(x => x * 2);
}

function sum_pos(arr) {
  return arr.filter(x => x > 0).reduce((a, b) => a + b, 0);
}

function with_capture(arr, factor) {
  return arr.map(x => x * factor);
}
