// Custom 32-bit Virtual Machine + Multitasking Mini-OS Kernel
//
// Build : g++ -std=c++17 -Wall -Wextra -O2 -o vm_os vm_os.cpp
// Usage : ./vm_os [options] [prog1.asm prog2.asm ...]
//           -q N              time quantum (instructions per slice, default 3)
//           --quiet           hide per-slice scheduler trace
//           --demo NAME       multitask | math | race | deadlock | all   (default: all, when no .asm files given)
//
//   ./vm_os examples/countdown.asm examples/counter.asm     -> har file ek thread banti hai
#include <iostream>
#include <fstream>
#include <vector>
#include <cstdint>
#include <climits>
#include <string>
#include <sstream>
#include <deque>
#include <map>
#include <algorithm>
#include <stdexcept>
using namespace std;

const size_t   RAM_SIZE      = 1024 * 1024;  // 1 MB of RAM
const uint32_t STACK_SIZE    = 128;          // har thread ka apna isolated stack
const uint32_t SHARED_WORDS  = 16;           // shared memory: 16 x 32-bit words (LOAD/STORE se access)
const int      NUM_MUTEXES   = 8;            // LOCK 0 .. LOCK 7

bool g_trace = true;                          // scheduler / kernel messages dikhao?

// ============================================================
// LAYER 1: HARDWARE
// ============================================================
struct CPUContext {
    uint32_t PC = 0;         // Program Counter
    uint32_t SP = RAM_SIZE;  // Stack Pointer
    int32_t R1 = 0, R2 = 0, R3 = 0;
    bool ZF = false;         // Zero flag     (CMP: a == b)
    bool NF = false;         // Negative flag (CMP: a <  b)
};

enum Opcode : uint8_t {
    OP_HALT  = 0x00,
    OP_SET   = 0x01,  OP_ADD  = 0x02,  OP_SUB   = 0x03,
    OP_PRINT = 0x04,  OP_PUSH = 0x05,  OP_POP   = 0x06,
    OP_JMP   = 0x07,  OP_JZ   = 0x08,  OP_JNZ   = 0x09,
    OP_YIELD = 0x0A,
    OP_MUL   = 0x0B,  OP_DIV  = 0x0C,  OP_CMP   = 0x0D,
    OP_JE    = 0x0E,  OP_JNE  = 0x0F,  OP_JL    = 0x10,  OP_JG = 0x11,
    OP_LOAD  = 0x12,  OP_STORE = 0x13,
    OP_LOCK  = 0x14,  OP_UNLOCK = 0x15
};

enum RegisterID : uint8_t { REG_R1 = 1, REG_R2 = 2, REG_R3 = 3 };

int32_t* reg_ptr(CPUContext& cpu, uint8_t id) {
    if (id == REG_R1) return &cpu.R1;
    if (id == REG_R2) return &cpu.R2;
    if (id == REG_R3) return &cpu.R3;
    return nullptr;
}

// Wrapping (2's complement) arithmetic: signed overflow C++ mein UB hota hai, hardware mein wrap hota hai
static int32_t wrap_add(int32_t a, int32_t b) { return int32_t(uint32_t(a) + uint32_t(b)); }
static int32_t wrap_sub(int32_t a, int32_t b) { return int32_t(uint32_t(a) - uint32_t(b)); }
static int32_t wrap_mul(int32_t a, int32_t b) { return int32_t(uint32_t(a) * uint32_t(b)); }

// ============================================================
// LAYER 2: MEMORY MANAGER (5-byte header: 4 size + 1 flag, 1=Free 0=Used)
// ============================================================
uint32_t read32(const vector<uint8_t>& ram, size_t a) {
    return (uint32_t(ram[a]) << 24) | (uint32_t(ram[a + 1]) << 16) |
           (uint32_t(ram[a + 2]) << 8) | uint32_t(ram[a + 3]);
}
void write32(vector<uint8_t>& ram, size_t a, uint32_t v) {
    ram[a]     = (v >> 24) & 0xFF;
    ram[a + 1] = (v >> 16) & 0xFF;
    ram[a + 2] = (v >> 8) & 0xFF;
    ram[a + 3] = v & 0xFF;
}

