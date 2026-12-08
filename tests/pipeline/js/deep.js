// deep: what NEos's 256-deep NB calls stopped before c2nb.sh --flat
function r(n) { return n ? r(n - 1) + 1 : 0; }
print('recursion', r(500), r(900));
var open = '', close = '';
for (var i = 0; i < 100; i++) { open += '('; close += ')'; }
print('parentheses', eval(open + '42' + close));
var arr = '1'; for (var j = 0; j < 100; j++) arr = '[' + arr + ']';
print('nested literal', eval(arr + ''.concat('')).length);
var fn = '1'; for (var k = 0; k < 30; k++) fn = '(function(){return ' + fn + ';})()';
print('nested functions', eval(fn));
var deepjson = JSON.parse(arr); var d = 0; while (typeof deepjson === 'object') { deepjson = deepjson[0]; d++; }
print('JSON depth', d, JSON.stringify(JSON.parse(arr)).length);
function walk(o) { return typeof o === 'object' ? 1 + walk(o[0]) : 0; }
print('walk', walk(JSON.parse(arr)));
function ack(m, n) { return m === 0 ? n + 1 : n === 0 ? ack(m - 1, 1) : ack(m - 1, ack(m, n - 1)); }
print('ackermann(2, 3)', ack(2, 3));
try { r(100000); } catch (e) { print('too deep:', e.message); }
