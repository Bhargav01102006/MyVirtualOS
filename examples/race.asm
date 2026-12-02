; UNSAFE: shared[0]++ x50 -- run two copies and watch updates get lost
        SET   R3, 1
        SET   R2, 50
loop:
        LOAD  R1, 0
        ADD   R1, R3
        STORE R1, 0
        SUB   R2, R3
        JNZ   R2, loop
