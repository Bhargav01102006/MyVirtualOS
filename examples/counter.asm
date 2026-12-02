; Counter 100 -> 110
        SET   R1, 100
        SET   R2, 1
        SET   R3, 10
again:
        PRINT R1
        ADD   R1, R2
        SUB   R3, R2
        JNZ   R3, again
        PRINT R1
