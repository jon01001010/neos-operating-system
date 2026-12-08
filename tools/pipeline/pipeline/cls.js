class Point {
    constructor(x, y) {
        this.x = x;
        this.y = y;
    }
    dist_sq() {
        return this.x * this.x + this.y * this.y;
    }
}

function go() {
    let p = new Point(3, 4);
    return p.dist_sq();
}
