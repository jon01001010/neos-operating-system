class A {
    constructor(x) { this.x = x; }
}
class B extends A {
    constructor(x) { super(x); }
}
function check_b() {
    let b = new B(5);
    return b instanceof B;       // expect 1
}
function check_a() {
    let b = new B(5);
    return b instanceof A;       // expect 1 (B extends A)
}
function check_other() {
    let a = new A(5);
    return a instanceof B;       // expect 0
}
