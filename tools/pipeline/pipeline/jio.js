// jio.js — instanceof in real-shaped use cases

class Shape {
    constructor(kind) {
        this.kind = kind;
    }
    area() { return 0; }
}

class Circle extends Shape {
    constructor(r) {
        super(1);
        this.r = r;
    }
    area() { return this.r * this.r * 3; }
}

class Square extends Shape {
    constructor(side) {
        super(2);
        this.side = side;
    }
    area() { return this.side * this.side; }
}

class Rect extends Square {
    constructor(w, h) {
        super(w);
        this.h = h;
    }
    area() { return this.side * this.h; }
}

function shape_area_circle() {
    let c = new Circle(5);
    return c.area();        // 5*5*3 = 75
}

function is_circle_circle() {
    let c = new Circle(5);
    return c instanceof Circle ? 1 : 0;     // 1
}

function is_shape_circle() {
    let c = new Circle(5);
    return c instanceof Shape ? 100 : 0;    // 100
}

function not_square() {
    let c = new Circle(5);
    return c instanceof Square ? 1 : 0;     // 0
}

function deep_chain() {
    let r = new Rect(4, 5);
    /* Rect → Square → Shape. r instanceof Shape should be 1. */
    let a = r instanceof Rect ? 1 : 0;
    let b = r instanceof Square ? 1 : 0;
    let c = r instanceof Shape ? 1 : 0;
    let d = r instanceof Circle ? 1 : 0;     // unrelated branch
    return a + b + c + d;     // 1+1+1+0 = 3
}

function guard_pattern() {
    let s = new Square(7);
    if (s instanceof Square) {
        return s.area();      // 49
    }
    return -1;
}
