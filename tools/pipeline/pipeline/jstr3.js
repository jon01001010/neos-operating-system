function rep_3() { let s = "ab"; let r = s.repeat(3); return r.length; }   // 6
function rep_byte() { let s = "ab"; let r = s.repeat(3); return r.charCodeAt(4); }  // 'a' = 97
function up_len() { let s = "Hello"; let r = s.toUpperCase(); return r.length; }   // 5
function up_byte() { let s = "Hello"; let r = s.toUpperCase(); return r.charCodeAt(1); }  // 'E' = 69
function low_byte() { let s = "Hello"; let r = s.toLowerCase(); return r.charCodeAt(0); }  // 'h' = 104
function trim_len() { let s = "  hi  "; let r = s.trim(); return r.length; }   // 2
function trim_byte() { let s = "  hi  "; let r = s.trim(); return r.charCodeAt(0); }  // 'h' = 104
