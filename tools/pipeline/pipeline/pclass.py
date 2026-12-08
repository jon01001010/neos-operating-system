class Point:
    def __init__(self, x: int, y: int):
        self.x = x
        self.y = y
    def dist_sq(self) -> int:
        return self.x * self.x + self.y * self.y
    def add_x(self, dx: int) -> int:
        self.x = self.x + dx
        return self.x

class Counter:
    def __init__(self):
        self.count = 0
    def inc(self) -> int:
        self.count = self.count + 1
        return self.count
    def add(self, n: int) -> int:
        self.count = self.count + n
        return self.count
    def get(self) -> int:
        return self.count

def dist_origin(x: int, y: int) -> int:
    p = Point(x, y)
    return p.dist_sq()

def chain_counts() -> int:
    c = Counter()
    c.inc()
    c.inc()
    c.add(10)
    return c.get()

def move_and_sum() -> int:
    p = Point(1, 2)
    p.add_x(5)
    return p.x + p.y

def two_points() -> int:
    p1 = Point(3, 4)
    p2 = Point(5, 12)
    return p1.dist_sq() + p2.dist_sq()
