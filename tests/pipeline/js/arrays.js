// arrays: sort, map, filter, reduce ...
var a = [5, 3, 9, 1, 7, 2, 8];
print(a.slice().sort(), a.slice().sort(function (x, y) { return y - x; }), [10, 9, 1, 100].sort());
print(a.map(function (x) { return x * x; }), a.filter(function (x) { return x % 2; }), a.reduce(function (s, x) { return s + x; }, 0));
print(a.indexOf(9), a.lastIndexOf(42), a.some(function (x) { return x > 8; }), a.every(function (x) { return x > 0; }));
var b = a.slice(); b.push(4, 6); b.unshift(0); var popped = b.pop(), shifted = b.shift();
print(b, popped, shifted, b.length, b.splice(2, 3, 'x', 'y'), b);
print([1, [2, [3, [4]]]].join(';'), [3, 1, 2].reverse(), [1, 2, 3].concat([4], 5, [[6]]).length);
var people = [{ n: 'Ann', a: 31 }, { n: 'Bob', a: 25 }, { n: 'Cy', a: 31 }, { n: 'Di', a: 19 }];
print(people.sort(function (x, y) { return x.a - y.a || (x.n < y.n ? -1 : x.n > y.n ? 1 : 0); }).map(function (p) { return p.n; }).join(' '));
var big = []; for (var i = 0; i < 1000; i++) big.push((i * 7919) % 1009);
big.sort(function (x, y) { return x - y; }); print(big[0], big[500], big[999], big.length);
var sparse = []; sparse[5] = 1; print(sparse.length, sparse.join('-'), 2 in sparse);
print(Array.prototype.map.call('abc', function (c) { return c + c; }), [, 1].length, new Array(3).length);
print([1, 2, 3].reduceRight(function (s, x) { return s + x; }, ''), [].reduce(function (s, x) { return s; }, 'empty'));
var arr2 = [[1, 2], [3, 4]]; arr2.forEach(function (r, i) { r.push(i); }); print(JSON.stringify(arr2));
