// string methods
var s = 'The quick brown fox';
print(s.length, s.toUpperCase(), s.toLowerCase(), s.charAt(4), s.charCodeAt(0), s.indexOf('quick'), s.lastIndexOf('o'));
print(s.substring(4, 9), s.slice(-9, -4), s.split(' ').reverse().join(' '));
print('  pad  '.trim() + '|', 'abc'.concat('def', 1), String.fromCharCode(72, 105), 'a-b-c'.split('-', 2));
print('é€😀'.length, encodeURIComponent('a b&c=é'), decodeURIComponent('%E2%82%AC'));
print('abc' < 'abd', 'B' < 'a', 'abc'.localeCompare('abd'), 'x'.repeat ? 'has repeat' : 'no repeat (ES5)');
var words = []; for (var i = 0; i < 5; i++) words.push(String.fromCharCode(97 + i).toUpperCase() + i);
print(words.join(''), 'tic tac toe'.replace('t', 'T'), 'aaa'.split('').join('+'));
print('%' + (12).toString().length, ['a', 'b'].join(), 'one\ntwo'.split('\n').length, 'A\x42');
var big = ''; for (var j = 0; j < 200; j++) big += 'ab'; print(big.length, big.indexOf('ba', 100));
