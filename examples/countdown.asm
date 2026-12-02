; Countdown 10 -> 0
        SET   R1, 10
        SET   R2, 1
loop:
        PRINT R1
        SUB   R1, R2
        JNZ   R1, loop      ; numeric form: JNZ R1, -9
        PRINT R1
