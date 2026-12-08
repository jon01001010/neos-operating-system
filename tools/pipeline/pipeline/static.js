class Counter {
    static MAX = 100;
    static origin() {
        return 0;
    }
    static add(a, b) {
        return a + b;
    }
    constructor() {
        this.count = 0;
    }
    inc() {
        this.count = this.count + 1;
        return this.count;
    }
}

function go() {
    let limit = Counter.MAX;
    let zero = Counter.origin();
    let sum = Counter.add(7, 5);
    let c = new Counter();
    c.inc();
    c.inc();
    return limit + zero + sum + c.inc();
    /* 100 + 0 + 12 + 3 = 115 */
}
