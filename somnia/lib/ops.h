#pragma once

#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include <optional>
#include <ostream>
#include <string>
#include <unordered_map>

namespace somnia {
using ProgramCounter = std::uint32_t;

enum class EVMOpCode : std::uint8_t {
  STOP = 0x00,
  ADD = 0x01,
  MUL = 0x02,
  SUB = 0x03,
  DIV = 0x04,
  SDIV = 0x05,
  MOD = 0x06,
  SMOD = 0x07,
  ADDMOD = 0x08,
  MULMOD = 0x09,
  EXP = 0x0a,
  SIGNEXTEND = 0x0b,

  LT = 0x10,
  GT = 0x11,
  SLT = 0x12,
  SGT = 0x13,
  EQ = 0x14,
  ISZERO = 0x15,
  AND = 0x16,
  OR = 0x17,
  XOR = 0x18,
  NOT = 0x19,
  BYTE = 0x1a,
  SHL = 0x1b,
  SHR = 0x1c,
  SAR = 0x1d,

  KECCAK256 = 0x20,

  ADDRESS = 0x30,
  BALANCE = 0x31,
  ORIGIN = 0x32,
  CALLER = 0x33,
  CALLVALUE = 0x34,
  CALLDATALOAD = 0x35,
  CALLDATASIZE = 0x36,
  CALLDATACOPY = 0x37,
  CODESIZE = 0x38,
  CODECOPY = 0x39,
  GASPRICE = 0x3a,
  EXTCODESIZE = 0x3b,
  EXTCODECOPY = 0x3c,
  RETURNDATASIZE = 0x3d,
  RETURNDATACOPY = 0x3e,
  EXTCODEHASH = 0x3f,

  BLOCKHASH = 0x40,
  COINBASE = 0x41,
  TIMESTAMP = 0x42,
  NUMBER = 0x43,
  PREVRANDAO = 0x44,
  GASLIMIT = 0x45,
  CHAINID = 0x46,
  SELFBALANCE = 0x47,
  BASEFEE = 0x48,
  BLOBHASH = 0x49,
  BLOBBASEFEE = 0x4a,

  POP = 0x50,
  MLOAD = 0x51,
  MSTORE = 0x52,
  MSTORE8 = 0x53,
  SLOAD = 0x54,
  SSTORE = 0x55,
  JUMP = 0x56,
  JUMPI = 0x57,
  PC = 0x58,
  MSIZE = 0x59,
  GAS = 0x5a,
  JUMPDEST = 0x5b,
  TLOAD = 0x5c,
  TSTORE = 0x5d,
  MCOPY = 0x5e,

  PUSH0 = 0x5f,
  PUSH1 = 0x60,
  PUSH2 = 0x61,
  PUSH3 = 0x62,
  PUSH4 = 0x63,
  PUSH5 = 0x64,
  PUSH6 = 0x65,
  PUSH7 = 0x66,
  PUSH8 = 0x67,
  PUSH9 = 0x68,
  PUSH10 = 0x69,
  PUSH11 = 0x6a,
  PUSH12 = 0x6b,
  PUSH13 = 0x6c,
  PUSH14 = 0x6d,
  PUSH15 = 0x6e,
  PUSH16 = 0x6f,
  PUSH17 = 0x70,
  PUSH18 = 0x71,
  PUSH19 = 0x72,
  PUSH20 = 0x73,
  PUSH21 = 0x74,
  PUSH22 = 0x75,
  PUSH23 = 0x76,
  PUSH24 = 0x77,
  PUSH25 = 0x78,
  PUSH26 = 0x79,
  PUSH27 = 0x7a,
  PUSH28 = 0x7b,
  PUSH29 = 0x7c,
  PUSH30 = 0x7d,
  PUSH31 = 0x7e,
  PUSH32 = 0x7f,
  DUP1 = 0x80,
  DUP2 = 0x81,
  DUP3 = 0x82,
  DUP4 = 0x83,
  DUP5 = 0x84,
  DUP6 = 0x85,
  DUP7 = 0x86,
  DUP8 = 0x87,
  DUP9 = 0x88,
  DUP10 = 0x89,
  DUP11 = 0x8a,
  DUP12 = 0x8b,
  DUP13 = 0x8c,
  DUP14 = 0x8d,
  DUP15 = 0x8e,
  DUP16 = 0x8f,
  SWAP1 = 0x90,
  SWAP2 = 0x91,
  SWAP3 = 0x92,
  SWAP4 = 0x93,
  SWAP5 = 0x94,
  SWAP6 = 0x95,
  SWAP7 = 0x96,
  SWAP8 = 0x97,
  SWAP9 = 0x98,
  SWAP10 = 0x99,
  SWAP11 = 0x9a,
  SWAP12 = 0x9b,
  SWAP13 = 0x9c,
  SWAP14 = 0x9d,
  SWAP15 = 0x9e,
  SWAP16 = 0x9f,
  LOG0 = 0xa0,
  LOG1 = 0xa1,
  LOG2 = 0xa2,
  LOG3 = 0xa3,
  LOG4 = 0xa4,