void initialize_memory(vector<uint8_t>& ram) {
    write32(ram, 0, uint32_t(RAM_SIZE - 5));
    ram[4] = 1;
}

size_t virtual_malloc(vector<uint8_t>& ram, size_t request_size) {
    size_t current_index = 0;
    while (current_index + 5 <= RAM_SIZE) {
        uint32_t block_size = read32(ram, current_index);
        uint8_t Is_free = ram[current_index + 4];

        if (Is_free == 1 && block_size >= request_size) {
            if (block_size >= request_size + 6) {            // split
                uint32_t remaining_size = block_size - uint32_t(request_size) - 5;
                write32(ram, current_index, uint32_t(request_size));
                ram[current_index + 4] = 0;
                size_t next_block_index = current_index + 5 + request_size;
                write32(ram, next_block_index, remaining_size);
                ram[next_block_index + 4] = 1;
            } else {
                ram[current_index + 4] = 0;
            }
            return current_index + 5;
        }
        current_index += block_size + 5;
    }
    return 0;   // 0 = failed (valid payload address kabhi 0 nahi hota)
}

void coalesce_free_blocks(vector<uint8_t>& ram) {
    size_t cur = 0;
    while (cur + 5 <= RAM_SIZE) {
        uint32_t sz = read32(ram, cur);
        size_t next = cur + 5 + sz;
        if (ram[cur + 4] == 1 && next + 5 <= RAM_SIZE && ram[next + 4] == 1) {
            write32(ram, cur, sz + 5 + read32(ram, next));
            continue;
        }
        cur = next;
    }
}

void virtual_free(vector<uint8_t>& ram, size_t payload_address) {
    if (payload_address < 5 || payload_address >= RAM_SIZE) { cout << "Invalid address" << endl; return; }
    size_t status_index = payload_address - 1;
    if (ram[status_index] == 1) { cout << "Double free detected!" << endl; return; }
    ram[status_index] = 1;
    coalesce_free_blocks(ram);
}

void dump_heap(const vector<uint8_t>& ram, const string& title) {
    cout << "  [HEAP] " << title << ": ";
    size_t cur = 0;
    while (cur + 5 <= RAM_SIZE) {
        uint32_t sz = read32(ram, cur);
        cout << "[" << (ram[cur + 4] ? "FREE " : "USED ") << sz << "] ";
        cur += 5 + sz;
    }
    cout << endl;
}

// ============================================================
// LAYER 3: ASSEMBLER (table-driven)
// Instruction = [Opcode][Register][Value / Register / Offset]
// ============================================================
enum Fmt { F_NONE, F_REG, F_REG_IMM, F_REG_REG, F_OFF, F_REG_OFF, F_IMM };
struct InstrDef { Opcode op; Fmt fmt; };

static const map<string, InstrDef> ISA = {
    {"HALT",  {OP_HALT,  F_NONE}},    {"YIELD", {OP_YIELD, F_NONE}},
    {"SET",   {OP_SET,   F_REG_IMM}},
    {"ADD",   {OP_ADD,   F_REG_REG}}, {"SUB",   {OP_SUB,   F_REG_REG}},
    {"MUL",   {OP_MUL,   F_REG_REG}}, {"DIV",   {OP_DIV,   F_REG_REG}},
    {"CMP",   {OP_CMP,   F_REG_REG}},
    {"PRINT", {OP_PRINT, F_REG}},     {"PUSH",  {OP_PUSH,  F_REG}},    {"POP", {OP_POP, F_REG}},
    {"JMP",   {OP_JMP,   F_OFF}},
    {"JE",    {OP_JE,    F_OFF}},     {"JNE",   {OP_JNE,   F_OFF}},
    {"JL",    {OP_JL,    F_OFF}},     {"JG",    {OP_JG,    F_OFF}},
    {"JZ",    {OP_JZ,    F_REG_OFF}}, {"JNZ",   {OP_JNZ,   F_REG_OFF}},
    {"LOAD",  {OP_LOAD,  F_REG_IMM}}, {"STORE", {OP_STORE, F_REG_IMM}},   // LOAD Rx, word_index
    {"LOCK",  {OP_LOCK,  F_IMM}},     {"UNLOCK",{OP_UNLOCK,F_IMM}}        // LOCK mutex_id
};

