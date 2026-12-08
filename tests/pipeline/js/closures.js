// closures, scope, this, arguments
function counter() { var n = 0; return { inc: function () { return ++n; }, get: function () { return n; } }; }
var c1 = counter(), c2 = counter();
c1.inc(); c1.inc(); c2.inc();
print(c1.get(), c2.get());
var fs = [];
for (var i = 0; i < 3; i++) fs.push((function (k) { return function () { return k * k; }; })(i));
print(fs[0](), fs[1](), fs[2]());
function adder(a) { return function (b) { return a + b; }; }
print(adder(3)(4), adder('x')('y'));
function args() { return arguments.length + ':' + Array.prototype.slice.call(arguments).join('-'); }
print(args(1, 2, 3), args());
var o = { v: 7, f: function () { return this.v; } };
var g = o.f;
print(o.f(), typeof g.call({ v: 9 }), g.call({ v: 9 }), g.apply({ v: 1 }, []));
var bound = o.f.bind({ v: 42 }); print(bound());
var x = 'global';
function shadow() { var x = 'local'; return (function () { return x; })(); }
print(shadow(), x);
print(typeof undefinedThing, (function () { return typeof this; })());
var memo = (function () { var cache = {}; return function fib(n) { if (n < 2) return n; if (cache[n]) return cache[n]; return cache[n] = fib(n - 1) + fib(n - 2); }; })();
print(memo(30), memo(50));
