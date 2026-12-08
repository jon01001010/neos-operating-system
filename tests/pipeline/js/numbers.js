// numbers: arithmetic and how numbers print
print(0.1 + 0.2, 1 / 3, 2 / 3, 1e21, 1e-7, 123456789012345680000);
print(-0, 1 / -0, 0 / 0, 1 / 0, -1 / 0, Math.pow(2, 53), Math.pow(2, 53) + 1);
print(5 % 3, -5 % 3, 5.5 % 2, 2 * 3.5, 7 / 2 | 0, -7 >> 1, -7 >>> 28, 1 << 31);
print((123.456).toFixed(2), (0.000001234).toExponential(3), (1234.5678).toPrecision(6));
print((255).toString(16), (255).toString(2), parseInt('ff', 16), parseInt('0x1A'), parseFloat('3.25e2x'));
print(Number('  42  '), Number(''), Number('1e3'), Number('abc'), +true, +[], +[7]);
print(Math.sqrt(2), Math.floor(-2.5), Math.ceil(-2.5), Math.round(2.5), Math.round(-2.5), Math.abs(-3));
print(Math.max(1, 9, 3), Math.min(), Math.max(), Math.sin(0), Math.cos(0), Math.exp(1), Math.log(10));
print(Math.atan2(1, 1), Math.PI, Math.E, Math.tan(0.5), Math.asin(1), Math.acos(0.5));
print(Number.MAX_VALUE, Number.MIN_VALUE, isNaN(NaN), isFinite(1e308 * 10), 0.1 * 3, 9007199254740993);
var s = 0; for (var i = 1; i <= 100; i++) s += 1 / i; print(s);
print(1e300 * 1e10, -1e-320, 5e-324, 2.2250738585072014e-308, 100 .toString(), (1e21).toFixed(2));