static string trim(const string& s) {
    size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == string::npos ? "" : s.substr(a, b - a + 1);
}
static string upper(string s) { for (char& c : s) c = char(toupper((unsigned char)c)); return s; }

uint8_t parse_reg_id(const string& s) {
    string u = upper(s);
    if (u == "R1") return REG_R1;
    if (u == "R2") return REG_R2;
    if (u == "R3") return REG_R3;
    return 0;
}

struct Tokens { string mnemonic; vector<string> ops; };

static Tokens tokenize(const string& line) {
    Tokens t;
    string l = trim(line);
    size_t sp = l.find_first_of(" \t");
    t.mnemonic = upper(l.substr(0, sp));
    if (sp != string::npos) {
        stringstream ss(l.substr(sp));
        string o;
        while (getline(ss, o, ',')) t.ops.push_back(trim(o));
    }
    return t;
}

static size_t operand_count(Fmt f) {
    switch (f) {
        case F_NONE: return 0;
        case F_REG: case F_OFF: case F_IMM: return 1;
        default: return 2;
    }
}

static vector<uint8_t> encode(const Tokens& t, const string& line) {
    auto it = ISA.find(t.mnemonic);
    if (it == ISA.end()) throw runtime_error("unknown instruction: " + line);
    const InstrDef& d = it->second;
    if (t.ops.size() != operand_count(d.fmt)) throw runtime_error("wrong operand count: " + line);

    auto reg = [&](const string& s) {
        uint8_t id = parse_reg_id(s);
        if (!id) throw runtime_error("bad register '" + s + "' in: " + line);
        return id;
    };
    auto num = [&](const string& s, int lo, int hi) {
        int v;
        try { v = stoi(s); } catch (...) { throw runtime_error("bad number '" + s + "' in: " + line); }
        if (v < lo || v > hi) throw runtime_error("value out of range [" + to_string(lo) + ".." + to_string(hi) + "] in: " + line);
        return v;
    };

    vector<uint8_t> b(3, 0);
    b[0] = d.op;
    switch (d.fmt) {
        case F_NONE:    break;
        case F_REG:     b[1] = reg(t.ops[0]); break;
        case F_REG_IMM: b[1] = reg(t.ops[0]); b[2] = uint8_t(num(t.ops[1], 0, 255)); break;
        case F_REG_REG: b[1] = reg(t.ops[0]); b[2] = reg(t.ops[1]); break;
        case F_OFF:     b[2] = uint8_t(int8_t(num(t.ops[0], -128, 127))); break;
        case F_REG_OFF: b[1] = reg(t.ops[0]); b[2] = uint8_t(int8_t(num(t.ops[1], -128, 127))); break;
        case F_IMM:     b[2] = uint8_t(num(t.ops[0], 0, 255)); break;
    }
    return b;
}

// Ek line -> 3 bytes (numeric offsets). Labels ke liye assemble_program() use karo.
vector<uint8_t> parse_instruction(const string& line) {
    Tokens t = tokenize(line);
    if (t.mnemonic.empty()) return vector<uint8_t>(3, 0);
    return encode(t, line);
}

