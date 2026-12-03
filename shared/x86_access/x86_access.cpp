// One x86 memory access emulated against a register file (x86_access.h).
#include "x86_access.h"

namespace oxos::x86_access {

namespace {

constexpr uint32_t FLAG_CF = 0x1, FLAG_PF = 0x4, FLAG_AF = 0x10, FLAG_ZF = 0x40, FLAG_SF = 0x80, FLAG_OF = 0x800;
constexpr uint32_t ARITHMETIC_FLAGS = FLAG_CF | FLAG_PF | FLAG_AF | FLAG_ZF | FLAG_SF | FLAG_OF;
constexpr size_t MAX_PREFIXES = 4; // more than this many prefixes is not an instruction a compiler emits for a device access

// The ALU operations, numbered as the opcode's bits 3-5 and the group 1 instructions' ModRM reg field number them (2 and 3, adc and sbb, are not emulated).
enum class OPERATION : uint8_t { ADD = 0, OR = 1, ADC = 2, SBB = 3, AND = 4, SUB = 5, XOR = 6, CMP = 7 };

// What the instruction does with its memory operand.
enum class FORM : uint8_t {
    LOAD,                // register <- memory
    LOAD_ZERO_EXTENDED,  // movzx register <- memory
    LOAD_SIGN_EXTENDED,  // movsx register <- memory
    STORE_REGISTER,      // memory <- register
    STORE_IMMEDIATE,     // memory <- immediate
    TEST_REGISTER,       // flags of memory AND register
    TEST_IMMEDIATE,      // flags of memory AND immediate
    MEMORY_OP_REGISTER,  // memory op= register (cmp: flags only)
    MEMORY_OP_IMMEDIATE, // memory op= immediate (cmp: flags only)
    REGISTER_OP_MEMORY,  // register op= memory (cmp: flags only)
};

uint32_t Mask(uint32_t Size) {
    return Size == 4 ? 0xFFFFFFFFu : (1u << (Size * 8)) - 1;
}

uint32_t SignBit(uint32_t Size) {
    return 1u << (Size * 8 - 1);
}

uint32_t ReadLittle(const uint8_t *Bytes, uint32_t Size) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < Size; i++) {
        value |= (uint32_t)Bytes[i] << (8 * i);
    }
    return value;
}

bool HasEvenParity(uint32_t Value) {
    Value &= 0xFF;
    Value ^= Value >> 4;
    Value ^= Value >> 2;
    Value ^= Value >> 1;
    return !(Value & 1);
}

// Register Index's low Size bytes; with Size 1, indexes 4-7 are AH, CH, DH, BH.
uint32_t GetRegister(const X86_REGISTERS &Registers, uint8_t Index, uint32_t Size) {
    if (Size == 1)
        return Index < 4 ? Registers.General[Index] & 0xFF : (Registers.General[Index - 4] >> 8) & 0xFF;
    return Registers.General[Index] & Mask(Size);
}

// Value into register Index's low Size bytes (AH-BH for Size 1, indexes 4-7), the rest of the register kept.
void SetRegister(X86_REGISTERS &Registers, uint8_t Index, uint32_t Size, uint32_t Value) {
    if (Size == 1 && Index >= 4) {
        uint32_t &high = Registers.General[Index - 4];
        high = (high & ~0xFF00u) | ((Value & 0xFF) << 8);
        return;
    }
    uint32_t mask = Mask(Size);
    Registers.General[Index] = (Registers.General[Index] & ~mask) | (Value & mask);
}

// A op B in Size bytes: the result, and the arithmetic flags in EFlags as the processor sets them (AF only for add, sub and cmp, cleared otherwise).
uint32_t Compute(OPERATION Operation, uint32_t A, uint32_t B, uint32_t Size, uint32_t &EFlags) {
    uint32_t mask = Mask(Size), sign = SignBit(Size), result = 0, flags = 0;
    A &= mask;
    B &= mask;
    switch (Operation) {
    case OPERATION::ADD:
        result = (A + B) & mask;
        if (result < A)
            flags |= FLAG_CF;
        if (~(A ^ B) & (A ^ result) & sign)
            flags |= FLAG_OF;
        if ((A ^ B ^ result) & 0x10)
            flags |= FLAG_AF;
        break;
    case OPERATION::SUB:
    case OPERATION::CMP:
        result = (A - B) & mask;
        if (A < B)
            flags |= FLAG_CF;
        if ((A ^ B) & (A ^ result) & sign)
            flags |= FLAG_OF;
        if ((A ^ B ^ result) & 0x10)
            flags |= FLAG_AF;
        break;
    case OPERATION::OR:
        result = A | B;
        break;
    case OPERATION::AND:
        result = A & B;
        break;
    case OPERATION::XOR:
        result = A ^ B;
        break;
    case OPERATION::ADC:
    case OPERATION::SBB:
        break; // never chosen (the decoder refuses them)
    }
    if (!result)
        flags |= FLAG_ZF;
    if (result & sign)
        flags |= FLAG_SF;
    if (HasEvenParity(result))
        flags |= FLAG_PF;
    EFlags = (EFlags & ~ARITHMETIC_FLAGS) | flags;
    return result;
}

