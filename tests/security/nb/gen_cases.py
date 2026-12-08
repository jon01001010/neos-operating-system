#!/usr/bin/env python3
"""Write the hand-made NB test programs into cases/ (run from anywhere)."""
import os
D = os.path.join(os.path.dirname(os.path.abspath(__file__)), "cases")
os.makedirs(D, exist_ok=True)

def w(name, body):
    with open(os.path.join(D, name), "w") as f:
        f.write(body)

def nest(n, opener="block"):
    lines = ["func deep -> i32"]
    for _ in range(n):
        if opener == "if":
            lines.append("  push 1")
        lines.append("  " + opener)
    lines += ["  end"] * n
    lines += ["  push 1", "end", ""]
    return "\n".join(lines)

# 1. more nested blocks than the interpreter's bframe bs[32]
w("nest33.nb", nest(33))
w("nest40.nb", nest(40))
w("nest40_if.nb", nest(40, "if"))
w("nest70.nb", nest(70, "loop"))

# 2. negative branch / jump labels
w("branch_neg1.nb", """func f -> i32
  block
    push 1
    branch -1
  end
  push 5
end
""")
w("jump_neg.nb", """func f -> i32
  block
    jump -1000
  end
  push 5
end
""")
w("branch_big.nb", """func f -> i32
  block
    push 1
    branch 7
  end
  push 5
end
""")

# 3. addresses near the ends of memory and 2^32, offsets folded
mem = []
for a in [0xfffc, 0xfffd, 0xffff, 0x10000, 0xfffffffc, 0xffffffff, 0x7fffffff, -1, -4]:
    for op in ["load", "load8", "load16", "fload"]:
        mem.append((a, op, 0))
    for off in [1, 4, 0xfffc, 0x7fffffff, -4]:
        mem.append((a, "load", off))
body = []
for i, (a, op, off) in enumerate(mem):
    body.append(f"func m{i} -> i32\n  push {a}\n  {op}" + (f" {off}" if off else "") +
                ("\n  f2i" if op == "fload" else "") + "\nend\n")
    body.append(f"func s{i}\n  push {a}\n  push 77\n  " +
                op.replace("load", "store") + (f" {off}" if off else "") + "\nend\n")
w("bounds.nb", "".join(body))

# 4. grow then use old and new addresses; grow inside a loop
w("grow.nb", """// memory: 1
func g1 -> i32
  push 1
  mem_grow
  drop
  push 131068
  load
end
func g2 -> i32
  push 70000
  push 9
  store
  push 1
  mem_grow
end
func g3 -> i32
  push 1
  call hostgrow
  drop
  push 131068
  load
end
func g4 -> i32
  push 2000
  mem_grow
end
func g5 -> i32
  push -1
  mem_grow
end
func g6 -> i32
  local i
  loop
    push 1
    mem_grow
    push -1
    ne
    branch 0
  end
  mem_size
end
""")

# 5. deep recursion, operand stack overflow
w("recurse.nb", """func r -> i32
  call r
end
func r2 -> i32
  push 1 push 2 push 3 push 4 push 5 push 6 push 7 push 8
  call r2
end
""")
w("stack_fill.nb", "func fill -> i32\n" + "  push 1\n" * 300 + "end\n")

# 6. float <-> int
w("conv.nb", """func c1 -> i32
  pushf 3e9
  f2i
end
func c2 -> i32
  pushf -3e9
  f2i
end
func c3 -> i32
  push 0x7fc00000
  bitsf
  f2i
end
func c4 -> i32
  pushf 2147483520.0
  f2i
end
func c5 -> i32
  push -2147483648
  push -1
  div
end
func c6 -> i32
  push -2147483648
  push -1
  mod
end
""")

# 7. budget
w("budget_loop.nb", """func spin -> i32
  loop
    push 1
    branch 0
  end
  push 0
end
""")
w("budget_self.nb", """// budget: 2147483647
func spin -> i32
  loop
    push 1
    branch 0
  end
  push 0
end
""")
print("cases written to", D)