// Labels: "loop:" likho aur "JNZ R1, loop" likho. Offset = target - (jump_addr + 3)
// (PC fetch ke baad wale PC se relative). Comments: ';'
vector<uint8_t> assemble_program(const vector<string>& program) {
    map<string, int> labels;
    vector<string> instrs;
    for (string line : program) {
        size_t c = line.find(';');
        if (c != string::npos) line = line.substr(0, c);
        line = trim(line);
        if (line.empty()) continue;
        if (line.back() == ':') labels[trim(line.substr(0, line.size() - 1))] = int(instrs.size()) * 3;
        else instrs.push_back(line);
    }

    vector<uint8_t> code;
    for (size_t i = 0; i < instrs.size(); i++) {
        Tokens t = tokenize(instrs[i]);
        auto it = ISA.find(t.mnemonic);
        if (it != ISA.end() && (it->second.fmt == F_OFF || it->second.fmt == F_REG_OFF) && !t.ops.empty()) {
            string& last = t.ops.back();
            if (labels.count(last)) last = to_string(labels[last] - int(i * 3 + 3));
        }
        vector<uint8_t> b = encode(t, instrs[i]);
        code.insert(code.end(), b.begin(), b.end());
    }
    return code;
}

// ============================================================
// LAYER 4: OS KERNEL
// ============================================================
enum class State { READY, RUNNING, BLOCKED, HALTED };

struct PCB {                      // Process Control Block = thread ka ID card + save file
    int pid;
    State state;
    CPUContext ctx;               // saved PC, SP, R1-R3, flags
    uint32_t code_addr, code_size;
    uint32_t stack_addr, stack_size;
};

struct Mutex {
    int owner = 0;                // 0 = free, warna owner ka pid
    deque<PCB*> waiters;          // is lock par ruke hue threads (FIFO)
};

// ---- Kernel globals ----
vector<uint8_t> RAM(RAM_SIZE, 0);
CPUContext cpu;                   // asli (single) CPU
vector<PCB*> all_threads;
deque<PCB*> ready_queue;
Mutex mutexes[NUM_MUTEXES];
int next_pid = 1;
size_t shared_addr = 0;           // shared memory segment ka payload address
long g_switches = 0, g_blocks = 0;

// Lock chhodo. Agar koi wait kar raha hai toh ownership seedha usko de do (hand-off) aur READY bana do.
void mutex_release(int id) {
    Mutex& m = mutexes[id];
    if (m.waiters.empty()) { m.owner = 0; return; }
    PCB* next = m.waiters.front();
    m.waiters.pop_front();
    m.owner = next->pid;
    next->state = State::READY;
    ready_queue.push_back(next);
    if (g_trace) cout << "  [KERNEL] mutex " << id << " hand-off -> T" << next->pid << endl;
}

// max_instructions = time quantum (-1 = bina limit ke)
enum ExecStatus { EXEC_QUANTUM_DONE, EXEC_YIELD, EXEC_HALT, EXEC_BLOCKED, EXEC_FAULT };

