function test_simple() {
  let s = '{"port": 8080}';
  let j = JSON.parse(s);
  return j.port.intValue();      // 8080
}

function test_nested() {
  let s = '{"server": {"port": 9000, "name": "neos"}}';
  let j = JSON.parse(s);
  return j.server.port.intValue();    // 9000
}

function test_arr_len() {
  let s = '{"items": [10, 20, 30, 40, 50]}';
  let j = JSON.parse(s);
  return j.items.length;     // 5
}

function test_arr_get() {
  let s = '[100, 200, 300]';
  let j = JSON.parse(s);
  return j[1].intValue();    // 200
}

function test_arithmetic() {
  let s = '{"a": 10, "b": 32}';
  let j = JSON.parse(s);
  return j.a + j.b;          // 42 (auto-coerce in BinaryOp)
}

function test_arr_iter() {
  let s = '{"nums": [1, 2, 3, 4]}';
  let j = JSON.parse(s);
  let total = 0;
  let nums = j.nums;
  let n = nums.length;
  for (let i = 0; i < n; i = i + 1) {
    total = total + nums[i];
  }
  return total;              // 10
}

function test_bool() {
  let s = '{"active": true, "stale": false}';
  let j = JSON.parse(s);
  return j.active.boolValue() - j.stale.boolValue();   // 1 - 0 = 1
}

function test_typeof_int() {
  let s = '{"n": 42}';
  let j = JSON.parse(s);
  return j.n.typeOf();       // 3 (int)
}

function test_typeof_obj() {
  let s = '{"x": {"y": 1}}';
  let j = JSON.parse(s);
  return j.x.typeOf();       // 7 (object)
}