  CREATE = 0xf0,
  CALL = 0xf1,
  CALLCODE = 0xf2,
  RETURN = 0xf3,
  DELEGATECALL = 0xf4,
  CREATE2 = 0xf5,

  STATICCALL = 0xfa,

  REVERT = 0xfd,
  INVALID = 0xfe,
  SELFDESTRUCT = 0xff
};

inline constexpr bool IsPush(EVMOpCode op_code) {
  return op_code >= EVMOpCode::PUSH0 && op_code <= EVMOpCode::PUSH32;
}

inline constexpr std::size_t PushIndex(EVMOpCode op_code) {
  RELEASE_ASSERT(IsPush(op_code));
  return static_cast<std::size_t>(op_code) - static_cast<std::size_t>(EVMOpCode::PUSH0);
}

inline constexpr bool IsSwap(EVMOpCode op_code) {
  return op_code >= EVMOpCode::SWAP1 && op_code <= EVMOpCode::SWAP16;
}

inline constexpr std::size_t SwapIndex(EVMOpCode op_code) {
  RELEASE_ASSERT(IsSwap(op_code));
  return 1 + static_cast<std::size_t>(op_code) - static_cast<std::size_t>(EVMOpCode::SWAP1);
}

inline constexpr bool IsDup(EVMOpCode op_code) {
  return op_code >= EVMOpCode::DUP1 && op_code <= EVMOpCode::DUP16;
}

inline constexpr std::size_t DupIndex(EVMOpCode op_code) {
  RELEASE_ASSERT(IsDup(op_code));
  return 1 + static_cast<std::size_t>(op_code) - static_cast<std::size_t>(EVMOpCode::DUP1);
}

inline constexpr bool IsLog(EVMOpCode op_code) {
  return op_code >= EVMOpCode::LOG0 && op_code <= EVMOpCode::LOG4;
}

inline constexpr std::size_t LogCount(EVMOpCode op_code) {
  RELEASE_ASSERT(IsLog(op_code));
  return static_cast<std::size_t>(op_code) - static_cast<std::size_t>(EVMOpCode::LOG0);
}
struct OpCodeInfo {
  std::size_t num_elements_popped = 0;
  std::size_t num_elements_added = 0;
  std::uint64_t static_gas = 0;
  bool is_known_op = true;

