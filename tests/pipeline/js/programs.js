// small programs: fib, primes, recursion depth, a loop of 10k, string building
function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
print('fib(15) =', fib(15));
var primes = [], sieve = [];
for (var i = 2; i < 200; i++) { if (!sieve[i]) { primes.push(i); for (var j = i * i; j < 200; j += i) sieve[j] = true; } }
print(primes.length, primes.slice(-5));
var sum = 0; for (var k = 0; k < 10000; k++) sum += k % 7; print('loop', sum);
function depth(n) { return n ? depth(n - 1) + 1 : 0; }
print('depth 30:', depth(30));
try { depth(1000); } catch (e) { print('depth 1000:', e.message); }
function hanoi(n, a, b, c, moves) { if (n) { hanoi(n - 1, a, c, b, moves); moves.push(a + c); hanoi(n - 1, b, a, c, moves); } return moves; }
print(hanoi(6, 'A', 'B', 'C', []).length);
var q = [3, 1, 4, 1, 5, 9, 2, 6, 5, 3, 5];
function qs(v) { if (v.length < 2) return v; var p = v[0], l = [], r = []; for (var i = 1; i < v.length; i++) (v[i] < p ? l : r).push(v[i]); return qs(l).concat([p], qs(r)); }
print(qs(q));
var gcd = function (a, b) { return b ? gcd(b, a % b) : a; }; print(gcd(1071, 462));
var t = ''; for (var m = 0; m < 30; m++) t += (m * m).toString(36); print(t);
print(((((((1)))))), [[[[[2]]]]][0][0][0][0][0]);
