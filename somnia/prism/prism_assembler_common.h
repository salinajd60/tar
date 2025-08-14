#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/logging.h"
#include "somnia/lib/ops.h"
#include <src/asmjit/asmjit.h>

namespace somnia::prism {
static constexpr std::size_t kVirtualStackCursorSize = 8;
static constexpr std::size_t kMaxRegisterSize = 8;
}  // namespace somnia::prism

namespace somnia::prism::assembler {
// This exposes a limited number of types, variables, and capabilities of the AsmJit library which
// are used by the Prism Assembler.
using JitRuntime = asmjit::JitRuntime;
using CodeHolder = asmjit::CodeHolder;
using CodeAssembler = asmjit::x86::Assembler;
using ProgramLabel = asmjit::Label;

using MemoryAddress = asmjit::x86::Mem;
using Register64 = asmjit::x86::Gp;
using AsmOperand64 = std::variant<Register64, MemoryAddress>;
using Register256 = asmjit::x86::Ymm;

using Rip = asmjit::x86::Rip;

static FORCE_INLINE constexpr MemoryAddress FromRegister(Register64 reg, std::int64_t offset = 0) {
  return asmjit::x86::ptr(reg, offset);
}
static FORCE_INLINE constexpr MemoryAddress FromRegister(Rip reg, std::int64_t offset = 0) {
  return asmjit::x86::ptr(reg, offset);
}
static FORCE_INLINE MemoryAddress FromPointer(void* pointer, std::size_t offset = 0) {
  return asmjit::x86::ptr(reinterpret_cast<std::uint64_t>(pointer), offset);
}

static constexpr Register64 rax = asmjit::x86::rax;
static constexpr Register64 rbx = asmjit::x86::rbx;
static constexpr Register64 rcx = asmjit::x86::rcx;
static constexpr Register64 rdx = asmjit::x86::rdx;
static constexpr Register64 rdi = asmjit::x86::rdi;
static constexpr Register64 rsi = asmjit::x86::rsi;
static constexpr Register64 r8 = asmjit::x86::r8;
static constexpr Register64 r9 = asmjit::x86::r9;
static constexpr Register64 r10 = asmjit::x86::r10;
static constexpr Register64 r11 = asmjit::x86::r11;
static constexpr Register64 r12 = asmjit::x86::r12;
static constexpr Register64 r13 = asmjit::x86::r13;
static constexpr Register64 r14 = asmjit::x86::r14;
static constexpr Register64 r15 = asmjit::x86::r15;
static constexpr Register64 rsp = asmjit::x86::rsp;
static constexpr Register64 rbp = asmjit::x86::rbp;
static constexpr Rip rip = asmjit::x86::rip;

static constexpr Register256 ymm0 = asmjit::x86::ymm0;
static constexpr Register256 ymm1 = asmjit::x86::ymm1;
static constexpr Register256 ymm2 = asmjit::x86::ymm2;
static constexpr Register256 ymm3 = asmjit::x86::ymm3;
static constexpr Register256 ymm4 = asmjit::x86::ymm4;
static constexpr Register256 ymm5 = asmjit::x86::ymm5;
static constexpr Register256 ymm6 = asmjit::x86::ymm6;
static constexpr Register256 ymm7 = asmjit::x86::ymm7;
static constexpr Register256 ymm8 = asmjit::x86::ymm8;
static constexpr Register256 ymm9 = asmjit::x86::ymm9;
static constexpr Register256 ymm10 = asmjit::x86::ymm10;

// General purpose registers (except kCursorRegister).
static constexpr std::array<Register64, 14> kAssignableRegisters = {
    rax, rdi, rsi, rdx, rcx, r8, r9, r10, r11, rax, r12, r13, r14, r15};

// Registers used for passing function parameters, in order of usage.
static constexpr std::array<Register64, 6> kFunctionArgumentRegisters = {rdi, rsi, rdx,
                                                                         rcx, r8,  r9};

// Caller-saved general purpose register.
static constexpr std::array<Register64, 9> kCallerSavedRegisters = {rax, rdi, rsi, rdx, rcx,
                                                                    r8,  r9,  r10, r11};

// We keep the Prism virtual stack fixed on one register. This register is selected as it is
// callee-saved, and must not be used for any other purpose.
static constexpr Register64 kCursorRegister = rbx;

static FORCE_INLINE std::string ToString(const asmjit::Operand& operand) {
  asmjit::StringTmp<128> sb;
  asmjit::Formatter::formatOperand(sb, asmjit::FormatFlags::kNone, nullptr, asmjit::Arch::kX64,
                                   operand);
  return sb.data();
}

}  // namespace somnia::prism::assembler

template <>
struct std::hash<somnia::prism::assembler::Register64> {
  auto operator()(const somnia::prism::assembler::Register64& reg) const {
    // We can uniquely identify an AsmJit register by its id.
    return reg.id();
  }
};

template <>
struct std::hash<somnia::prism::assembler::Register256> {
  auto operator()(const somnia::prism::assembler::Register256& reg) const {
    // We can uniquely identify an AsmJit register by its id.
    return reg.id();
  }
};