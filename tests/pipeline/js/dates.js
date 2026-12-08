// Date basics (fixed moments: NEos's clock is UTC; the native run is TZ=UTC)
var d = new Date(0);
print(d.getTime(), d.getUTCFullYear(), d.getUTCMonth(), d.getUTCDate(), d.getUTCDay(), d.toISOString());
var e = new Date(Date.UTC(2026, 11, 2, 13, 45, 30, 250));
print(e.getTime(), e.toISOString(), e.getUTCHours(), e.getUTCMinutes(), e.getUTCSeconds(), e.getUTCMilliseconds());
print(Date.parse('2000-02-29T12:00:00Z'), new Date('2024-03-10T00:00:00Z').getUTCDay(), Date.UTC(1970, 0, 1));
var f = new Date(2020, 1, 29); print(f.getFullYear(), f.getMonth(), f.getDate(), f.getTimezoneOffset());
f.setDate(f.getDate() + 1); print(f.getMonth(), f.getDate());
print(new Date(86400000 * 365.25 * 30).toISOString(), JSON.stringify(new Date(1e12)), new Date(NaN).getTime());
print(new Date(1e12).toUTCString(), typeof Date.now(), Date.now() >= 0);
