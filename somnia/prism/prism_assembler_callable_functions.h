#pragma once

#include "somnia/execution/evm_execution_environment.h"
#include "somnia/execution/evm_tracing.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/ops.h"
#include "somnia/prism/block.h"
#include "somnia/prism/operations.h"
#include "somnia/prism/prism_program.h"
#include "somnia/prism/prism_static_analyzer.h"
#include "somnia/prism/prism_static_analyzer_types.h"
#include <memory>

// All functions in this file are called by runtime-compiled Prism programs only, which means clang
// would detect these as unused in the codebase. This supresses the compiler warnings.
#pragma clang diagnostic ignored "-Wunused-function"

namespace somnia::prism::assembler {

// This function resolves mapping between EVM Program counter and x86-assembly program offset, used
// to resolve non-static jumps in runtime.
NO_INLINE static Optional<std::uint32_t>
ResolveNonStaticJumpOffset(JumpDestinationMap& map,
                           const EvmExecutionEnvironment::StackEntry& big_pc) {
  if (big_pc.stack_entry_type != EvmExecutionEnvironment::StackEntryType::VALUE) {
    // This is not a value, it's definitely an invalid jump target.
    return std::nullopt;
  }

  if (!big_pc.unsafe_value.FitsIn64Bit()) {
    // If this EVM PC is bigger than a 64 bits, it's definitely an invalid jump target.
    return std::nullopt;
  }

  auto it = map.find(big_pc.unsafe_value.To64BitUnsafe());

  if (it == map.end()) {
    // If this EVM PC is not in the map, that means it does not correspond to a JUMPDEST op. Return
    // an unset optional.
    return std::nullopt;
  }
  return it->second;
}

namespace evm {
// Static functions that corresponds to various EVM ops.

// TODO: Many of these are arithmetic operations, which may benefit from being assembled directly
// to (1) inline implementations to save a function call and (2) enable assembly shortcuts when
// values are statically known to be small (<8 bytes).
//
// This needs to be measured/tested individually as it can depend on the complexity of the
// assembly implementation. Operations that compile to a lot of assembly lines may be better kept
// as functions to benefit the instruction cache (looking at you DIV).
//
// Currently, the following ops are assembled directly:
// - PUSH, DUP, SWAP, JUMP, JUMPI, STOP, ISZERO
//
// And the following are never assembled:
// - JUMPDEST, POP

NO_INLINE static void CallADD(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_a,
                              EvmExecutionEnvironment::StackEntry& in_b,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_ADD(a, b, output);
}

NO_INLINE static void CallSUB(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_a,
                              EvmExecutionEnvironment::StackEntry& in_b,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_SUB(a, b, output);
}

NO_INLINE static void CallMUL(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_a,
                              EvmExecutionEnvironment::StackEntry& in_b,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_MUL(a, b, output);
}

NO_INLINE static void CallDIV(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_a,
                              EvmExecutionEnvironment::StackEntry& in_b,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_DIV(a, b, output);
}

NO_INLINE static void CallSDIV(EvmExecutionEnvironment& executor,
                               EvmExecutionEnvironment::StackEntry& in_a,
                               EvmExecutionEnvironment::StackEntry& in_b,
                               EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_SDIV(a, b, output);
}

NO_INLINE static void CallMOD(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_a,
                              EvmExecutionEnvironment::StackEntry& in_b,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_MOD(a, b, output);
}

NO_INLINE static void CallSMOD(EvmExecutionEnvironment& executor,
                               EvmExecutionEnvironment::StackEntry& in_a,
                               EvmExecutionEnvironment::StackEntry& in_b,
                               EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_SMOD(a, b, output);
}

NO_INLINE static EvmResult<void> CallADDMOD(EvmExecutionEnvironment& executor,
                                            EvmExecutionEnvironment::StackEntry& in_a,
                                            EvmExecutionEnvironment::StackEntry& in_b,
                                            EvmExecutionEnvironment::StackEntry& in_n,
                                            EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  const uint256& n = executor.GetStackEntryValue(in_n);
  uint256& output = executor.ModifyEntryValue(in_output);
  return executor.RunADDMOD(a, b, n, output);
}

NO_INLINE static EvmResult<void> CallMULMOD(EvmExecutionEnvironment& executor,
                                            EvmExecutionEnvironment::StackEntry& in_a,
                                            EvmExecutionEnvironment::StackEntry& in_b,
                                            EvmExecutionEnvironment::StackEntry& in_n,
                                            EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  const uint256& n = executor.GetStackEntryValue(in_n);
  uint256& output = executor.ModifyEntryValue(in_output);
  return executor.RunMULMOD(a, b, n, output);
}

NO_INLINE static EvmResult<void> CallEXP(EvmExecutionEnvironment& executor,
                                         EvmExecutionEnvironment::StackEntry& in_a,
                                         EvmExecutionEnvironment::StackEntry& in_exponent,
                                         EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& exponent = executor.GetStackEntryValue(in_exponent);
  uint256& output = executor.ModifyEntryValue(in_output);
  return executor.RunEXP(a, exponent, output);
}

NO_INLINE static void CallSIGNEXTEND(EvmExecutionEnvironment& executor,
                                     EvmExecutionEnvironment::StackEntry& in_b,
                                     EvmExecutionEnvironment::StackEntry& in_x,
                                     EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& b = executor.GetStackEntryValue(in_b);
  const uint256& x = executor.GetStackEntryValue(in_x);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_SIGNEXTEND(b, x, output);
}

NO_INLINE static void CallLT(EvmExecutionEnvironment& executor,
                             EvmExecutionEnvironment::StackEntry& in_a,
                             EvmExecutionEnvironment::StackEntry& in_b,
                             EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_LT(a, b, output);
}

NO_INLINE static void CallGT(EvmExecutionEnvironment& executor,
                             EvmExecutionEnvironment::StackEntry& in_a,
                             EvmExecutionEnvironment::StackEntry& in_b,
                             EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_GT(a, b, output);
}

NO_INLINE static void CallSLT(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_a,
                              EvmExecutionEnvironment::StackEntry& in_b,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_SLT(a, b, output);
}

NO_INLINE static void CallSGT(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_a,
                              EvmExecutionEnvironment::StackEntry& in_b,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_SGT(a, b, output);
}

NO_INLINE static void CallEQ(EvmExecutionEnvironment& executor,
                             EvmExecutionEnvironment::StackEntry& in_a,
                             EvmExecutionEnvironment::StackEntry& in_b,
                             EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_EQ(a, b, output);
}

NO_INLINE static void CallAND(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_a,
                              EvmExecutionEnvironment::StackEntry& in_b,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_AND(a, b, output);
}

NO_INLINE static void CallOR(EvmExecutionEnvironment& executor,
                             EvmExecutionEnvironment::StackEntry& in_a,
                             EvmExecutionEnvironment::StackEntry& in_b,
                             EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_OR(a, b, output);
}

NO_INLINE static void CallXOR(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_a,
                              EvmExecutionEnvironment::StackEntry& in_b,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  const uint256& b = executor.GetStackEntryValue(in_b);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_XOR(a, b, output);
}

NO_INLINE static void CallNOT(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_a,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& a = executor.GetStackEntryValue(in_a);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_NOT(a, output);
}

NO_INLINE static void CallBYTE(EvmExecutionEnvironment& executor,
                               EvmExecutionEnvironment::StackEntry& in_x,
                               EvmExecutionEnvironment::StackEntry& in_i,
                               EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& x = executor.GetStackEntryValue(in_x);
  const uint256& i = executor.GetStackEntryValue(in_i);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_BYTE(x, i, output);
}

NO_INLINE static void CallSHL(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_shift,
                              EvmExecutionEnvironment::StackEntry& in_value,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& shift = executor.GetStackEntryValue(in_shift);
  const uint256& value = executor.GetStackEntryValue(in_value);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_SHL(shift, value, output);
}

NO_INLINE static void CallSHR(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_shift,
                              EvmExecutionEnvironment::StackEntry& in_value,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& shift = executor.GetStackEntryValue(in_shift);
  const uint256& value = executor.GetStackEntryValue(in_value);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_SHR(shift, value, output);
}

NO_INLINE static void CallSAR(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_shift,
                              EvmExecutionEnvironment::StackEntry& in_value,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& shift = executor.GetStackEntryValue(in_shift);
  const uint256& value = executor.GetStackEntryValue(in_value);
  uint256& output = executor.ModifyEntryValue(in_output);
  RUN_SAR(shift, value, output);
}

NO_INLINE static EvmResult<void> CallKECCAK256(EvmExecutionEnvironment& executor,
                                               EvmExecutionEnvironment::StackEntry& in_offset,
                                               EvmExecutionEnvironment::StackEntry& in_length,
                                               EvmExecutionEnvironment::StackEntry& output) {
  // KECCAK256 outputs a StackEntry directly.
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& length = executor.GetStackEntryValue(in_length);
  return executor.RunKECCAK256(offset, length, output);
}

NO_INLINE static void CallADDRESS(EvmExecutionEnvironment& executor,
                                  EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunADDRESS(output);
}

NO_INLINE static EvmResult<void> CallBALANCE(EvmExecutionEnvironment& executor,
                                             EvmExecutionEnvironment::StackEntry& in_address,
                                             EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& address = executor.GetStackEntryValue(in_address);
  uint256& output = executor.ModifyEntryValue(in_output);
  return executor.RunBALANCE(address, output);
}

NO_INLINE static void CallORIGIN(EvmExecutionEnvironment& executor,
                                 EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunORIGIN(output);
}

NO_INLINE static void CallCALLER(EvmExecutionEnvironment& executor,
                                 EvmExecutionEnvironment::StackEntry& in_value) {
  uint256& value = executor.ModifyEntryValue(in_value);
  executor.RunCALLER(value);
}

NO_INLINE static void CallCALLVALUE(EvmExecutionEnvironment& executor,
                                    EvmExecutionEnvironment::StackEntry& in_value) {
  uint256& value = executor.ModifyEntryValue(in_value);
  executor.RunCALLVALUE(value);
}

NO_INLINE static EvmResult<void> CallCALLDATALOAD(EvmExecutionEnvironment& executor,
                                                  EvmExecutionEnvironment::StackEntry& in_i,
                                                  EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& i = executor.GetStackEntryValue(in_i);
  uint256& output = executor.ModifyEntryValue(in_output);
  return executor.RunCALLDATALOAD(i, output);
}

NO_INLINE static void CallCALLDATASIZE(EvmExecutionEnvironment& executor,
                                       EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunCALLDATASIZE(output);
}

NO_INLINE static EvmResult<void> CallCALLDATACOPY(
    EvmExecutionEnvironment& executor, EvmExecutionEnvironment::StackEntry& in_dest_offset,
    EvmExecutionEnvironment::StackEntry& in_offset, EvmExecutionEnvironment::StackEntry& in_size) {
  const uint256& dest_offset = executor.GetStackEntryValue(in_dest_offset);
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  return executor.RunCALLDATACOPY(dest_offset, offset, size);
}

NO_INLINE static void CallCODESIZE(EvmExecutionEnvironment& executor,
                                   EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunCODESIZE(output);
}

NO_INLINE static EvmResult<void> CallCODECOPY(EvmExecutionEnvironment& executor,
                                              EvmExecutionEnvironment::StackEntry& in_dest_offset,
                                              EvmExecutionEnvironment::StackEntry& in_offset,
                                              EvmExecutionEnvironment::StackEntry& in_size) {
  const uint256& dest_offset = executor.GetStackEntryValue(in_dest_offset);
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  return executor.RunCODECOPY(dest_offset, offset, size);
}

NO_INLINE static void CallGASPRICE(EvmExecutionEnvironment& executor,
                                   EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunGASPRICE(output);
}

NO_INLINE static EvmResult<void> CallEXTCODESIZE(EvmExecutionEnvironment& executor,
                                                 EvmExecutionEnvironment::StackEntry& in_address,
                                                 EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& address = executor.GetStackEntryValue(in_address);
  uint256& output = executor.ModifyEntryValue(in_output);
  return executor.RunEXTCODESIZE(address, output);
}

NO_INLINE static EvmResult<void>
CallEXTCODECOPY(EvmExecutionEnvironment& executor, EvmExecutionEnvironment::StackEntry& in_address,
                EvmExecutionEnvironment::StackEntry& in_dest_offset,
                EvmExecutionEnvironment::StackEntry& in_offset,
                EvmExecutionEnvironment::StackEntry& in_size) {
  const uint256& address = executor.GetStackEntryValue(in_address);
  const uint256& dest_offset = executor.GetStackEntryValue(in_dest_offset);
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  return executor.RunEXTCODECOPY(address, dest_offset, offset, size);
}

NO_INLINE static void CallRETURNDATASIZE(EvmExecutionEnvironment& executor,
                                         EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunRETURNDATASIZE(output);
}

NO_INLINE static EvmResult<void> CallRETURNDATACOPY(
    EvmExecutionEnvironment& executor, EvmExecutionEnvironment::StackEntry& in_dest_offset,
    EvmExecutionEnvironment::StackEntry& in_offset, EvmExecutionEnvironment::StackEntry& in_size) {
  const uint256& dest_offset = executor.GetStackEntryValue(in_dest_offset);
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  return executor.RunRETURNDATACOPY(dest_offset, offset, size);
}

NO_INLINE static EvmResult<void> CallEXTCODEHASH(EvmExecutionEnvironment& executor,
                                                 EvmExecutionEnvironment::StackEntry& in_address,
                                                 EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& address = executor.GetStackEntryValue(in_address);
  uint256& output = executor.ModifyEntryValue(in_output);
  return executor.RunEXTCODEHASH(address, output);
}

NO_INLINE static EvmResult<void> CallBLOCKHASH(EvmExecutionEnvironment& executor,
                                               EvmExecutionEnvironment::StackEntry& in_block_number,
                                               EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& block_number = executor.GetStackEntryValue(in_block_number);
  uint256& output = executor.ModifyEntryValue(in_output);
  return executor.RunBLOCKHASH(block_number, output);
}

NO_INLINE static void CallCOINBASE(EvmExecutionEnvironment& executor,
                                   EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunCOINBASE(output);
}

NO_INLINE static void CallTIMESTAMP(EvmExecutionEnvironment& executor,
                                    EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunTIMESTAMP(output);
}

NO_INLINE static void CallNUMBER(EvmExecutionEnvironment& executor,
                                 EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunNUMBER(output);
}

NO_INLINE static void CallPREVRANDAO(EvmExecutionEnvironment& executor,
                                     EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunPREVRANDAO(output);
}

NO_INLINE static void CallGASLIMIT(EvmExecutionEnvironment& executor,
                                   EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunGASLIMIT(output);
}

NO_INLINE static void CallCHAINID(EvmExecutionEnvironment& executor,
                                  EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunCHAINID(output);
}

NO_INLINE static EvmResult<void> CallSELFBALANCE(EvmExecutionEnvironment& executor,
                                                 EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  return executor.RunSELFBALANCE(output);
}

NO_INLINE static void CallBASEFEE(EvmExecutionEnvironment& executor,
                                  EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunBASEFEE(output);
}

NO_INLINE static void CallBLOBHASH(EvmExecutionEnvironment& executor,
                                   EvmExecutionEnvironment::StackEntry& in_index,
                                   EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& index = executor.GetStackEntryValue(in_index);
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunBLOBHASH(index, output);
}

NO_INLINE static void CallBLOBBASEFEE(EvmExecutionEnvironment& executor,
                                      EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunBLOBBASEFEE(output);
}

// POP

NO_INLINE static EvmResult<void> CallMLOAD(EvmExecutionEnvironment& executor,
                                           EvmExecutionEnvironment::StackEntry& in_offset,
                                           EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  uint256& output = executor.ModifyEntryValue(in_output);
  return executor.RunMLOAD(offset, output);
}

NO_INLINE static EvmResult<void> CallMSTORE(EvmExecutionEnvironment& executor,
                                            EvmExecutionEnvironment::StackEntry& in_offset,
                                            EvmExecutionEnvironment::StackEntry& in_value) {
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& value = executor.GetStackEntryValue(in_value);
  return executor.RunMSTORE(offset, value);
}

NO_INLINE static EvmResult<void> CallMSTORE8(EvmExecutionEnvironment& executor,
                                             EvmExecutionEnvironment::StackEntry& in_offset,
                                             EvmExecutionEnvironment::StackEntry& in_value) {
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& value = executor.GetStackEntryValue(in_value);
  return executor.RunMSTORE8(offset, value);
}

NO_INLINE static EvmResult<void> CallSLOAD(EvmExecutionEnvironment& executor,
                                           EvmExecutionEnvironment::StackEntry& key,
                                           EvmExecutionEnvironment::StackEntry& in_value) {
  // SLOAD takes its key as a StackEntry directly.
  uint256& value = executor.ModifyEntryValue(in_value);
  return executor.TryRunSLOAD(key, value);
}

NO_INLINE static EvmResult<void> CallSSTORE(EvmExecutionEnvironment& executor,
                                            EvmExecutionEnvironment::StackEntry& key,
                                            EvmExecutionEnvironment::StackEntry& in_value) {
  // SSTORE takes its key as a StackEntry directly.
  const uint256& value = executor.GetStackEntryValue(in_value);
  return executor.TryRunSSTORE(key, value);
}

// JUMP, JUMPI, PC

NO_INLINE static void CallMSIZE(EvmExecutionEnvironment& executor,
                                EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunMSIZE(output);
}

NO_INLINE static void CallGAS(EvmExecutionEnvironment& executor,
                              EvmExecutionEnvironment::StackEntry& in_output) {
  uint256& output = executor.ModifyEntryValue(in_output);
  executor.RunGAS(output);
}

// JUMPDEST

NO_INLINE static void CallTLOAD(EvmExecutionEnvironment& executor,
                                EvmExecutionEnvironment::StackEntry& in_key,
                                EvmExecutionEnvironment::StackEntry& in_value) {
  const uint256& key = executor.GetStackEntryValue(in_key);
  uint256& value = executor.ModifyEntryValue(in_value);
  executor.RunTLOAD(key, value);
}

NO_INLINE static EvmResult<void> CallTSTORE(EvmExecutionEnvironment& executor,
                                            EvmExecutionEnvironment::StackEntry& in_key,
                                            EvmExecutionEnvironment::StackEntry& in_value) {
  const uint256& key = executor.GetStackEntryValue(in_key);
  const uint256& value = executor.GetStackEntryValue(in_value);
  return executor.RunTSTORE(key, value);
}

NO_INLINE static EvmResult<void> CallMCOPY(EvmExecutionEnvironment& executor,
                                           EvmExecutionEnvironment::StackEntry& in_dest_offset,
                                           EvmExecutionEnvironment::StackEntry& in_offset,
                                           EvmExecutionEnvironment::StackEntry& in_size) {
  const uint256& dest_offset = executor.GetStackEntryValue(in_dest_offset);
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  return executor.RunMCOPY(dest_offset, offset, size);
}

// PUSH 0-32, DUP 1-16, SWAP 1-16

NO_INLINE static EvmResult<void> CallLOG0(EvmExecutionEnvironment& executor,
                                          EvmExecutionEnvironment::StackEntry& in_offset,
                                          EvmExecutionEnvironment::StackEntry& in_size) {
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  return executor.RunLOG0(offset, size);
}

NO_INLINE static EvmResult<void> CallLOG1(EvmExecutionEnvironment& executor,
                                          EvmExecutionEnvironment::StackEntry& in_offset,
                                          EvmExecutionEnvironment::StackEntry& in_size,
                                          EvmExecutionEnvironment::StackEntry& in_topic1) {
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  const uint256& topic1 = executor.GetStackEntryValue(in_topic1);
  return executor.RunLOG1(offset, size, topic1);
}

NO_INLINE static EvmResult<void> CallLOG2(EvmExecutionEnvironment& executor,
                                          EvmExecutionEnvironment::StackEntry& in_offset,
                                          EvmExecutionEnvironment::StackEntry& in_size,
                                          EvmExecutionEnvironment::StackEntry& in_topic1,
                                          EvmExecutionEnvironment::StackEntry& in_topic2) {
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  const uint256& topic1 = executor.GetStackEntryValue(in_topic1);
  const uint256& topic2 = executor.GetStackEntryValue(in_topic2);
  return executor.RunLOG2(offset, size, topic1, topic2);
}

NO_INLINE static EvmResult<void> CallLOG3(EvmExecutionEnvironment& executor,
                                          EvmExecutionEnvironment::StackEntry& in_offset,
                                          EvmExecutionEnvironment::StackEntry& in_size,
                                          EvmExecutionEnvironment::StackEntry& in_topic1,
                                          EvmExecutionEnvironment::StackEntry& in_topic2,
                                          EvmExecutionEnvironment::StackEntry& in_topic3) {
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  const uint256& topic1 = executor.GetStackEntryValue(in_topic1);
  const uint256& topic2 = executor.GetStackEntryValue(in_topic2);
  const uint256& topic3 = executor.GetStackEntryValue(in_topic3);
  return executor.RunLOG3(offset, size, topic1, topic2, topic3);
}

NO_INLINE static EvmResult<void> CallLOG4(EvmExecutionEnvironment& executor,
                                          EvmExecutionEnvironment::StackEntry& in_offset,
                                          EvmExecutionEnvironment::StackEntry& in_size,
                                          EvmExecutionEnvironment::StackEntry& in_topic1,
                                          EvmExecutionEnvironment::StackEntry& in_topic2,
                                          EvmExecutionEnvironment::StackEntry& in_topic3,
                                          EvmExecutionEnvironment::StackEntry& in_topic4) {
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  const uint256& topic1 = executor.GetStackEntryValue(in_topic1);
  const uint256& topic2 = executor.GetStackEntryValue(in_topic2);
  const uint256& topic3 = executor.GetStackEntryValue(in_topic3);
  const uint256& topic4 = executor.GetStackEntryValue(in_topic4);
  return executor.RunLOG4(offset, size, topic1, topic2, topic3, topic4);
}

NO_INLINE static EvmResult<void> CallCREATE(EvmExecutionEnvironment& executor,
                                            EvmExecutionEnvironment::StackEntry& in_value,
                                            EvmExecutionEnvironment::StackEntry& in_offset,
                                            EvmExecutionEnvironment::StackEntry& in_size,
                                            EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& value = executor.GetStackEntryValue(in_value);
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  uint256& output = executor.ModifyEntryValue(in_output);
  return executor.RunCREATE(value, offset, size, output);
}

NO_INLINE static EvmResult<void> CallCALL(EvmExecutionEnvironment& executor,
                                          EvmExecutionEnvironment::StackEntry& in_gas,
                                          EvmExecutionEnvironment::StackEntry& in_address,
                                          EvmExecutionEnvironment::StackEntry& in_value,
                                          EvmExecutionEnvironment::StackEntry& in_args_offset,
                                          EvmExecutionEnvironment::StackEntry& in_args_size,
                                          EvmExecutionEnvironment::StackEntry& in_return_offset,
                                          EvmExecutionEnvironment::StackEntry& in_return_size,
                                          EvmExecutionEnvironment::StackEntry& in_output_success) {
  const uint256& gas = executor.GetStackEntryValue(in_gas);
  const uint256& address = executor.GetStackEntryValue(in_address);
  const uint256& value = executor.GetStackEntryValue(in_value);
  const uint256& args_offset = executor.GetStackEntryValue(in_args_offset);
  const uint256& args_size = executor.GetStackEntryValue(in_args_size);
  const uint256& return_offset = executor.GetStackEntryValue(in_return_offset);
  const uint256& return_size = executor.GetStackEntryValue(in_return_size);
  uint256& output_success = executor.ModifyEntryValue(in_output_success);
  return executor.RunCALL(gas, address, value, args_offset, args_size, return_offset, return_size,
                          output_success);
}

NO_INLINE static EvmResult<void>
CallCALLCODE(EvmExecutionEnvironment& executor, EvmExecutionEnvironment::StackEntry& in_gas,
             EvmExecutionEnvironment::StackEntry& in_address,
             EvmExecutionEnvironment::StackEntry& in_value,
             EvmExecutionEnvironment::StackEntry& in_args_offset,
             EvmExecutionEnvironment::StackEntry& in_args_size,
             EvmExecutionEnvironment::StackEntry& in_return_offset,
             EvmExecutionEnvironment::StackEntry& in_return_size,
             EvmExecutionEnvironment::StackEntry& in_output_success) {
  const uint256& gas = executor.GetStackEntryValue(in_gas);
  const uint256& address = executor.GetStackEntryValue(in_address);
  const uint256& value = executor.GetStackEntryValue(in_value);
  const uint256& args_offset = executor.GetStackEntryValue(in_args_offset);
  const uint256& args_size = executor.GetStackEntryValue(in_args_size);
  const uint256& return_offset = executor.GetStackEntryValue(in_return_offset);
  const uint256& return_size = executor.GetStackEntryValue(in_return_size);
  uint256& output_success = executor.ModifyEntryValue(in_output_success);
  return executor.RunCALLCODE(gas, address, value, args_offset, args_size, return_offset,
                              return_size, output_success);
}

NO_INLINE static EvmCallFrameResult CallRETURN(EvmExecutionEnvironment& executor,
                                               EvmExecutionEnvironment::StackEntry& in_offset,
                                               EvmExecutionEnvironment::StackEntry& in_size) {
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  return executor.RunRETURN(offset, size);
}

NO_INLINE static EvmResult<void>
CallDELEGATECALL(EvmExecutionEnvironment& executor, EvmExecutionEnvironment::StackEntry& in_gas,
                 EvmExecutionEnvironment::StackEntry& in_address,
                 EvmExecutionEnvironment::StackEntry& in_args_offset,
                 EvmExecutionEnvironment::StackEntry& in_args_size,
                 EvmExecutionEnvironment::StackEntry& in_return_offset,
                 EvmExecutionEnvironment::StackEntry& in_return_size,
                 EvmExecutionEnvironment::StackEntry& in_output_success) {
  const uint256& gas = executor.GetStackEntryValue(in_gas);
  const uint256& address = executor.GetStackEntryValue(in_address);
  const uint256& args_offset = executor.GetStackEntryValue(in_args_offset);
  const uint256& args_size = executor.GetStackEntryValue(in_args_size);
  const uint256& return_offset = executor.GetStackEntryValue(in_return_offset);
  const uint256& return_size = executor.GetStackEntryValue(in_return_size);
  uint256& output_success = executor.ModifyEntryValue(in_output_success);
  return executor.RunDELEGATECALL(gas, address, args_offset, args_size, return_offset, return_size,
                                  output_success);
}

NO_INLINE static EvmResult<void> CallCREATE2(EvmExecutionEnvironment& executor,
                                             EvmExecutionEnvironment::StackEntry& in_value,
                                             EvmExecutionEnvironment::StackEntry& in_offset,
                                             EvmExecutionEnvironment::StackEntry& in_size,
                                             EvmExecutionEnvironment::StackEntry& in_salt,
                                             EvmExecutionEnvironment::StackEntry& in_output) {
  const uint256& value = executor.GetStackEntryValue(in_value);
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  const uint256& salt = executor.GetStackEntryValue(in_salt);
  uint256& output = executor.ModifyEntryValue(in_output);
  return executor.RunCREATE2(value, offset, size, salt, output);
}

NO_INLINE static EvmResult<void>
CallSTATICCALL(EvmExecutionEnvironment& executor, EvmExecutionEnvironment::StackEntry& in_gas,
               EvmExecutionEnvironment::StackEntry& in_address,
               EvmExecutionEnvironment::StackEntry& in_args_offset,
               EvmExecutionEnvironment::StackEntry& in_args_size,
               EvmExecutionEnvironment::StackEntry& in_return_offset,
               EvmExecutionEnvironment::StackEntry& in_return_size,
               EvmExecutionEnvironment::StackEntry& in_output_success) {
  const uint256& gas = executor.GetStackEntryValue(in_gas);
  const uint256& address = executor.GetStackEntryValue(in_address);
  const uint256& args_offset = executor.GetStackEntryValue(in_args_offset);
  const uint256& args_size = executor.GetStackEntryValue(in_args_size);
  const uint256& return_offset = executor.GetStackEntryValue(in_return_offset);
  const uint256& return_size = executor.GetStackEntryValue(in_return_size);
  uint256& output_success = executor.ModifyEntryValue(in_output_success);
  return executor.RunSTATICCALL(gas, address, args_offset, args_size, return_offset, return_size,
                                output_success);
}

NO_INLINE static EvmCallFrameResult CallREVERT(EvmExecutionEnvironment& executor,
                                               EvmExecutionEnvironment::StackEntry& in_offset,
                                               EvmExecutionEnvironment::StackEntry& in_size) {
  const uint256& offset = executor.GetStackEntryValue(in_offset);
  const uint256& size = executor.GetStackEntryValue(in_size);
  return executor.RunREVERT(offset, size);
}

NO_INLINE static EvmCallFrameResult
CallSELFDESTRUCT(EvmExecutionEnvironment& executor,
                 EvmExecutionEnvironment::StackEntry& in_address) {
  const uint256& address = executor.GetStackEntryValue(in_address);
  return executor.RunSELFDESTRUCT(address);
}

NO_INLINE static bool CallConsumeStaticGas(EvmExecutionEnvironment& executor,
                                           std::uint64_t gas_amount) {
  return executor.GetExecutionResourceManager().ConsumeGas(gas_amount).is_ok();
}

}  // namespace evm

namespace debug {
// Static functions that log various states of the program during execution, for debugging purposes.

NO_INLINE static void LogBlockEntry(BlockId block_id) {
  spdlog::debug("Executing Block {}", block_id);
}

NO_INLINE static void LogProgramTerminationBlockEntry(std::uint32_t status_code) {
  spdlog::debug("Executing program termination Block with status {}",
                static_cast<EvmExecutionStatus>(status_code));
}
}  // namespace debug

namespace tracer {

// Prism programs do not have a single continuous stack it can share for the purpose of op tracing.
// Therefore, we instead manage a number of pointers (whose memory locations are statically
// determined) that we can use to provide a tracer with a "view" of "StackEntry"s that correspond to
// an EVM op input and output in the current program. These pointer values are then assigned in
// runtime to a memory address known by Prism.

// Since we can have multiple inputs to an Op, we manage these via a statically allocated array,
// whose underlying data won't move in runtime.
static std::array<const EvmExecutionEnvironment::StackEntry*, PreOpTraceInput::kMaxNumOpInputs>
    op_inputs_pointer_storage;

// Since we can have only a single output from an Op, we manage these via a statically allocated
// unique pointer, whose underlying data won't move in runtime.
static std::unique_ptr<EvmExecutionEnvironment::StackEntry*> op_output_pointer_storage =
    std::make_unique<EvmExecutionEnvironment::StackEntry*>(nullptr);

NO_INLINE static void PreOpTrace(ExecutionTracer& execution_tracer,
                                 EvmExecutionEnvironment& execution_environment, EVMOpCode op_code,
                                 ProgramCounter pc) {
  PreOpTraceInput pre_op_trace;
  pre_op_trace.next_opcode = op_code;
  pre_op_trace.program_counter = pc;
  pre_op_trace.op_inputs = tracer::op_inputs_pointer_storage;

  // The assembler consumes the current's op static gas before tracing the op. Therefore we need to
  // add this op's static gas to match the tracer's assumption.
  pre_op_trace.gas_remaining =
      execution_environment.GetExecutionResourceManager().GetGasRemaining();

  execution_tracer.PrismPreOp(execution_environment, pre_op_trace);
}

NO_INLINE static void PostOpTrace(ExecutionTracer& execution_tracer,
                                  EvmExecutionEnvironment& execution_environment) {
  PostOpTraceOutput post_op_trace;
  post_op_trace.op_output = *tracer::op_output_pointer_storage;

  execution_tracer.PrismPostOp(execution_environment, post_op_trace);
}
}  // namespace tracer

}  // namespace somnia::prism::assembler