function test_literal_match() {
  let s = "hello world";
  let r = /world/;
  return r.test(s);     // 1
}

function test_literal_no_match() {
  let s = "hello";
  let r = /xyz/;
  return r.test(s);     // 0
}

function test_digit_class() {
  let s = "user42 logged in";
  let r = /\d+/;
  return r.test(s);     // 1
}

function test_word_class() {
  let s = "   ";
  let r = /\w+/;
  return r.test(s);     // 0
}

function test_anchored_start() {
  let s = "hello world";
  let r = /^hello/;
  return r.test(s);     // 1
}

function test_anchored_end() {
  let s = "hello world";
  let r = /world$/;
  return r.test(s);     // 1
}

function test_anchored_end_fail() {
  let s = "hello world";
  let r = /hello$/;
  return r.test(s);     // 0
}

function test_dot_star() {
  let s = "abc-def";
  let r = /a.*f/;
  return r.test(s);     // 1
}

function test_search() {
  let s = "skip 99 then 42";
  let r = /\d+/;
  return s.search(r);   // 5 (position of "99")
}

function test_match_length() {
  let s = "alpha 12345 omega";
  let r = /\d+/;
  return s.match(r);    // 5 (length of "12345")
}

function test_char_class() {
  let s = "abc";
  let r = /[a-z]+/;
  return s.match(r);    // 3
}

function test_optional() {
  let s = "color";
  let r = /colou?r/;
  return r.test(s);     // 1
}
