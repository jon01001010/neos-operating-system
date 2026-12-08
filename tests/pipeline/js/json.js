// JSON.parse / JSON.stringify
var text = '{"name":"NEos","cores":4,"ok":true,"list":[1,2.5,-3e-7,null],"nested":{"x":{},"y":[]},"s":"tab\\tq\\"u\\u00e9"}';
var o = JSON.parse(text);
print(o.name, o.cores + 1, o.list.length, o.list[2], o.nested.y.length, o.s);
print(JSON.stringify(o));
print(JSON.stringify(o, null, 2));
print(JSON.stringify([1, 'a', null, undefined, function () {}, { u: undefined }]));
print(JSON.stringify({ d: new Date(0) }), JSON.stringify('q \u00e9\n'), JSON.stringify(0.1 + 0.2));
print(JSON.stringify({ a: 1, b: [1, 2], c: 'x' }, ['a', 'c']));
print(JSON.stringify({ a: 5, b: 6 }, function (k, v) { return typeof v === 'number' ? v * 2 : v; }));
print(JSON.parse('[1, 2, 3]', function (k, v) { return typeof v === 'number' ? v + 1 : v; }).join(' '));
var round = JSON.parse(JSON.stringify({ deep: { er: [{ x: 1 }, { y: [true, false] }] } }));
print(round.deep.er[1].y[1], JSON.stringify(round));
try { JSON.parse('{bad}'); } catch (e) { print(e.name); }
print(JSON.stringify({ toJSON: function () { return 'custom'; } }));
