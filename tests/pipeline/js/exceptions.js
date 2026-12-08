// exceptions: try/catch/finally (MuJS: setjmp/longjmp)
function f(n) { if (n === 0) throw new Error('bottom'); return f(n - 1); }
try { f(10); } catch (e) { print('caught', e.message, e instanceof Error, e.name); }
var log = [];
function g() { try { log.push('try'); return 'from try'; } finally { log.push('finally'); } }
print(g(), log.join(','));
function h() { try { throw 1; } catch (e) { return 'catch ' + e; } finally { log.push('h'); } }
print(h(), log.join(','));
function tf() { try { throw new TypeError('inner'); } finally { print('inner finally'); } }
try { tf(); } catch (e) { print('outer', e.name, e.message); }
try { null.x; } catch (e) { print(e.name); }
try { undefinedVar; } catch (e) { print(e.name, e.message); }
try { throw { code: 42 }; } catch (e) { print('object thrown', e.code); }
try { eval('1 +'); } catch (e) { print(e.name); }
try { new Array(-1); } catch (e) { print(e.name); }
function rethrow() { try { throw new RangeError('r'); } catch (e) { throw e; } }
try { rethrow(); } catch (e) { print('rethrown', e.name, e.message); }
var n = 0; for (var i = 0; i < 100; i++) { try { if (i % 3) throw i; n++; } catch (e) { n += 2; } }
print(n);
function deep(k) { try { return k > 0 ? deep(k - 1) + 1 : (function () { throw 'x'; })(); } finally { n++; } }
try { deep(8); } catch (e) { print('deep', e, n); }
print(String(new Error('m')), Error('n').message);