// The memory operand of the ModRM byte at Code (with its SIB byte and displacement): its address, the register field, and the bytes it took. False for a
// register operand (mod 3).
bool DecodeMemoryOperand(const uint8_t *Code, const X86_REGISTERS &Registers, uint32_t &Address, uint8_t &Reg, size_t &Length) {
    uint8_t modrm = Code[0], mod = modrm >> 6, rm = modrm & 7;
    Reg = (modrm >> 3) & 7;
    if (mod == 3)
        return false;
    Length = 1;
    Address = 0;
    if (rm == 4) {
        uint8_t sib = Code[1], scale = sib >> 6, index = (sib >> 3) & 7, base = sib & 7;
        Length = 2;
        if (index != 4) // 4: no index
            Address += Registers.General[index] << scale;
        if (base == 5 && mod == 0) {
            Address += ReadLittle(Code + Length, 4);
            Length += 4;
        } else {
            Address += Registers.General[base];
        }
    } else if (rm == 5 && mod == 0) {
        Address = ReadLittle(Code + 1, 4);
        Length = 5;
    } else {
        Address = Registers.General[rm];
    }
    if (mod == 1) {
        Address += (uint32_t)(int32_t)(int8_t)Code[Length];
        Length += 1;
    } else if (mod == 2) {
        Address += ReadLittle(Code + Length, 4);
        Length += 4;
    }
    return true;
}

} // namespace