ExecStatus execute_program(vector<uint8_t>& ram, CPUContext& cpu, PCB& pcb, int max_instructions) {
    const uint32_t code_end  = pcb.code_addr + pcb.code_size;
    const uint32_t stack_top = pcb.stack_addr + pcb.stack_size;
    int executed = 0;

    auto fault = [&](const string& msg) -> ExecStatus {
        cout << "  [T" << pcb.pid << "] FAULT: " << msg << endl;
        return EXEC_FAULT;
    };

    while (max_instructions < 0 || executed < max_instructions) {
        if (cpu.PC < pcb.code_addr || cpu.PC + 3 > code_end) return fault("PC code segment se bahar");

        uint8_t b0 = ram[cpu.PC], b1 = ram[cpu.PC + 1], b2 = ram[cpu.PC + 2];
        cpu.PC += 3;
        executed++;

        int32_t* r1 = reg_ptr(cpu, b1);

        switch (b0) {
            case OP_HALT:  return EXEC_HALT;
            case OP_YIELD: return EXEC_YIELD;

            case OP_SET:
                if (!r1) return fault("invalid register");
                *r1 = b2;
                break;

            case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: {
                int32_t* src = reg_ptr(cpu, b2);
                if (!r1 || !src) return fault("invalid register");
                if (b0 == OP_ADD)      *r1 = wrap_add(*r1, *src);
                else if (b0 == OP_SUB) *r1 = wrap_sub(*r1, *src);
                else if (b0 == OP_MUL) *r1 = wrap_mul(*r1, *src);
                else {
                    if (*src == 0) return fault("division by zero");
                    *r1 = (*src == -1) ? wrap_sub(0, *r1) : *r1 / *src;   // INT_MIN / -1 overflow se bacho
                }
                break;
            }

            case OP_CMP: {                                      // flags set karta hai, registers nahi badalta
                int32_t* src = reg_ptr(cpu, b2);
                if (!r1 || !src) return fault("invalid register");
                cpu.ZF = (*r1 == *src);
                cpu.NF = (*r1 <  *src);
                break;
            }

            case OP_PRINT:
                if (!r1) return fault("invalid register");
                cout << "  [T" << pcb.pid << "] R" << int(b1) << " = " << *r1 << endl;
                break;

            case OP_PUSH:
                if (!r1) return fault("invalid register");
                if (cpu.SP < pcb.stack_addr + 4) return fault("stack overflow");
                cpu.SP -= 4;
                ram[cpu.SP]     = (*r1 >> 24) & 0xFF;
                ram[cpu.SP + 1] = (*r1 >> 16) & 0xFF;
                ram[cpu.SP + 2] = (*r1 >> 8) & 0xFF;
                ram[cpu.SP + 3] = *r1 & 0xFF;
                break;

            case OP_POP:
                if (!r1) return fault("invalid register");
                if (cpu.SP + 4 > stack_top) return fault("stack underflow");
                *r1 = static_cast<int32_t>((uint32_t(ram[cpu.SP]) << 24) | (uint32_t(ram[cpu.SP + 1]) << 16) |
                                           (uint32_t(ram[cpu.SP + 2]) << 8) | uint32_t(ram[cpu.SP + 3]));
                cpu.SP += 4;
                break;

            case OP_JMP: cpu.PC += static_cast<int8_t>(b2); break;
            case OP_JE:  if (cpu.ZF)              cpu.PC += static_cast<int8_t>(b2); break;
            case OP_JNE: if (!cpu.ZF)             cpu.PC += static_cast<int8_t>(b2); break;
            case OP_JL:  if (cpu.NF)              cpu.PC += static_cast<int8_t>(b2); break;
            case OP_JG:  if (!cpu.ZF && !cpu.NF)  cpu.PC += static_cast<int8_t>(b2); break;
            case OP_JZ:
                if (!r1) return fault("invalid register");
                if (*r1 == 0) cpu.PC += static_cast<int8_t>(b2);
                break;
            case OP_JNZ:
                if (!r1) return fault("invalid register");
                if (*r1 != 0) cpu.PC += static_cast<int8_t>(b2);
                break;

            case OP_LOAD:                                       // Rx = shared[b2]
                if (!r1) return fault("invalid register");
                if (b2 >= SHARED_WORDS) return fault("shared memory index out of range");
                *r1 = static_cast<int32_t>(read32(ram, shared_addr + size_t(b2) * 4));
                break;
            case OP_STORE:                                      // shared[b2] = Rx
                if (!r1) return fault("invalid register");
                if (b2 >= SHARED_WORDS) return fault("shared memory index out of range");
                write32(ram, shared_addr + size_t(b2) * 4, uint32_t(*r1));
                break;

            case OP_LOCK: {
                if (b2 >= NUM_MUTEXES) return fault("invalid mutex id");
                Mutex& m = mutexes[b2];
                if (m.owner == 0) { m.owner = pcb.pid; break; }
                if (m.owner == pcb.pid) return fault("relock of own mutex (self-deadlock)");
                m.waiters.push_back(&pcb);                      // PC already LOCK ke aage hai: hand-off ke baad seedha aage badhega
                g_blocks++;
                if (g_trace) cout << "  [T" << pcb.pid << "] BLOCKED on mutex " << int(b2) << " (owner T" << m.owner << ")" << endl;
                return EXEC_BLOCKED;
            }
            case OP_UNLOCK:
                if (b2 >= NUM_MUTEXES) return fault("invalid mutex id");
                if (mutexes[b2].owner != pcb.pid) return fault("UNLOCK of a mutex not owned");
                mutex_release(b2);
                break;

            default:
                return fault("illegal opcode");
        }
    }
    return EXEC_QUANTUM_DONE;
}