  static constexpr OpCodeInfo Get(EVMOpCode op_code) {
    constexpr std::array<OpCodeInfo, 256> kOpCodeInfos = []() consteval {
      std::array<OpCodeInfo, 256> op_code_array = {};
      for (auto& info : op_code_array) {
        info.is_known_op = false;
      }
      op_code_array[static_cast<std::size_t>(EVMOpCode::STOP)] = OpCodeInfo{0, 0, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::ADD)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::MUL)] = OpCodeInfo{2, 1, 5};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SUB)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::DIV)] = OpCodeInfo{2, 1, 5};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SDIV)] = OpCodeInfo{2, 1, 5};
      op_code_array[static_cast<std::size_t>(EVMOpCode::MOD)] = OpCodeInfo{2, 1, 5};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SMOD)] = OpCodeInfo{2, 1, 5};
      op_code_array[static_cast<std::size_t>(EVMOpCode::ADDMOD)] = OpCodeInfo{3, 1, 8};
      op_code_array[static_cast<std::size_t>(EVMOpCode::MULMOD)] = OpCodeInfo{3, 1, 8};
      op_code_array[static_cast<std::size_t>(EVMOpCode::EXP)] = OpCodeInfo{2, 1, 10};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SIGNEXTEND)] = OpCodeInfo{2, 1, 5};
      op_code_array[static_cast<std::size_t>(EVMOpCode::LT)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::GT)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SLT)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SGT)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::EQ)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::ISZERO)] = OpCodeInfo{1, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::AND)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::OR)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::XOR)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::NOT)] = OpCodeInfo{1, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::BYTE)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SHL)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SHR)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SAR)] = OpCodeInfo{2, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::KECCAK256)] = OpCodeInfo{2, 1, 30};
      op_code_array[static_cast<std::size_t>(EVMOpCode::ADDRESS)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::BALANCE)] = OpCodeInfo{1, 1, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::ORIGIN)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::CALLER)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::CALLVALUE)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::CALLDATALOAD)] = OpCodeInfo{1, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::CALLDATASIZE)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::CALLDATACOPY)] = OpCodeInfo{3, 0, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::CODESIZE)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::CODECOPY)] = OpCodeInfo{3, 0, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::GASPRICE)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::EXTCODESIZE)] = OpCodeInfo{1, 1, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::EXTCODECOPY)] = OpCodeInfo{4, 0, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::RETURNDATASIZE)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::RETURNDATACOPY)] = OpCodeInfo{3, 0, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::EXTCODEHASH)] = OpCodeInfo{1, 1, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::BLOCKHASH)] = OpCodeInfo{1, 1, 20};
      op_code_array[static_cast<std::size_t>(EVMOpCode::COINBASE)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::TIMESTAMP)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::NUMBER)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::PREVRANDAO)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::GASLIMIT)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::CHAINID)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SELFBALANCE)] = OpCodeInfo{0, 1, 5};
      op_code_array[static_cast<std::size_t>(EVMOpCode::BASEFEE)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::BLOBHASH)] = OpCodeInfo{1, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::BLOBBASEFEE)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::POP)] = OpCodeInfo{1, 0, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::MLOAD)] = OpCodeInfo{1, 1, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::MSTORE)] = OpCodeInfo{2, 0, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::MSTORE8)] = OpCodeInfo{2, 0, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SLOAD)] = OpCodeInfo{1, 1, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SSTORE)] = OpCodeInfo{2, 0, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::JUMP)] = OpCodeInfo{1, 0, 8};
      op_code_array[static_cast<std::size_t>(EVMOpCode::JUMPI)] = OpCodeInfo{2, 0, 10};
      op_code_array[static_cast<std::size_t>(EVMOpCode::PC)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::MSIZE)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::GAS)] = OpCodeInfo{0, 1, 2};
      op_code_array[static_cast<std::size_t>(EVMOpCode::JUMPDEST)] = OpCodeInfo{0, 0, 1};
      op_code_array[static_cast<std::size_t>(EVMOpCode::TLOAD)] = OpCodeInfo{1, 1, 100};
      op_code_array[static_cast<std::size_t>(EVMOpCode::TSTORE)] = OpCodeInfo{2, 0, 100};
      op_code_array[static_cast<std::size_t>(EVMOpCode::MCOPY)] = OpCodeInfo{3, 0, 3};
      op_code_array[static_cast<std::size_t>(EVMOpCode::LOG0)] = OpCodeInfo{2, 0, 375};
      op_code_array[static_cast<std::size_t>(EVMOpCode::LOG1)] = OpCodeInfo{3, 0, 750};
      op_code_array[static_cast<std::size_t>(EVMOpCode::LOG2)] = OpCodeInfo{4, 0, 1125};
      op_code_array[static_cast<std::size_t>(EVMOpCode::LOG3)] = OpCodeInfo{5, 0, 1500};
      op_code_array[static_cast<std::size_t>(EVMOpCode::LOG4)] = OpCodeInfo{6, 0, 1875};
      op_code_array[static_cast<std::size_t>(EVMOpCode::CREATE)] = OpCodeInfo{3, 1, 32000};
      op_code_array[static_cast<std::size_t>(EVMOpCode::CALL)] = OpCodeInfo{7, 1, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::CALLCODE)] = OpCodeInfo{7, 1, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::RETURN)] = OpCodeInfo{2, 0, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::DELEGATECALL)] = OpCodeInfo{6, 1, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::CREATE2)] = OpCodeInfo{4, 1, 32000};
      op_code_array[static_cast<std::size_t>(EVMOpCode::STATICCALL)] = OpCodeInfo{6, 1, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::REVERT)] = OpCodeInfo{2, 0, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::INVALID)] = OpCodeInfo{0, 0, 0};
      op_code_array[static_cast<std::size_t>(EVMOpCode::SELFDESTRUCT)] = OpCodeInfo{1, 0, 5000};
      return op_code_array;
    }();

    if (IsPush(op_code)) {
      if (op_code == EVMOpCode::PUSH0) {
        return OpCodeInfo{0, 1, 2};
      } else {
        return OpCodeInfo{0, 1, 3};
      }
    }
    if (IsDup(op_code)) {
      return OpCodeInfo{DupIndex(op_code), DupIndex(op_code) + 1, 3};
    }
    if (IsSwap(op_code)) {
      return OpCodeInfo{SwapIndex(op_code) + 1, SwapIndex(op_code) + 1, 3};
    }
    return kOpCodeInfos[static_cast<std::size_t>(op_code)];
  }
};

