function fromchar_a() {
    let s = String.fromCharCode(65);
    return s.length;     // expect 1
}

function fromchar_a_byte() {
    let s = String.fromCharCode(65);
    return s[0];          // expect 65 ('A')
}

function parse_42() {
    return Number.parseInt("42");
}

function parse_negative() {
    return Number.parseInt("-7");
}

function tostring_len() {
    let s = (123).toString();
    return s.length;     // expect 3
}

function tostring_byte() {
    let s = (123).toString();
    return s[0];          // expect 49 ('1')
}

function slice_len() {
    let s = "hello world";
    let t = s.slice(6, 11);
    return t.length;     // expect 5 ("world")
}

function slice_byte() {
    let s = "hello world";
    let t = s.slice(6, 11);
    return t[0];          // expect 119 ('w')
}

function roundtrip() {
    let n = Number.parseInt("256");
    let s = n.toString();
    return s.length;     // expect 3
}
