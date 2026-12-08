function make_pt(x, y) {
    return { x: x, y: y };
}

function dist_sq(p) {
    return p.x * p.x + p.y * p.y;
}

function sum_xy(p) {
    return p.x + p.y;
}

function pipeline(a, b) {
    let p = make_pt(a, b);
    return dist_sq(p) + sum_xy(p);
}