inline constexpr bool IsTerminatingOp(EVMOpCode op_code) {
  return op_code == EVMOpCode::RETURN || op_code == EVMOpCode::STOP ||
      op_code == EVMOpCode::INVALID || op_code == EVMOpCode::JUMP || op_code == EVMOpCode::JUMPI ||
      op_code == EVMOpCode::SELFDESTRUCT || op_code == EVMOpCode::REVERT;
}

inline constexpr bool OpStopsExecution(EVMOpCode op_code) {
  return op_code == EVMOpCode::RETURN || op_code == EVMOpCode::STOP ||
      op_code == EVMOpCode::INVALID || op_code == EVMOpCode::SELFDESTRUCT ||
      op_code == EVMOpCode::REVERT;
}

inline constexpr bool IsCallOp(EVMOpCode op_code) {
  return op_code == EVMOpCode::CALL || op_code == EVMOpCode::STATICCALL ||
      op_code == EVMOpCode::DELEGATECALL || op_code == EVMOpCode::CALLCODE;
}

inline constexpr bool IsCreateContractOp(EVMOpCode op_code) {
  return op_code == EVMOpCode::CREATE || op_code == EVMOpCode::CREATE2;
}

inline constexpr bool IsJumpOp(EVMOpCode op_code) {
  return op_code == EVMOpCode::JUMP || op_code == EVMOpCode::JUMPI;
}

// These are ops which relies on the EVM's gas value for correctness.
inline constexpr bool OpRequiresLatestGas(EVMOpCode op_code) {
  return OpStopsExecution(op_code) || IsCallOp(op_code) || IsCreateContractOp(op_code) ||
      op_code == EVMOpCode::GAS;
}

// These are ops which requres a write to the Ice database in its implementation.
inline constexpr bool OpWritesToIce(EVMOpCode op_code) {
  return op_code == EVMOpCode::SSTORE || op_code == EVMOpCode::CALL || op_code == EVMOpCode::CREATE;
}

struct EVMOp {
  ProgramCounter pc;
  EVMOpCode op_code;
  Optional<uint256> pushed_value;
  bool is_artificial_op = false;

  OpCodeInfo GetOpCodeInfo() const {
    return OpCodeInfo::Get(op_code);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "Op({}, {}, {})", pc, op_code,
                          pushed_value ? pushed_value->ToHexString() : "none");
  }
};

