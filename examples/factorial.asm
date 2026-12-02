; 12! = 479001600 (fits in int32)
        SET   R1, 12        ; n
        SET   R2, 1         ; result
        SET   R3, 1         ; constant 1
loop:
        MUL   R2, R1
        SUB   R1, R3
        JNZ   R1, loop
        PRINT R2
