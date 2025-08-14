#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/ops.h"
#include "somnia/lib/optional.h"
#include "somnia/lib/traits.h"
#include "somnia/prism/block.h"

namespace somnia::prism {

using BlockId = std::size_t;
using SSAValueId = std::size_t;
using SSAOpId = std::size_t;
using AnalysedValueId = std::size_t;
using AnalysedOpId = std::size_t;
static constexpr std::size_t kEvmWordSize = 32;

// At the SSA stage we keep track of many characteristics of each stack
// elements to inform various compile time optimisations. These include:
//  - Statically computing arithmetics on constant values
//  - Removing rendundant ops (usually arithmetics, swaps, or dups)
//  - Allocating fixed stack location for values to eliminate any in-block value movements.
//  - Bounding the maximum size for each stack value.
struct SSAValue {
  static SSAValue CreateConstant(SSAValueId id, SSAOpId creating_op, uint256 const_value,
                                 std::size_t size = kEvmWordSize) {
    SSAValue value;
    value.id = id;
    value.constant.emplace(const_value);
    value.max_size_bound = size;
    value.GetLifetime().SetCreation(creating_op);
    return value;
  }

  static SSAValue CreateVariable(SSAValueId id, SSAOpId creating_op,
                                 std::size_t size = kEvmWordSize) {
    SSAValue value;
    value.id = id;
    value.max_size_bound = size;
    value.GetLifetime().SetCreation(creating_op);
    return value;
  }

  static SSAValue CreateStackLocationValue(std::size_t stack_location_index) {
    SSAValue value;
    value.output_stack_index = stack_location_index;
    return value;
  }

  struct Constant {
    uint256 value;
  };

  struct Lifetime {
    struct Creation {
      SSAOpId time = 0;
    };

    struct Consumption {
      EVMOpCode op;
      std::size_t index;
      SSAOpId time;
    };

    void Join(const Lifetime& other) {
      creation.time = std::min(creation.time, other.creation.time);
      if (IsOutlivedBy(other)) {
        consumption = other.consumption;
      }
    }

    void SetCreation(SSAOpId creation_time) {
      creation.time = creation_time;
    }

    void SetConsumption(EVMOpCode op, std::size_t input_index, SSAOpId consumption_time) {
      consumption.emplace(op, input_index, consumption_time);
    }

    bool IsConsumed() const {
      return consumption.has_value();
    }

    EVMOpCode GetConsumingOp() const {
      RELEASE_ASSERT(IsConsumed());
      return consumption->op;
    }

    std::size_t GetConsumingOpInputIndex() const {
      RELEASE_ASSERT(IsConsumed());
      return consumption->index;
    }

    SSAOpId GetConsumptionTime() const {
      RELEASE_ASSERT(IsConsumed());
      return consumption->time;
    }

    SSAOpId GetCreationTime() const {
      return creation.time;
    }

    bool IsOutlivedBy(const Lifetime& other) const {
      if (!consumption) {
        return false;
      }

      if (!other.consumption) {
        return true;
      }

      return this->consumption->time < other.consumption->time;
    }

  private:
    Creation creation;
    Optional<Consumption> consumption;
  };

  bool IsConstant() const {
    return constant.has_value();
  }

  uint256 GetConstantValue() const {
    RELEASE_ASSERT(IsConstant());
    return constant->value;
  }

  const Lifetime& GetLifetime() const {
    return lifetime;
  }

  Lifetime& GetLifetime() {
    return lifetime;
  }

  SSAValueId id;

  // Whether the value is used or consumed by an op.
  bool is_input_for_op = false;

  // Whether the value is an input to the current block.
  bool is_input_for_block = false;

  // Whether the value is an output of the current block.
  bool is_output_by_block = false;

  // This is optinally set when the value is output by this block.
  // Index 0 is furthest from the final stack pointer.
  Optional<std::size_t> output_stack_index;
  bool is_consumed_before_replaced = false;

  // The maximum size of this value in number of bytes.
  std::size_t max_size_bound = kEvmWordSize;

  // If true, the StackEntry at runtime is definitely not a lazy hash.
  bool definitely_not_lazy_hash = false;

  template <typename Output>
  auto FormatTo(Output output) const {
    output = fmt::format_to(output, "{}", id);
    if (is_output_by_block) {
      output = fmt::format_to(output, "*");
    }
    if (is_consumed_before_replaced) {
      output = fmt::format_to(output, "'");
    }
    if (IsConstant()) {
      output =
          fmt::format_to(output, "({})",
                         max_size_bound > 8 ? GetConstantValue().ToHexString()
                                            : IntegralToHex(GetConstantValue().To64BitUnsafe()));
    }
    if (GetLifetime().IsConsumed()) {
      output = fmt::format_to(output, "[{}]", GetLifetime().GetConsumptionTime());
    }
    return output;
  }

private:
  // This is optinally set when the stack value is constant.
  Optional<Constant> constant;

