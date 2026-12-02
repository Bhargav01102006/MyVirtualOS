# Custom 32-Bit Virtual Machine & Multitasking Mini-OS Kernel

![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C?style=flat-square&logo=c%2B%2B)
![Architecture](https://img.shields.io/badge/Architecture-32--Bit%20Virtual%20CPU-4CAF50?style=flat-square)
![Dependencies](https://img.shields.io/badge/Dependencies-Zero%20(STL%20Only)-orange?style=flat-square)
![License](https://img.shields.io/badge/License-MIT-blue?style=flat-square)

A lightweight **32-bit Virtual Machine (VM) and Multi-Tasking OS Kernel** written from scratch in modern C++17 with zero external dependencies. It emulates a complete four-layer computing stack—from a byte-addressable 1 MB physical RAM array and a 22-opcode virtual CPU to a coalescing heap allocator, a two-pass table-driven assembler, and a preemptive Round-Robin kernel supporting shared-memory IPC, FIFO mutexes, and deadlock recovery.

---

## System Architecture

```text
+-------------------------------------------------------------------------+
| LAYER 4: OS KERNEL & SCHEDULER                                          |
|  - Process Control Blocks (PCB) & Isolated 128B Thread Stacks           |
|  - Preemptive Round-Robin Time-Slicing + Cooperative YIELD              |
|  - Shared Memory IPC (16 x 32-bit Words) & 8 FIFO Mutexes               |
|  - Circular-Wait Deadlock Detection & Victim-Termination Recovery       |
+-------------------------------------------------------------------------+
                                    |
+-------------------------------------------------------------------------+
| LAYER 3: TWO-PASS TABLE-DRIVEN ASSEMBLER                                |
|  - Case-insensitive ISA Lookup & Operand Validation                     |
|  - Label Resolution -> Signed 8-bit PC-Relative Offsets (-128..+127)    |
|  - Fixed 3-Byte Machine Code Emission: [Opcode] [Reg] [Imm/Reg/Offset]  |
+-------------------------------------------------------------------------+
                                    |
+-------------------------------------------------------------------------+
| LAYER 2: DYNAMIC MEMORY MANAGER (MMU)                                   |
|  - Explicit Free-List Allocator (5-Byte Metadata Header: 4B Size + 1B)  |
|  - Block Splitting (Internal Fragmentation Prevention)                  |
|  - Adjacent Block Coalescing & Double-Free Protection                   |
+-------------------------------------------------------------------------+
                                    |
+-------------------------------------------------------------------------+
| LAYER 1: VIRTUAL HARDWARE (32-BIT CPU & 1 MB RAM)                       |
|  - Registers: PC, SP, R1, R2, R3 (int32_t) | Flags: ZF, NF              |
|  - 2's Complement Wrapping ALU & Big-Endian 32-Bit Serialization        |
|  - Hardware Bounds Faulting (Code Segfault, Stack Overflow/Underflow)   |
+-------------------------------------------------------------------------+