// ---- Kernel API ----
// Saare PCB heap se free karo (ASan / Valgrind leak-free rakhne ke liye)
void free_all_threads() {
    for (PCB* p : all_threads) delete p;
    all_threads.clear();
    ready_queue.clear();
}

void kernel_reset() {
    free_all_threads();
    for (auto& m : mutexes) { m.owner = 0; m.waiters.clear(); }
    next_pid = 1; g_switches = 0; g_blocks = 0;
    fill(RAM.begin(), RAM.end(), 0);
    initialize_memory(RAM);
    shared_addr = virtual_malloc(RAM, SHARED_WORDS * 4);       // shared segment (zero-initialised)
}

PCB* create_thread(const vector<string>& program) {
    vector<uint8_t> code = assemble_program(program);
    code.push_back(OP_HALT); code.push_back(0); code.push_back(0);   // safety HALT

    size_t code_addr = virtual_malloc(RAM, code.size());
    size_t stack_addr = virtual_malloc(RAM, STACK_SIZE);
    if (code_addr == 0 || stack_addr == 0) {
        if (code_addr)  virtual_free(RAM, code_addr);
        if (stack_addr) virtual_free(RAM, stack_addr);
        cout << "[KERNEL] create_thread FAILED: out of memory" << endl;
        return nullptr;
    }
    for (size_t i = 0; i < code.size(); i++) RAM[code_addr + i] = code[i];

    PCB* p = new PCB();
    p->pid = next_pid++;
    p->state = State::READY;
    p->code_addr = uint32_t(code_addr);   p->code_size = uint32_t(code.size());
    p->stack_addr = uint32_t(stack_addr); p->stack_size = STACK_SIZE;
    p->ctx.PC = uint32_t(code_addr);
    p->ctx.SP = uint32_t(stack_addr) + STACK_SIZE;

    all_threads.push_back(p);
    ready_queue.push_back(p);
    if (g_trace) cout << "[KERNEL] created T" << p->pid << "  code@" << code_addr << " (" << code.size()
                      << "B)  stack@" << stack_addr << " (" << STACK_SIZE << "B)" << endl;
    return p;
}

void terminate_thread(PCB* p) {
    for (int i = 0; i < NUM_MUTEXES; i++) {                    // wait-lists se hatao, owned locks force-release karo
        auto& w = mutexes[i].waiters;
        w.erase(remove(w.begin(), w.end(), p), w.end());
    }
    for (int i = 0; i < NUM_MUTEXES; i++) {
        if (mutexes[i].owner == p->pid) {
            cout << "  [KERNEL] T" << p->pid << " exited holding mutex " << i << " -> force released" << endl;
            mutex_release(i);
        }
    }
    virtual_free(RAM, p->code_addr);
    virtual_free(RAM, p->stack_addr);
    p->state = State::HALTED;
    if (g_trace) cout << "[KERNEL] T" << p->pid << " finished -> code + stack freed" << endl;
}

