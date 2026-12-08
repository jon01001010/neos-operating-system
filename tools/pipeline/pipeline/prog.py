def sq(x: int) -> int:
    return x * x

def fact(n: int) -> int:
    if n <= 1:
        return 1
    return n * fact(n - 1)

def sum_range(lo: int, hi: int) -> int:
    s = 0
    for i in range(lo, hi + 1):
        s += i
    return s

def hypot2(a: float, b: float) -> float:
    return a * a + b * b

def classify(x: int) -> int:
    if x < 0:
        return -1
    elif x == 0:
        return 0
    else:
        return 1

def gcd(a: int, b: int) -> int:
    while b != 0:
        t = a % b
        a = b
        b = t
    return a
