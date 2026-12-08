function test_charcodeat() { let s = "ABC"; return s.charCodeAt(0); }   // 65
function test_charcodeat2() { let s = "ABC"; return s.charCodeAt(2); }  // 67
function test_startswith_yes() { let s = "hello world"; let p = "hello"; return s.startsWith(p); }  // 1
function test_startswith_no() { let s = "hello world"; let p = "world"; return s.startsWith(p); }   // 0
function test_endswith_yes() { let s = "hello world"; let p = "world"; return s.endsWith(p); }      // 1
function test_endswith_no() { let s = "hello world"; let p = "hello"; return s.endsWith(p); }       // 0
function test_includes_yes() { let s = "hello world"; let p = "lo wo"; return s.includes(p); }      // 1
function test_includes_no() { let s = "hello world"; let p = "xyz"; return s.includes(p); }         // 0
function test_indexof_yes() { let s = "hello world"; let p = "world"; return s.indexOf(p); }        // 6
function test_indexof_no() { let s = "hello world"; let p = "xyz"; return s.indexOf(p); }           // -1