X86_EMULATION EmulateAccess(const uint8_t *Code, X86_REGISTERS &Registers, uint32_t First, uint32_t Last, const X86_MEMORY &Memory) {
    size_t at = 0;
    bool operand16 = false;
    for (;; at++) {
        if (at >= MAX_PREFIXES)
            return X86_EMULATION::UNSUPPORTED;
        uint8_t prefix = Code[at];
        if (prefix == 0x66)
            operand16 = true;
        else if (prefix != 0x26 && prefix != 0x2E && prefix != 0x36 && prefix != 0x3E && prefix != 0xF0) // es, cs, ss, ds (flat), lock
            break;
    }
    uint32_t wide = operand16 ? 2 : 4, size = wide, sourceSize = 0, immediateSize = 0;
    bool moffs = false, immediateSigned = false, groupOperation = false;
    FORM form = FORM::LOAD;
    OPERATION operation = OPERATION::OR;
    uint8_t opcode = Code[at++];
    switch (opcode) {
    case 0x8A: // mov r8, m8
    case 0x8B: // mov r, m
        form = FORM::LOAD;
        size = opcode == 0x8A ? 1 : wide;
        break;
    case 0x88: // mov m8, r8
    case 0x89: // mov m, r
        form = FORM::STORE_REGISTER;
        size = opcode == 0x88 ? 1 : wide;
        break;
    case 0xC6: // mov m8, imm8
    case 0xC7: // mov m, imm
        form = FORM::STORE_IMMEDIATE;
        size = opcode == 0xC6 ? 1 : wide;
        immediateSize = size;
        break;
    case 0xA0: // mov al, moffs8
    case 0xA1: // mov eax, moffs
        form = FORM::LOAD;
        size = opcode == 0xA0 ? 1 : wide;
        moffs = true;
        break;
    case 0xA2: // mov moffs8, al
    case 0xA3: // mov moffs, eax
        form = FORM::STORE_REGISTER;
        size = opcode == 0xA2 ? 1 : wide;
        moffs = true;
        break;
    case 0x84: // test m8, r8
    case 0x85: // test m, r
        form = FORM::TEST_REGISTER;
        size = opcode == 0x84 ? 1 : wide;
        break;
    case 0xF6: // test m8, imm8 (/0)
    case 0xF7: // test m, imm (/0)
        form = FORM::TEST_IMMEDIATE;
        size = opcode == 0xF6 ? 1 : wide;
        immediateSize = size;
        break;
    case 0x80: // group 1: op m8, imm8
    case 0x81: // group 1: op m, imm
    case 0x83: // group 1: op m, imm8 sign-extended
        form = FORM::MEMORY_OP_IMMEDIATE;
        size = opcode == 0x80 ? 1 : wide;
        immediateSize = opcode == 0x81 ? size : 1;
        immediateSigned = opcode == 0x83;
        groupOperation = true;
        break;
    case 0x0F: {
        uint8_t second = Code[at++];
        if (second == 0xB6 || second == 0xB7)
            form = FORM::LOAD_ZERO_EXTENDED;
        else if (second == 0xBE || second == 0xBF)
            form = FORM::LOAD_SIGN_EXTENDED;
        else
            return X86_EMULATION::UNSUPPORTED;
        sourceSize = (second & 1) ? 2 : 1;
        break;
    }
    default: {
        // The ALU forms 00-3B: bits 3-5 the operation, bit 1 the direction (set: register op= memory), bit 0 the size (clear: 8-bit); 4-7 in the low three
        // bits are the accumulator-immediate forms, which touch no memory.
        if (opcode > 0x3B || (opcode & 7) > 3)
            return X86_EMULATION::UNSUPPORTED;
        operation = (OPERATION)((opcode >> 3) & 7);
        if (operation == OPERATION::ADC || operation == OPERATION::SBB)
            return X86_EMULATION::UNSUPPORTED;
        form = (opcode & 2) ? FORM::REGISTER_OP_MEMORY : FORM::MEMORY_OP_REGISTER;
        size = (opcode & 1) ? wide : 1;
        break;
    }
    }
    uint32_t address = 0;
    uint8_t reg = 0;
    if (moffs) {
        address = ReadLittle(Code + at, 4);
        at += 4;
    } else {
        size_t length = 0;
        if (!DecodeMemoryOperand(Code + at, Registers, address, reg, length))
            return X86_EMULATION::UNSUPPORTED;
        at += length;
    }
    if (groupOperation) {
        operation = (OPERATION)reg;
        if (operation == OPERATION::ADC || operation == OPERATION::SBB)
            return X86_EMULATION::UNSUPPORTED;
    }
    if ((form == FORM::STORE_IMMEDIATE || form == FORM::TEST_IMMEDIATE) && reg != 0)
        return X86_EMULATION::UNSUPPORTED; // /0 is the only form these opcodes have with memory
    uint32_t immediate = 0;
    if (immediateSize) {
        immediate = ReadLittle(Code + at, immediateSize);
        if (immediateSigned)
            immediate = (uint32_t)(int32_t)(int8_t)immediate;
        at += immediateSize;
    }
    uint32_t accessSize = sourceSize ? sourceSize : size;
    if (address < First || address > Last || Last - address < accessSize - 1)
        return X86_EMULATION::OUTSIDE;
    switch (form) {
    case FORM::LOAD:
        SetRegister(Registers, reg, size, Memory.Read(address, size, Memory.Context));
        break;
    case FORM::LOAD_ZERO_EXTENDED:
    case FORM::LOAD_SIGN_EXTENDED: {
        uint32_t value = Memory.Read(address, sourceSize, Memory.Context) & Mask(sourceSize);
        if (form == FORM::LOAD_SIGN_EXTENDED && (value & SignBit(sourceSize)))
            value |= ~Mask(sourceSize);
        SetRegister(Registers, reg, wide, value);
        break;
    }
    case FORM::STORE_REGISTER:
        Memory.Write(address, size, GetRegister(Registers, reg, size), Memory.Context);
        break;
    case FORM::STORE_IMMEDIATE:
        Memory.Write(address, size, immediate & Mask(size), Memory.Context);
        break;
    case FORM::TEST_REGISTER:
        Compute(OPERATION::AND, Memory.Read(address, size, Memory.Context), GetRegister(Registers, reg, size), size, Registers.EFlags);
        break;
    case FORM::TEST_IMMEDIATE:
        Compute(OPERATION::AND, Memory.Read(address, size, Memory.Context), immediate, size, Registers.EFlags);
        break;
    case FORM::MEMORY_OP_REGISTER:
    case FORM::MEMORY_OP_IMMEDIATE: {
        uint32_t operand = form == FORM::MEMORY_OP_REGISTER ? GetRegister(Registers, reg, size) : immediate;
        uint32_t result = Compute(operation, Memory.Read(address, size, Memory.Context), operand, size, Registers.EFlags);
        if (operation != OPERATION::CMP)
            Memory.Write(address, size, result, Memory.Context);
        break;
    }
    case FORM::REGISTER_OP_MEMORY: {
        uint32_t result = Compute(operation, GetRegister(Registers, reg, size), Memory.Read(address, size, Memory.Context), size, Registers.EFlags);
        if (operation != OPERATION::CMP)
            SetRegister(Registers, reg, size, result);
        break;
    }
    }
    Registers.Eip += (uint32_t)at;
    return X86_EMULATION::DONE;
}

} // namespace oxos::x86_access
