// jclass.js — exercise classes with multiple methods and interactions

class Point {
    constructor(x, y) {
        this.x = x;
        this.y = y;
    }
    dist_sq() {
        return this.x * this.x + this.y * this.y;
    }
    add_x(dx) {
        this.x = this.x + dx;
        return this.x;
    }
    sum() {
        return this.x + this.y;
    }
}

class Counter {
    constructor() {
        this.count = 0;
    }
    inc() {
        this.count = this.count + 1;
        return this.count;
    }
    add(n) {
        this.count = this.count + n;
        return this.count;
    }
    get() {
        return this.count;
    }
}

function dist_origin(x, y) {
    let p = new Point(x, y);
    return p.dist_sq();
}

function chain_counts() {
    let c = new Counter();
    c.inc();
    c.inc();
    c.add(10);
    return c.get();   // expect 12
}

function move_and_sum() {
    let p = new Point(1, 2);
    p.add_x(5);          // p.x = 6
    return p.sum();      // 6 + 2 = 8
}

function two_points() {
    let p1 = new Point(3, 4);
    let p2 = new Point(5, 12);
    return p1.dist_sq() + p2.dist_sq();   // 25 + 169 = 194
}
