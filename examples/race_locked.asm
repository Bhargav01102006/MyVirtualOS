; SAFE: same loop, critical section protected by mutex 0
        SET   R3, 1
        SET   R2, 50
loop:
        LOCK  0
        LOAD  R1, 0
        ADD   R1, R3
        STORE R1, 0
        UNLOCK 0
        SUB   R2, R3
        JNZ   R2, loop
