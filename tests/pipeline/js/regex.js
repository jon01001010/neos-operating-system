// regular expressions
print(/a(b+)c/.exec('xxabbbcyy'), /^\d{3}-\d{4}$/.test('555-1234'), /x/i.test('X'));
print('2026-12-02'.replace(/(\d+)-(\d+)-(\d+)/, '$3.$2.$1'));
print('a1b22c333'.match(/\d+/g).join('|'), 'one two  three'.split(/\s+/).length);
var re = /(\w)(\d)/g, m, out = [];
while ((m = re.exec('a1 b2 c3')) !== null) out.push(m[1] + '=' + m[2] + '@' + m.index);
print(out.join(' '), re.lastIndex);
print('Hello World'.replace(/o/g, function (s, i) { return '[' + i + ']'; }));
print(/(?:ab)+/.exec('ababab')[0], /a(?=b)/.exec('ac ab').index, /a(?!b)/.exec('ab ac').index);
print('caMel CaSe'.replace(/[A-Z]/g, function (c) { return '_' + c.toLowerCase(); }));
print(/^[\w.+-]+@[\w-]+\.[\w.]+$/.test('someone@example.com'), /\bfoo\b/.test('a foo b'));
print(new RegExp('a.c', 'g').source, /[^abc]/.exec('abcd')[0], 'aaa'.replace(/a*?/g, '-'));
print('x,y;z'.split(/[,;]/), /(a)|(b)/.exec('b'));
