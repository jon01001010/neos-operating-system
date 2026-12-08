function arr_indexof_yes() { let a = [10, 20, 30]; return a.indexOf(20); }   // 1
function arr_indexof_no() { let a = [10, 20, 30]; return a.indexOf(99); }    // -1
function arr_includes_yes() { let a = [10, 20, 30]; return a.includes(30); } // 1
function arr_includes_no() { let a = [10, 20, 30]; return a.includes(99); }  // 0
function arr_slice_len() { let a = [1, 2, 3, 4, 5]; let b = a.slice(1, 4); return b.length; }   // 3
function arr_slice_first() { let a = [1, 2, 3, 4, 5]; let b = a.slice(1, 4); return b[0]; }     // 2
function arr_slice_last() { let a = [1, 2, 3, 4, 5]; let b = a.slice(1, 4); return b[2]; }      // 4
function arr_concat_len() { let a = [1, 2]; let b = [3, 4, 5]; let c = a.concat(b); return c.length; } // 5
function arr_concat_mid() { let a = [1, 2]; let b = [3, 4, 5]; let c = a.concat(b); return c[2]; }      // 3
function arr_reverse_first() { let a = [1, 2, 3, 4]; a.reverse(); return a[0]; }   // 4
function arr_reverse_last() { let a = [1, 2, 3, 4]; a.reverse(); return a[3]; }    // 1
function arr_sort_first() { let a = [3, 1, 4, 1, 5]; a.sort(); return a[0]; }      // 1
function arr_sort_last() { let a = [3, 1, 4, 1, 5]; a.sort(); return a[4]; }       // 5
