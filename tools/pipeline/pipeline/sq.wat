(module
  (func $sq (export "sq") (param $x i32) (result i32)
    local.get $x
    local.get $x
    i32.mul)
  (func $sumto (export "sumto") (param $n i32) (result i32)
    (local $s i32) (local $i i32)
    i32.const 0
    local.set $s
    i32.const 0
    local.set $i
    (block $brk
      (loop $cont
        local.get $i
        local.get $n
        i32.ge_s
        br_if $brk
        local.get $s
        local.get $i
        i32.add
        local.set $s
        local.get $i
        i32.const 1
        i32.add
        local.set $i
        br $cont))
    local.get $s))
