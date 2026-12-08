function greet_len() {
    let s = "hello";
    return s.length;
}

function ascii_first(s) {
    // `s` is a string param: usage `s[0]` reveals it
    return s[0];
}

function is_hello(s) {
    // `s === "hello"` reveals s is a string
    return s === "hello";
}

function not_hello(s) {
    return s !== "hello";
}

function greet_world_len() {
    let g = "hello, ";
    let w = "world";
    let c = g + w;
    return c.length;
}

function greet_world_first() {
    let g = "hello, ";
    let w = "world";
    let c = g + w;
    return c[0];
}

function greet_world_last() {
    let g = "hello, ";
    let w = "world";
    let c = g + w;
    return c[c.length - 1];
}

