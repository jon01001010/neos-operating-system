// jstatic.js — static methods + fields, including inheritance

class Vec {
    static DIM = 2;
    static UNIT_X_COMP = 1;
    static UNIT_Y_COMP = 0;

    constructor(x, y) {
        this.x = x;
        this.y = y;
    }

    static zero() {
        return new Vec(0, 0);
    }

    static unit_x() {
        return new Vec(Vec.UNIT_X_COMP, Vec.UNIT_Y_COMP);
    }

    static add_components(a, b) {
        return a + b;
    }

    mag_sq() {
        return this.x * this.x + this.y * this.y;
    }

    sum() {
        return Vec.add_components(this.x, this.y);
    }
}

class IVec extends Vec {
    constructor(x, y) {
        super(x, y);
    }
}

function read_dim() {
    return Vec.DIM;
}

function from_origin() {
    let z = Vec.zero();
    return z.mag_sq();      // 0
}

function unit_check() {
    let u = Vec.unit_x();
    return u.mag_sq();      // 1*1 + 0*0 = 1
}

function call_inside_method() {
    let v = new Vec(7, 5);
    return v.sum();         // 12
}

function inherit_static() {
    return IVec.DIM + IVec.UNIT_X_COMP;    // 2 + 1 = 3
}

function inherit_static_method() {
    /* IVec inherits Vec.add_components */
    return IVec.add_components(10, 20);    // 30
}
