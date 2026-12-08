;; tests/pipeline/parts_carry.wat: WebAssembly with values on the stack across
;; blocks, loops and ifs, for the translator's parts (tests/pipeline/parts.sh)
(module
  (memory 1)
  (func $under_block (export "under_block") (param $x i32) (result i32)
    i32.const 1000
    block (result i32)
      local.get $x
      local.get $x
      i32.const 10
      i32.gt_s
      br_if 0
      drop
      local.get $x
      i32.const 3
      i32.mul
    end
    i32.add)
  (func $under_loop (export "under_loop") (param $x i32) (result i32)
    (local $i i32)
    i32.const 7
    i32.const 100
    loop (result i32)
      local.get $i
      i32.const 1
      i32.add
      local.tee $i
      local.get $x
      i32.lt_s
      br_if 0
      local.get $i
    end
    i32.add
    i32.add)
  (func $if_res (export "if_res") (param $x i32) (param $y i32) (result i32)
    local.get $y
    local.get $x
    i32.const 0
    i32.lt_s
    if (result i32)
      local.get $x
      i32.const -1
      i32.mul
    else
      local.get $x
      i32.const 2
      i32.shl
    end
    i32.sub)
  (func $float_carry (export "float_carry") (param $x f32) (result f32)
    f32.const 1.5
    block (result f32)
      local.get $x
      local.get $x
      f32.const 0
      f32.lt
      br_if 0
      f32.const 2
      f32.mul
    end
    f32.add)
  (func $i64_carry (export "i64_carry") (param $x i64) (result i64)
    i64.const 0x100000000
    block (result i64)
      local.get $x
      local.get $x
      i64.eqz
      br_if 0
      i64.const 0x7fffffff
      i64.and
    end
    i64.add)
  (func $table_vals (export "table_vals") (param $k i32) (result i32)
    i32.const 50
    block (result i32)
      block (result i32)
        block (result i32)
          i32.const 1
          i32.const 2
          i32.const 3
          local.get $k
          br_table 0 1 2 1
        end
        i32.const 100
        i32.add
      end
      i32.const 1000
      i32.add
    end
    i32.add)
)
