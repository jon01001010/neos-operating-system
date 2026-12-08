def make_squares(n: int) -> int:
    sq = []
    for i in range(n):
        sq.append(i * i)
    total = 0
    for x in sq:
        total = total + x
    return total

def first_n_sum(n: int) -> int:
    lst = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10]
    s = 0
    for i in range(n):
        s = s + lst[i]
    return s

def list_len_check() -> int:
    lst = [10, 20, 30, 40]
    return len(lst)

def append_growth() -> int:
    a = [1]
    a.append(2)
    a.append(3)
    a.append(4)
    return a[0] + a[1] + a[2] + a[3]
