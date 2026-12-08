function make_adder(n) {
  let inc = (x) => x + n;
  return inc;
}

function test_adder() {
  let add3 = make_adder(3);
  let add10 = make_adder(10);
  return add3(7) + add10(5);   // 10 + 15 = 25
}

function test_counter() {
  let base = 100;
  let f = (x) => x + base;
  return f(7);                  // 107
}
