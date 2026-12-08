// Closure with 2 user args
function make_pair_op(op) {
  if (op == 1) return (a, b) => a + b;
  return (a, b) => a * b;
}

function test_2arg() {
  let add = make_pair_op(1);
  let mul = make_pair_op(2);
  return add(3, 4) + mul(3, 4);   // 7 + 12 = 19
}

// Closure with no captures
function make_double() {
  return (x) => x + x;
}

function test_no_capture() {
  let d = make_double();
  return d(21);                   // 42
}

// Passing closure to user-defined function
function apply(f, x) {
  return f(x);
}

function test_apply() {
  let times7 = (x) => x * 7;
  return apply(times7, 6);        // 42
}

// Multiple captures
function make_linear(m, b) {
  return (x) => m * x + b;
}

function test_linear() {
  let f = make_linear(3, 5);
  return f(10);                   // 35
}
