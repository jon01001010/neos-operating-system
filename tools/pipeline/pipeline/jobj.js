function make_point() {
    let p = { x: 3, y: 4 };
    return p.x + p.y;
}

function origin_dist_sq(x, y) {
    let p = { x: x, y: y };
    return p.x * p.x + p.y * p.y;
}

function modify_field() {
    let p = { x: 10, y: 20 };
    p.x = 99;
    return p.x + p.y;
}

function compound_field() {
    let p = { count: 5 };
    p.count += 3;
    p.count *= 2;
    return p.count;
}
