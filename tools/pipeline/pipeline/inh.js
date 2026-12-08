class A {
    constructor(x) {
        this.x = x;
    }
    get_x() { return this.x; }
    describe() { return this.x * 10; }
}

class B extends A {
    constructor(x, y) {
        super(x);
        this.y = y;
    }
    sum() { return this.x + this.y; }
    describe() { return super.describe() + this.y; }
}

function go() {
    let b = new B(3, 4);
    return b.sum() + b.get_x() + b.describe();
}
