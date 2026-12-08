; factorial(6) — recursive
; Demonstrates: LDI, CALL, RET, PRT, HALT, CMP, JLE, PUSH, POP, SUB, MUL
;
; Calling convention:
;   arg in r0
;   result in r1
;   r2 is scratch (we use it for the constant 1)

main:
    LDI r0, 6
    CALL fact
    PRT r1
    HALT

fact:
    LDI r2, 1
    CMP r0, r2
    JLE ret_one
    PUSH r0
    SUB r0, r2
    CALL fact
    POP r0
    MUL r1, r0
    RET

ret_one:
    LDI r1, 1
    RET
