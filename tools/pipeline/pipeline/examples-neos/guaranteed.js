function gtd_add(a, b) {
  return a + b;
}

function gtd_square(x) {
  return x * x;
}

function gtd_fact(n) {
  if (n <= 1) return 1;
  return n * gtd_fact(n - 1);
}
