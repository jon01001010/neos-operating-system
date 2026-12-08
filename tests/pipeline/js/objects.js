// prototypes, constructors, properties
function Animal(name) { this.name = name; }
Animal.prototype.speak = function () { return this.name + ' makes a sound'; };
function Dog(name) { Animal.call(this, name); }
Dog.prototype = Object.create(Animal.prototype);
Dog.prototype.constructor = Dog;
Dog.prototype.speak = function () { return this.name + ' barks; ' + Animal.prototype.speak.call(this); };
var d = new Dog('Rex');
print(d.speak(), d instanceof Dog, d instanceof Animal, Object.getPrototypeOf(d) === Dog.prototype);
print(Object.keys({ b: 1, a: 2, c: 3 }).join(','), 'a' in { a: 1 }, ({}).hasOwnProperty('toString'));
var p = {}; Object.defineProperty(p, 'x', { value: 5, writable: false, enumerable: false });
p.x = 9; print(p.x, Object.keys(p).length, JSON.stringify(Object.getOwnPropertyDescriptor(p, 'x')));
var acc = { _v: 1, get v() { return this._v * 10; }, set v(n) { this._v = n; } };
acc.v = 4; print(acc.v);
var frozen = Object.freeze({ a: 1 }); frozen.a = 2; print(frozen.a, Object.isFrozen(frozen));
var counts = {}; 'the quick brown the lazy the'.split(' ').forEach(function (w) { counts[w] = (counts[w] || 0) + 1; });
print(JSON.stringify(counts));
print(String(new Date(0).getTime()), typeof null, typeof [], Array.isArray([]), typeof function () {});
var proto = { hello: function () { return 'hi ' + this.n; } };
var child = Object.create(proto, { n: { value: 'there', enumerable: true } });
print(child.hello(), Object.keys(child));
print(({}).toString(), [1, [2, 3]].toString(), String(null), String(undefined), {} + '');