// EVM bytecode can only jump to JUMPDEST operations, which is the byte 0x5B. However, you cannot
// jump to the payload of a PUSH operation, and one of the bytes of a payload of a PUSH could be
// 0x5B.
//
// This means you can't simply check if the target of a jump is 0x5B. You have to calculate which
// bytes are part of a PUSH payload, requiring a linear scan through the bytecode.
//
// This is an optimised function to calculate the valid jump destinations. It uses AVX2 intrinsics
// to speed it up. `valid_jumpdest_bitset` will have a bit set at index X iff it is valid to jump
// to operation X.
//
// The algorithm in the implementation is as follows:
//
// 1. Create a bitset of all bytes in bytecode which are between PUSH1 and PUSH32 inclusive.
// 2. Iterate through the set bits in this bitset to calculate which indices in `bytecode`
//    represent valid code (i.e. are not part of a PUSH payload), and place this into a new
//    buffer, `is_code`.
// 3. Linearly scan through the code to find all bytes equal to 0x5B where `is_code` is true.
//
// These steps are split out in this way to reduce the pipeline stalls (by making predictable
// branches).
//
// It can process bytecode in around 7 operations per nanosecond.
//
inline void CalculateValidJumpDestinationsForBytecode(ByteSpanConst bytecode,
                                                      Bitset& valid_jumpdest_bitset) {
  if (UNLIKELY(bytecode.empty())) {
    valid_jumpdest_bitset.ResizeUninitialised(0);
    return;
  }

  // First collect a bitset of which ops are PUSHes, including any PUSH payload bytes which so
  // happen to be a PUSH opcode value.
  static thread_local Bitset push_bytes_bitset;
  push_bytes_bitset.ResizeUninitialised(bytecode.size());

  // Set the last cell to zero before writing into the bitset, so that the overflow ops only need to
  // write the set bits (instead of every bit).
  push_bytes_bitset.GetCellData().back() = 0;

  // Run all chunks of 32 ops, finding which bytes are valid PUSH ops.
  for (std::size_t op_index = 0; op_index + 32 <= bytecode.size(); op_index += 32) {
    // Load the next 32 ops into a SIMD register.
    __m256i ops_in_lane = _mm256_lddqu_si256(reinterpret_cast<const __m256i*>(&bytecode[op_index]));

    // See which ops are a PUSH1 or higher.
    __m256i push_ops;
    {
      __m256i num_bytes_pushed = _mm256_sub_epi8(
          ops_in_lane, _mm256_set1_epi8(static_cast<std::int8_t>(EVMOpCode::PUSH0)));
      __m256i over_push0 = _mm256_cmpgt_epi8(num_bytes_pushed, _mm256_set1_epi8(0));
      __m256i under_push33 = _mm256_cmpgt_epi8(_mm256_set1_epi8(33), num_bytes_pushed);
      push_ops = _mm256_and_si256(over_push0, under_push33);
    }

    // Extract the mask into a bitset.
    std::uint32_t bitset = _mm256_movemask_epi8(push_ops);

    // And save it into push_bytes_bitset.
    memcpy(reinterpret_cast<std::uint8_t*>(push_bytes_bitset.GetCellData().data()) + (op_index / 8),
           &bitset, 4);
  }

  // Run the overflow for the PUSH ops.
  for (std::size_t op_index = 32 * (bytecode.size() / 32); op_index < bytecode.size(); op_index++) {
    std::uint8_t op_byte = bytecode[op_index];
    bool is_push_byte = op_byte >= static_cast<std::size_t>(EVMOpCode::PUSH1) &&
        op_byte <= static_cast<std::size_t>(EVMOpCode::PUSH32);
    if (UNLIKELY(is_push_byte)) {
      push_bytes_bitset.Set(op_index, true);
    }
  }

  // For each op_index, we write 0xFF into `is_code` if the op is a valid op and not a
  // PUSH payload, and 0x00 otherwise.
  //
  // Ensure `is_code` has enough space for the bytecode plus 32 bytes of padding as if the last op
  // is a PUSH32 we will end up writing 32-bytes into the end of `is_code`.
  static thread_local std::vector<std::uint8_t> is_code;
  if (is_code.size() < bytecode.size() + 32) {
    is_code.resize(bytecode.size() + 32);
  }

  // And ensure `is_code` starts with all code.
  memset(is_code.data(), 0xFF, bytecode.size());

  // Then iterate through the PUSH operations. For each PUSH, we then skip the payload bytes of
  // that push (as they are not themselves valid ops).
  std::size_t next_valid_op_index = 0;
  push_bytes_bitset.ForEachTrue([&](std::size_t op_index) {
    if (UNLIKELY(op_index < next_valid_op_index)) {
      // This op index is part of a previous PUSH payload.
      return;
    }

    // This is a valid PUSH op, which is PUSH1 or higher.
    DEBUG_ASSERT(op_index < bytecode.size());
    std::size_t num_pushed_bytes = bytecode[op_index] - static_cast<std::size_t>(EVMOpCode::PUSH0);

    // All of the next `num_pushed_bytes` after this op are not themselves ops.
    next_valid_op_index = op_index + 1 + num_pushed_bytes;

    // We then write out the next 8 bytes of `is_code`, based on the number of pushed bytes. This
    // compiles to a single `mov`, and most PUSH operations are under 8 bytes, which is why we
    // optimise for this case.
    //
    // The constants are written out into is_code in little-endian format, but the constants are
    // written in code as big-endian format, which is why they are reversed.
    static_assert(IsLittleEndian());
    static const std::array<std::uint64_t, 32> kNextEightByteValues = {
        0xFFFFFFFFFFFFFF00, 0xFFFFFFFFFFFF0000, 0xFFFFFFFFFF000000, 0xFFFFFFFF00000000,
        0xFFFFFF0000000000, 0xFFFF000000000000, 0xFF00000000000000, 0x0000000000000000,
        0x0000000000000000, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000,
        0x0000000000000000, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000,
        0x0000000000000000, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000,
        0x0000000000000000, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000,
        0x0000000000000000, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000,
        0x0000000000000000, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000,
    };
    DEBUG_ASSERT(num_pushed_bytes <= 32);
    DEBUG_ASSERT(num_pushed_bytes > 0);
    if (num_pushed_bytes > 32) {
      // Tell the compiler that num_pushed_bytes is <= 32.
      UNREACHABLE
    }

    // And write in the next eight bytes.
    memcpy(&is_code[op_index + 1], &kNextEightByteValues[num_pushed_bytes - 1], 8);

    // Then deal with any remaining bytes which need to be set.
    if (UNLIKELY(num_pushed_bytes > 8)) {
      memset(&is_code[op_index + 1], 0, num_pushed_bytes);
    }
  });

  // Then use the `is_code` to update the valid JUMPDEST ops in valid_jumpdest_bitset.
  valid_jumpdest_bitset.ResizeUninitialised(bytecode.size());

  // Set the last cell to zero before writing into the bitset, so that the overflow ops only need to
  // write the set bits (instead of every bit).
  valid_jumpdest_bitset.GetCellData().back() = 0;

  // Then run the chunks of 32 bytes.
  for (std::size_t op_index = 0; op_index + 32 <= bytecode.size(); op_index += 32) {
    // Load the next 32 ops into a SIMD register.
    __m256i ops_in_lane = _mm256_lddqu_si256(reinterpret_cast<const __m256i*>(&bytecode[op_index]));

    // And load the mask from is_code.
    __m256i ops_are_code = _mm256_lddqu_si256(reinterpret_cast<const __m256i*>(&is_code[op_index]));

    // Then see which ops are a JUMPDEST. Each byte will contain a 0 or 0xFF depending on if it
    // is a JUMPDEST.
    __m256i jumpdest_mask = _mm256_cmpeq_epi8(
        ops_in_lane, _mm256_set1_epi8(static_cast<std::int8_t>(EVMOpCode::JUMPDEST)));

    // And AND that with ops_are_code, as we can only jump to JUMPDEST ops which are code.
    jumpdest_mask = _mm256_and_si256(jumpdest_mask, ops_are_code);

    // Extract the mask into a bitset.
    std::uint32_t bitset = _mm256_movemask_epi8(jumpdest_mask);

    // And save it into push_bytes_bitset.
    memcpy(reinterpret_cast<std::uint8_t*>(valid_jumpdest_bitset.GetCellData().data()) +
               (op_index / 8),
           &bitset, 4);
  }

  // Then run the overflow for the JUMPDEST.
  for (std::size_t op_index = 32 * (bytecode.size() / 32); op_index < bytecode.size(); op_index++) {
    auto op = static_cast<EVMOpCode>(bytecode[op_index]);
    bool op_is_code = is_code[op_index] != 0;
    if (UNLIKELY(op_is_code && (op == EVMOpCode::JUMPDEST))) {
      valid_jumpdest_bitset.Set(op_index, true);
    }
  }

#ifndef NDEBUG
  // Naively calculate the valid jump destinations, and verify that they are correct.
  for (std::size_t op_index = 0; op_index < bytecode.size(); op_index++) {
    auto op = static_cast<EVMOpCode>(bytecode[op_index]);

    // This is code, not a PUSH operand.
    if (UNLIKELY(op == EVMOpCode::JUMPDEST)) {
      // This is therefore a valid JUMPDEST.
      RELEASE_ASSERT(valid_jumpdest_bitset.IsSet(op_index));
    } else {
      // This is therefore not a JUMPDEST.
      RELEASE_ASSERT(!valid_jumpdest_bitset.IsSet(op_index));
    }

    if (IsPush(op)) {
      // Get the number of pushed bytes.
      std::size_t num_pushed_bytes =
          bytecode[op_index] - static_cast<std::size_t>(EVMOpCode::PUSH0);

      // And verify that none of these are valid jump destinations.
      for (std::size_t i = 0; i < num_pushed_bytes && op_index + 1 + i < bytecode.size(); i++) {
        RELEASE_ASSERT(is_code[op_index + 1 + i] == 0);
        RELEASE_ASSERT(!valid_jumpdest_bitset.IsSet(op_index + 1 + i));
      }

      // And skip them.
      op_index += num_pushed_bytes;
    }
  }
#endif
}

}  // namespace somnia