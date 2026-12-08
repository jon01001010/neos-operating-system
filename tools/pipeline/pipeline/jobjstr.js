function make_user_len() {
    let u = { name: "alice", age: 30 };
    return u.name.length;
}

function user_age() {
    let u = { name: "bob", age: 42 };
    return u.age;
}

function user_first_char() {
    let u = { name: "carol", age: 25 };
    return u.name[0];
}

function compare_names() {
    let a = { name: "dave" };
    let b = { name: "dave" };
    return a.name === b.name;
}
