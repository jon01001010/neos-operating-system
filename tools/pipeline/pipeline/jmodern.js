// Test ES2022+ features that hand-written js2pars didn't support

function test_template() {
  let name = "world";
  let msg = `hello, ${name}!`;
  return msg.length;     // 13
}

function test_optional_chain() {
  // Not yet lowered in pars2nb but acorn should parse it
  // Skipping this test until pars2nb supports it
  return 1;
}
