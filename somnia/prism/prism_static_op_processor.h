#pragma once

#include "somnia/lib/collections.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/ops.h"
#include "somnia/prism/operations.h"
#include "somnia/prism/prism_static_analyzer_types.h"

namespace somnia::prism {

struct StaticOpProcessor {
  using UnaryOpFunctionType = std::function<uint256(const uint256&)>;
  using BinaryOpFunctionType = std::function<uint256(const uint256&, const uint256&)>;

  static bool CanStaticallyProcessOp(EVMOpCode op_code) {
    return kBinaryStaticOpFunctions.contains(op_code) || kUnaryStaticOpFunctions.contains(op_code);
  }

  static uint256
  StaticallyProcessOp(EVMOpCode op_code,
                      const std::vector<std::reference_wrapper<const SSAValue>>& input_values) {
    RELEASE_ASSERT(CanStaticallyProcessOp(op_code));
    auto op_info = OpCodeInfo::Get(op_code);
    if (op_info.num_elements_popped == 2) {
      return kBinaryStaticOpFunctions.at(op_code)(input_values[0].get().GetConstantValue(),
                                                  input_values[1].get().GetConstantValue());
    } else if (op_info.num_elements_popped == 1) {
      return kUnaryStaticOpFunctions.at(op_code)(input_values[0].get().GetConstantValue());
    }

    RELEASE_ASSERT(false && "there are no other static operations");
    return 0;
  }

  static std::size_t
  GetOpOutputMaxBoundSize(EVMOpCode op_code,
                          const std::vector<std::reference_wrapper<const SSAValue>>& input_values) {
    RELEASE_ASSERT(OpCodeInfo::Get(op_code).num_elements_added == 1);
    switch (op_code) {
    // ADD is at most twice the size of the bigger operand.
    case EVMOpCode::ADD:
      return std::min(
          std::max(input_values[0].get().max_size_bound, input_values[1].get().max_size_bound) + 1,
          kEvmWordSize);

    // SUB can always overflow.
    case EVMOpCode::SUB:
      return kEvmWordSize;

    // TODO these can be narrowed down from input sizes.
    case EVMOpCode::MUL:
    case EVMOpCode::DIV:
    case EVMOpCode::EXP:
      return kEvmWordSize;

    // MOD maximum output size is the size of the denominator.
    case EVMOpCode::MOD:
    case EVMOpCode::SMOD:
      return input_values[1].get().max_size_bound;

    // These ops return a uint64 number.
    case EVMOpCode::CALLDATASIZE:
    case EVMOpCode::CODESIZE:
    case EVMOpCode::RETURNDATASIZE:
    case EVMOpCode::TIMESTAMP:
    case EVMOpCode::NUMBER:
    case EVMOpCode::CHAINID:
    case EVMOpCode::PC:
    case EVMOpCode::MSIZE:
      return 8;

    // All conditionals return 0 or 1.
    case EVMOpCode::LT:
    case EVMOpCode::GT:
    case EVMOpCode::SLT:
    case EVMOpCode::SGT:
    case EVMOpCode::EQ:
    case EVMOpCode::ISZERO:
      return 1;

    // BYTE returns a single byte.
    case EVMOpCode::BYTE:
      return 1;

    // All call ops return 0 or 1.
    case EVMOpCode::CALL:
    case EVMOpCode::CALLCODE:
    case EVMOpCode::DELEGATECALL:
    case EVMOpCode::STATICCALL:
      return 1;

    // All create ops return the contract address.
    case EVMOpCode::CREATE:
    case EVMOpCode::CREATE2:
      return 20;

    default:
      return kEvmWordSize;
    }

    return kEvmWordSize;
  }

private:
  inline static UnorderedMap<EVMOpCode, UnaryOpFunctionType> kUnaryStaticOpFunctions = {
      {EVMOpCode::ISZERO, [](const uint256& a) -> uint256 {
         uint256 output;
         RUN_ISZERO(a, output);
         return output;
       }}};

  inline static UnorderedMap<EVMOpCode, BinaryOpFunctionType> kBinaryStaticOpFunctions = {
      {EVMOpCode::ADD,
       [](const uint256& a, const uint256& b) -> uint256 {
         uint256 output;
         RUN_ADD(a, b, output);
         return output;
       }},
      {EVMOpCode::SUB,
       [](const uint256& a, const uint256& b) -> uint256 {
         uint256 output;
         RUN_SUB(a, b, output);
         return output;
       }},
      {EVMOpCode::MUL,
       [](const uint256& a, const uint256& b) -> uint256 {
         uint256 output;
         RUN_MUL(a, b, output);
         return output;
       }},
      {EVMOpCode::EQ,
       [](const uint256& a, const uint256& b) -> uint256 {
         uint256 output;
         RUN_EQ(a, b, output);
         return output;
       }},
      {EVMOpCode::AND,
       [](const uint256& a, const uint256& b) -> uint256 {
         uint256 output;
         RUN_AND(a, b, output);
         return output;
       }},
      {EVMOpCode::OR,
       [](const uint256& a, const uint256& b) -> uint256 {
         uint256 output;
         RUN_OR(a, b, output);
         return output;
       }},
      {EVMOpCode::SHL,
       [](const uint256& a, const uint256& b) -> uint256 {
         uint256 output;
         RUN_SHL(a, b, output);
         return output;
       }},
      {EVMOpCode::SLT,
       [](const uint256& a, const uint256& b) -> uint256 {
         uint256 output;
         RUN_SLT(a, b, output);
         return output;
       }},
      {EVMOpCode::EQ, [](const uint256& a, const uint256& b) -> uint256 {
         uint256 output;
         RUN_EQ(a, b, output);
         return output;
       }}};
};
};  // namespace somnia::prism