void scheduler_run(int quantum) {
    if (g_trace) cout << endl << "===== SCHEDULER START (quantum = " << quantum << ") =====" << endl;
    while (true) {
        while (!ready_queue.empty()) {
            PCB* p = ready_queue.front();
            ready_queue.pop_front();

            p->state = State::RUNNING;
            cpu = p->ctx;                                       // context RESTORE
            if (g_trace) cout << "--- CPU -> T" << p->pid << " ---" << endl;
            g_switches++;
            ExecStatus st = execute_program(RAM, cpu, *p, quantum);
            p->ctx = cpu;                                       // context SAVE (flags bhi save hote hain)

            if (st == EXEC_HALT || st == EXEC_FAULT) terminate_thread(p);
            else if (st == EXEC_BLOCKED) p->state = State::BLOCKED;   // queue mein wapas nahi: unlock par hi jagega
            else { p->state = State::READY; ready_queue.push_back(p); }
        }

        // Ready queue khali: ya sab done, ya deadlock
        PCB* victim = nullptr;
        for (PCB* t : all_threads) if (t->state == State::BLOCKED) { victim = t; break; }
        if (!victim) break;

        cout << "  [KERNEL] DEADLOCK detected: no runnable thread, blocked: ";
        for (PCB* t : all_threads) if (t->state == State::BLOCKED) cout << "T" << t->pid << " ";
        cout << "\n  [KERNEL] recovery: killing victim T" << victim->pid << endl;
        terminate_thread(victim);                               // uske locks release -> doosra thread chal sakta hai
    }
    if (g_trace) cout << "===== ALL THREADS DONE =====" << endl;
}

void print_shared(int upto = 2) {
    cout << "  shared memory:";
    for (int i = 0; i < upto; i++) cout << " [" << i << "]=" << int32_t(read32(RAM, shared_addr + size_t(i) * 4));
    cout << endl;
}

// ============================================================
// DEMOS
// ============================================================
void demo_multitask(int q) {
    cout << "\n######## DEMO: multitasking (countdown + counter + stack) ########\n";
    kernel_reset();
    create_thread({"SET R1, 10", "SET R2, 1", "loop:", "PRINT R1", "SUB R1, R2", "JNZ R1, loop", "PRINT R1"});
    create_thread({"SET R1, 100", "SET R2, 1", "SET R3, 10", "again:", "PRINT R1", "ADD R1, R2",
                   "SUB R3, R2", "JNZ R3, again", "PRINT R1"});
    create_thread({"SET R1, 1", "PUSH R1", "SET R1, 2", "PUSH R1", "SET R1, 3", "PUSH R1", "YIELD",
                   "POP R2", "PRINT R2", "POP R2", "PRINT R2", "POP R2", "PRINT R2"});
    scheduler_run(q);
    dump_heap(RAM, "after all threads freed");
}

void demo_math(int q) {
    cout << "\n######## DEMO: MUL / DIV / CMP (12! + divmod + CMP loop) ########\n";
    kernel_reset();
    cout << "T1 = 12!  |  T2 = 100 / 7 and 100 % 7  |  T3 = count 1..5 with CMP+JL\n";
    create_thread({"SET R1, 12", "SET R2, 1", "SET R3, 1", "loop:", "MUL R2, R1", "SUB R1, R3",
                   "JNZ R1, loop", "PRINT R2"});
    create_thread({"SET R1, 100", "SET R2, 7", "PUSH R1", "POP R3",           // PUSH+POP = register copy
                   "DIV R3, R2", "PRINT R3", "MUL R3, R2", "SUB R1, R3", "PRINT R1"});
    create_thread({"SET R1, 1", "SET R2, 6", "SET R3, 1", "loop:", "PRINT R1", "ADD R1, R3",
                   "CMP R1, R2", "JL loop"});
    scheduler_run(q);
}

static vector<string> race_program(bool lock, int n) {
    vector<string> p = {"SET R3, 1", "SET R2, " + to_string(n), "loop:"};
    if (lock) p.push_back("LOCK 0");
    p.push_back("LOAD R1, 0"); p.push_back("ADD R1, R3"); p.push_back("STORE R1, 0");   // shared++ (read-modify-write)
    if (lock) p.push_back("UNLOCK 0");
    p.push_back("SUB R2, R3"); p.push_back("JNZ R2, loop");
    return p;
}