  // Denotes the lifetime of tjhe SSAValue, including its creation and consumption times.
  Lifetime lifetime;
};

struct AnalysedValue {
  static AnalysedValue FromSSAValue(const SSAValue& ssa_value) {
    AnalysedValue value;
    value.id = ssa_value.id;
    value.stack_offset = *ssa_value.output_stack_index;
    value.max_size_bound = ssa_value.max_size_bound;
    value.is_produced_and_consumed_within_block =
        !ssa_value.is_input_for_block && !ssa_value.is_output_by_block;
    value.is_output = ssa_value.is_output_by_block;
    value.definitely_not_lazy_hash = ssa_value.definitely_not_lazy_hash;
    if (ssa_value.IsConstant()) {
      value.constant = ssa_value.GetConstantValue();
    }
    return value;
  }

  bool IsSameStackSlot(const AnalysedValue& other) const {
    return (is_produced_and_consumed_within_block == other.is_produced_and_consumed_within_block) &&
        stack_offset == other.stack_offset;
  }

  AnalysedValueId id;
  std::size_t stack_offset;
  std::size_t max_size_bound;
  bool is_produced_and_consumed_within_block = false;
  bool is_output = true;
  bool definitely_not_lazy_hash = false;
  Optional<uint256> constant;

  template <typename Output>
  auto FormatTo(Output output) const {
    output = fmt::format_to(output, "{}.{}", id, stack_offset);
    if (constant) {
      output = fmt::format_to(output, "({})", constant->ToHexString());
    }
    if (is_output) {
      output = fmt::format_to(output, "*");
    }
    return output;
  }
};

// EvmStackBoundCheck indicates the upper bounds on the number of stack entries expected to be
// popped from and pushed to the EVM stack. This is used to check for EVM stack out of bounds errors
// in runtime.
struct EvmStackBoundCheck {
  std::int64_t minimum_stack_required = 0;
  std::int64_t maximum_stack_addition = 0;
};

struct AnalysedEVMOp {
  EVMOpCode op_code;
  ProgramCounter pc;
  std::uint64_t static_gas_to_consume_this_op = 0;
  Optional<EvmStackBoundCheck> stack_bound_check;
  std::vector<AnalysedValue> inputs;
  Optional<AnalysedValue> output;

  template <typename Output>
  auto FormatTo(Output out) const {
    if (output) {
      out = fmt::format_to(out, "{}", *output);
    } else {
      out = fmt::format_to(out, "_");
    }
    return fmt::format_to(out, " <- {}:{}{}", pc, op_code, inputs);
  }
};

struct AnalysedMoveOp {
  std::size_t from_stack_location;
  std::size_t to_stack_location;

  template <typename Output>
  auto FormatTo(Output out) const {
    return fmt::format_to(out, "_ <- MOVE[{} -> {}]", from_stack_location, to_stack_location);
  }
};

struct AnalysedSwapOp {
  std::size_t first_stack_location;
  std::size_t second_stack_location;

  template <typename Output>
  auto FormatTo(Output out) const {
    return fmt::format_to(out, "_ <- SWAP[{} <-> {}]", first_stack_location, second_stack_location);
  }
};

using AnalysedOp = std::variant<AnalysedEVMOp, AnalysedMoveOp, AnalysedSwapOp>;

template <typename ValueType>
struct SSAOpBase {
  EVMOpCode op_code;
  ProgramCounter pc;
  SSAOpId id;
  std::vector<ValueType> inputs;
  Optional<ValueType> output;
  std::uint64_t static_gas_to_consume_this_op = 0;
  Optional<EvmStackBoundCheck> stack_bound_check;

  template <typename Output>
  auto FormatTo(Output out) const {
    out = fmt::format_to(out, "[{}] ", id);
    if (output) {
      out = fmt::format_to(out, "{}", *output);
    } else {
      out = fmt::format_to(out, "_");
    }
    return fmt::format_to(out, " <- {}{}", op_code, inputs);
  }
};

struct BlockExit {
  enum class Type { FALLTHROUGH = 0, JUMPS, TERMINATES };
  Type type = Type::FALLTHROUGH;
  std::vector<BlockId> static_jump_targets;

  template <typename Output>
  auto FormatTo(Output output) const {
    switch (type) {
    case Type::TERMINATES:
      output = fmt::format_to(output, "Terminates");
      break;
    case Type::JUMPS:
      output = fmt::format_to(output, "Jumps to {}", static_jump_targets);
      break;
    default:
    }
    return output;
  }
};

template <typename OpType>
struct SSABlockBase {
  BlockInfo info;
  BlockExit exit;
  EvmStackBoundCheck bound_check;

  std::vector<OpType> ops;
  std::size_t max_stack_height;
  bool is_jump_dest = false;

  // The amount of static gas to consume before falling through to the next block.
  std::uint64_t final_gas_consumption = 0;

  template <typename Output>
  auto FormatTo(Output output) const {
    output = fmt::format_to(output, "SSA {} ({}) | {}\n", info, max_stack_height, exit);
    for (const auto& op : ops) {
      if constexpr (traits::IsVariant<OpType>::value) {
        Match(op, [&](const auto& match_op) { output = fmt::format_to(output, "{}\n", match_op); });
      } else {
        output = fmt::format_to(output, "{}\n", op);
      }
    }
    return output;
  }
};
};  // namespace somnia::prism