void demo_race(int q) {
    cout << "\n######## DEMO: race condition vs mutex ########\n";
    const int N = 50;
    bool old_trace = g_trace; g_trace = false;                    // 100+ lines trace se bacho
    for (bool lock : {false, true}) {
        kernel_reset();
        create_thread(race_program(lock, N));
        create_thread(race_program(lock, N));
        scheduler_run(q);
        cout << (lock ? "WITH mutex   " : "WITHOUT mutex") << ": 2 threads x " << N << " increments -> shared counter = "
             << int32_t(read32(RAM, shared_addr)) << "  (expected " << 2 * N << ")"
             << "   [switches=" << g_switches << ", lock-blocks=" << g_blocks << "]" << endl;
    }
    g_trace = old_trace;
}

void demo_deadlock(int q) {
    cout << "\n######## DEMO: deadlock detection + recovery ########\n";
    kernel_reset();
    create_thread({"LOCK 0", "YIELD", "LOCK 1", "PRINT R1", "UNLOCK 1", "UNLOCK 0"});   // T1: A then B
    create_thread({"SET R1, 77", "LOCK 1", "YIELD", "LOCK 0", "PRINT R1", "UNLOCK 0", "UNLOCK 1"}); // T2: B then A
    scheduler_run(q);
}

// ============================================================
// MAIN: CLI + .asm loader
// ============================================================
static bool load_asm(const string& path, vector<string>& out) {
    ifstream f(path);
    if (!f) return false;
    string l;
    while (getline(f, l)) out.push_back(l);
    return true;
}

static void usage() {
    cout << "Usage: ./vm_os [-q N] [--quiet] [--demo multitask|math|race|deadlock|all] [prog1.asm prog2.asm ...]\n";
}

int main(int argc, char** argv) {
    struct ThreadCleanup { ~ThreadCleanup() { free_all_threads(); } } cleanup;   // RAII: har return par PCBs free
    int quantum = 3;
    string demo = "all";
    vector<string> files;

    for (int i = 1; i < argc; i++) {
        string a = argv[i];
        if (a == "-q" && i + 1 < argc)            quantum = max(1, atoi(argv[++i]));
        else if (a == "--quiet")                  g_trace = false;
        else if (a == "--demo" && i + 1 < argc)   demo = argv[++i];
        else if (a == "-h" || a == "--help")      { usage(); return 0; }
        else if (!a.empty() && a[0] == '-')       { cout << "unknown option: " << a << endl; usage(); return 1; }
        else                                      files.push_back(a);
    }

    cout << "=== VIRTUAL MACHINE + MINI-OS KERNEL ===" << endl;

    if (!files.empty()) {                                        // ---- asm loader mode ----
        kernel_reset();
        for (const string& path : files) {
            vector<string> lines;
            if (!load_asm(path, lines)) { cout << path << ": cannot open file" << endl; return 1; }
            try {
                PCB* t = create_thread(lines);
                if (!t) return 1;
                cout << "loaded " << path << " as T" << t->pid << endl;
            } catch (const exception& e) {
                cout << path << ": assembly error: " << e.what() << endl;
                return 1;
            }
        }
        scheduler_run(quantum);
        print_shared(4);
        dump_heap(RAM, "end");
        return 0;
    }

    bool all = (demo == "all");
    bool known = all || demo == "multitask" || demo == "math" || demo == "race" || demo == "deadlock";
    if (!known) { cout << "unknown demo: " << demo << endl; usage(); return 1; }
    if (all || demo == "multitask") demo_multitask(quantum);
    if (all || demo == "math")      demo_math(quantum);
    if (all || demo == "race")      demo_race(quantum);
    if (all || demo == "deadlock")  demo_deadlock(quantum);
    return 0;
}