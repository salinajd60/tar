#pragma once

#include "somnia/lib/collections.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/ops.h"
#include "somnia/lib/optional.h"
#include "somnia/prism/block.h"
#include "somnia/prism/prism_static_analyzer_types.h"
#include "somnia/prism/prism_static_op_processor.h"

namespace somnia::prism {
using SSAOpInternal = SSAOpBase<SSAValueId>;
using SSABlockInternal = SSABlockBase<SSAOpInternal>;

using AnalysedBlock = SSABlockBase<AnalysedOp>;

struct SSABlock {
  // The ValueTable is responsible for generating new SSAValues and mapping them to an (initially)
  // unique SSAValueId. This ensures that we maintain a unique instance of each SSAValue throughout
  // the static analysis stages.
  struct ValueTable {
    const SSAValue& GetValue(SSAValueId id) const {
      RELEASE_ASSERT(value_table.size() > id);
      return value_table.at(id).get();
    }

    SSAValue& GetValue(SSAValueId id) {
      RELEASE_ASSERT(value_table.size() > id);
      return value_table.at(id).get();
    }

    SSAValueId AddVariable(SSAOpId created_by, std::size_t size = kEvmWordSize) {
      SSAValueId next_id = value_table.size();
      std::unique_ptr<SSAValue> value =
          std::make_unique<SSAValue>(SSAValue::CreateVariable(next_id, created_by, size));
      value_storage.push_back(std::move(value));
      value_table.emplace_back(*value_storage.back());
      return next_id;
    }

    SSAValueId AddConstant(SSAOpId created_by, uint256 const_value,
                           std::size_t size = kEvmWordSize) {
      SSAValueId next_id = value_table.size();
      std::unique_ptr<SSAValue> value = std::make_unique<SSAValue>(
          SSAValue::CreateConstant(next_id, created_by, const_value, size));
      value_storage.push_back(std::move(value));
      value_table.emplace_back(*value_storage.back());
      return next_id;
    }

    void JoinDuplicateValue(SSAValueId base_value_id, SSAValueId duplicated_value_id) {
      RELEASE_ASSERT(value_table.size() > base_value_id &&
                     value_table.size() > duplicated_value_id);
      SSAValue& base_value = value_table.at(base_value_id);
      SSAValue& duplicated_value = value_table.at(duplicated_value_id);

      // Join certain properties of the duplicated values.
      base_value.is_input_for_op |= duplicated_value.is_input_for_op;
      base_value.is_output_by_block |= duplicated_value.is_output_by_block;
      if (base_value.is_output_by_block && !base_value.output_stack_index) {
        DEBUG_ASSERT(duplicated_value.output_stack_index);
        base_value.output_stack_index = duplicated_value.output_stack_index;
      }
      base_value.GetLifetime().Join(duplicated_value.GetLifetime());

      // Point the duplicate reference to the original value.
      value_table.at(duplicated_value_id) = value_table.at(base_value_id);

      // And delete the duplicate value.
      value_storage.at(duplicated_value_id).reset();
    }

    std::size_t Size() const {
      return value_table.size();
    }

    template <typename Function>
    void ForEachValue(Function&& callback) const {
      for (SSAValueId value_id = 0; value_id < value_table.size(); value_id++) {
        callback(value_id, value_table.at(value_id));
      }
    }

  private:
    std::vector<std::reference_wrapper<SSAValue>> value_table;
    std::vector<std::unique_ptr<SSAValue>> value_storage;
  };

  // The Stack class used to emulate the block's stack assignments of SSA values during analysis.
  // This class operates only in SSAValueIds.
  struct Stack {
    std::size_t Size() const {
      return data.size();
    }

    void Push(SSAValueId id) {
      data.push_back(id);
      value_to_index_mapping.emplace(id, data.size() - 1);
    }

    SSAValueId Pop() {
      SSAValueId value = data.back();
      data.pop_back();
      value_to_index_mapping.erase(value);
      return value;
    }

    SSAValueId GetDupTarget(std::size_t dup_index) {
      RELEASE_ASSERT(data.size() >= dup_index);
      return data.at(data.size() - dup_index);
    }

    std::vector<SSAValueId> Swap(std::size_t index) {
      RELEASE_ASSERT(data.size() > index);
      std::vector<SSAValueId> operands;
      operands.push_back(data.at(data.size() - 1));
      operands.push_back(data.at(data.size() - 1 - index));
      std::swap(data.at(data.size() - 1), data.at(data.size() - 1 - index));
      std::swap(value_to_index_mapping.at(operands.at(0)),
                value_to_index_mapping.at(operands.at(1)));
      return operands;
    }

    bool IsValueInStack(SSAValueId id) const {
      return value_to_index_mapping.contains(id);
    }

    std::size_t GetValueIndex(SSAValueId id) const {
      // Returns the index w.r.t. the bottom of the stack.
      RELEASE_ASSERT(IsValueInStack(id));
      return value_to_index_mapping.at(id);
    }

    SSAValueId GetValueAtIndex(std::size_t idx) const {
      // Returns the value at the stack index.
      RELEASE_ASSERT(idx < data.size());
      return data.at(idx);
    }

  private:
    std::vector<SSAValueId> data;
    UnorderedMap<SSAValueId, std::size_t> value_to_index_mapping;
  };

  template <typename Output>
  auto FormatTo(Output output) const {
    output = fmt::format_to(output, "{}\n", block);

    output = fmt::format_to(output, "Stack: ");
    for (std::size_t i = 0; i < output_stack_assignment.size(); i++) {
      if (i == block.info.num_outputs) {
        // Write stack pointer
        output = fmt::format_to(output, "| ");
      }
      output = fmt::format_to(output, "{} ", output_stack_assignment[i]);
    }
    output = fmt::format_to(output, "\n");
    return output;
  }

  SSABlockInternal block;
  ValueTable value_table;
  std::vector<SSAValueId> output_stack_assignment;
  Stack stack;
};

struct StaticallyAnalysedProgram {
  StaticallyAnalysedProgram(const std::vector<SSABlock>& ssa_blocks,
                            const UnorderedMap<std::size_t, BlockId>& block_pc_to_id)
  : block_pc_to_id{block_pc_to_id} {
    ResolveSSAValues(ssa_blocks);
  }

  const std::vector<AnalysedBlock>& GetAnalysedBlocks() const {
    return blocks;
  }

  const UnorderedMap<std::size_t, BlockId>& GetBlockProgramCounterMapping() const {
    return block_pc_to_id;
  }

private:
  void ResolveSSAValues(const std::vector<SSABlock>& ssa_blocks) {
    for (const auto& ssa_block : ssa_blocks) {
      AnalysedBlock analysed_block;
      analysed_block.info = ssa_block.block.info;
      analysed_block.exit = ssa_block.block.exit;
      analysed_block.bound_check = ssa_block.block.bound_check;
      analysed_block.max_stack_height = ssa_block.block.max_stack_height;
      analysed_block.final_gas_consumption = ssa_block.block.final_gas_consumption;
      analysed_block.is_jump_dest = ssa_block.block.is_jump_dest;

      // Resolve SSAValueIds into their respective SSAValue.
      for (const auto& internal_op : ssa_block.block.ops) {
        if (IsSwap(internal_op.op_code)) {
          RELEASE_ASSERT(internal_op.inputs.size() == 2);
          if (internal_op.op_code == EVMOpCode::SWAP1) {
            AnalysedMoveOp move_op{internal_op.inputs[0], internal_op.inputs[1]};
            analysed_block.ops.emplace_back(move_op);
          } else if (internal_op.op_code == EVMOpCode::SWAP2) {
            AnalysedSwapOp swap_op{internal_op.inputs[0], internal_op.inputs[1]};
            analysed_block.ops.emplace_back(swap_op);
          } else {
            RELEASE_ASSERT(false);
          }
          continue;
        }

        AnalysedEVMOp op;
        op.op_code = internal_op.op_code;
        op.pc = internal_op.pc;
        op.static_gas_to_consume_this_op = internal_op.static_gas_to_consume_this_op;
        op.stack_bound_check = internal_op.stack_bound_check;

        for (SSAValueId input_id : internal_op.inputs) {
          op.inputs.emplace_back(
              AnalysedValue::FromSSAValue(ssa_block.value_table.GetValue(input_id)));
        }
        if (internal_op.output) {
          op.output =
              AnalysedValue::FromSSAValue(ssa_block.value_table.GetValue(*internal_op.output));
        }
        analysed_block.ops.emplace_back(std::move(op));
      }
      blocks.emplace_back(std::move(analysed_block));
    }
  }

  UnorderedMap<std::size_t, BlockId> block_pc_to_id;
  std::vector<AnalysedBlock> blocks;
};

struct StaticAnalyzer {
  static StaticallyAnalysedProgram Analyze(const std::vector<BasicBlock>& blocks) {
    std::vector<SSABlock> ssa_blocks;
    UnorderedMap<std::size_t, BlockId> block_pc_to_id;

    for (auto& block : blocks) {
      // Perform SSA analysis.
      ssa_blocks.emplace_back(EmulateBlock(block));

      // Map block program counters to block id.
      block_pc_to_id.emplace(block.info.start_pc, block.info.block_id);
    }

    // And update each block's exit information.
    for (auto& ssa_block : ssa_blocks) {
      ResolveBlockExit(ssa_block, block_pc_to_id);
    }

    return StaticallyAnalysedProgram{ssa_blocks, block_pc_to_id};
  }

private:
  // This stage steps through each op in the basic block and emulates the runtime stack with SSA
  // values. The EVM stack state is emulated in an SSA Stack class. We keep track of statically
  // known constants and compute arithmetics ops which do not involve variables, dropping those ops
  // in the output SSABlock.
  static SSABlock EmulateBlock(const BasicBlock& block) {
    spdlog::debug("Emulating block {}", block.info.block_id);
    SSABlock ssa_block;

    SSABlockInternal& internal_block = ssa_block.block;
    internal_block.info = block.info;

    SSABlock::ValueTable& value_table = ssa_block.value_table;
    SSABlock::Stack& stack = ssa_block.stack;

    // Initialise stack with input values to the block.
    for (std::size_t i = 0; i < block.info.num_inputs; i++) {
      SSAValueId value_id = value_table.AddVariable(0);
      stack.Push(value_id);
      value_table.GetValue(value_id).is_input_for_block = true;
    }

    EvmStackBoundCheck* bound_check = &ssa_block.block.bound_check;
    std::int64_t initial_stack_height = stack.Size();

    // Iterate through all ops in the basic block and convert them to SSA form.
    SSAOpId next_op_id = 1;
    std::uint64_t running_gas_cost = 0;
    std::vector<SSAOpInternal> ssa_op_candidates;
    ssa_op_candidates.reserve(block.ops.size());
    for (auto& op : block.ops) {
      SSAOpInternal ssa_op;
      ssa_op.op_code = op.op_code;
      ssa_op.pc = op.pc;
      ssa_op.id = next_op_id++;
      auto op_info = OpCodeInfo::Get(op.op_code);

      std::int64_t current_stack_height = stack.Size();
      running_gas_cost += op_info.static_gas;

      // Update the EVM stack bounds.

      // Check the current minimum stack height requirement against the number of entries popped by
      // this op.
      bound_check->minimum_stack_required =
          std::max(bound_check->minimum_stack_required,
                   static_cast<std::int64_t>(op_info.num_elements_popped) -
                       (current_stack_height - initial_stack_height));

      std::int64_t stack_height_delta = static_cast<std::int64_t>(op_info.num_elements_added) -
          static_cast<std::int64_t>(op_info.num_elements_popped);

      // Update the current maximum stack entry additions against the number of entries added by
      // this op.
      bound_check->maximum_stack_addition =
          std::max(bound_check->maximum_stack_addition,
                   (current_stack_height - initial_stack_height) + stack_height_delta);

      if (op.op_code == EVMOpCode::JUMPDEST) {
        // Mark this block as a jump destination.
        internal_block.is_jump_dest = true;
        continue;
      }

      // SWAP is special-cased since most can immediately be statically be optimised away.
      // Apply the swap and drop this op. We may re-implement a minimum swap later on.
      if (IsSwap(op.op_code)) {
        auto operands = stack.Swap(SwapIndex(op.op_code));
        continue;
      }

      // DUP is special-cased since it does not consume its operand.
      if (IsDup(op.op_code)) {
        SSAValueId value_id = stack.GetDupTarget(DupIndex(op.op_code));
        SSAValue& value = value_table.GetValue(value_id);

        SSAValueId dup_output_id;
        if (value.IsConstant()) {
          // This is duplicating a constant. Treat this as a push.
          dup_output_id =
              value_table.AddConstant(ssa_op.id, value.GetConstantValue(), value.max_size_bound);
          ssa_op.op_code = static_cast<EVMOpCode>(static_cast<std::size_t>(EVMOpCode::PUSH0) +
                                                  value.max_size_bound);
        } else {
          // This is duplicating a variable. Keep it as such.
          dup_output_id = value_table.AddVariable(ssa_op.id, value.max_size_bound);
          ssa_op.inputs.emplace_back(value_id);
        }

        // Update the stack
        stack.Push(dup_output_id);

        // And produce the SSAOp.
        ssa_op.output.emplace(dup_output_id);
        ssa_op_candidates.emplace_back(std::move(ssa_op));
        continue;
      }

      // PUSH is special-cased since it uniquely adds a constant.
      if (IsPush(op.op_code)) {
        SSAValueId value_id =
            value_table.AddConstant(ssa_op.id, *op.pushed_value, PushIndex(op.op_code));
        stack.Push(value_id);
        ssa_op.output.emplace(value_id);
        ssa_op_candidates.emplace_back(std::move(ssa_op));
        continue;
      }

      bool all_inputs_constant = true;
      std::vector<std::reference_wrapper<const SSAValue>> input_values;
      for (std::size_t i = 0; i < op_info.num_elements_popped; i++) {
        SSAValueId input_id = stack.Pop();
        SSAValue& input_value = value_table.GetValue(input_id);
        input_value.is_input_for_op = true;

        // Set the lifetime of this value.
        input_value.GetLifetime().SetConsumption(ssa_op.op_code, i, ssa_op.id);

        if (op.op_code != EVMOpCode::POP) {
          // This value is an input to a relevant op in this block. This will affect what we can do
          // with it.
          input_value.is_input_for_op = true;
        }

        all_inputs_constant &= input_value.IsConstant();
        ssa_op.inputs.emplace_back(input_id);
        input_values.emplace_back(input_value);
      }

      if (op_info.num_elements_added > 0) {
        RELEASE_ASSERT(op_info.num_elements_added == 1);

        SSAValueId output_id;

        // Calculathe the maximum bound of the op outpus size, which must always fit in an EVM word.
        std::size_t op_output_size =
            StaticOpProcessor::GetOpOutputMaxBoundSize(op.op_code, input_values);
        RELEASE_ASSERT(op_output_size <= kEvmWordSize);

        if (all_inputs_constant && StaticOpProcessor::CanStaticallyProcessOp(op.op_code)) {
          // This is a statically computable op, meaning it can be replaced by a PUSH op for a
          // statically known constant. Work out that constant and replace the op. This is safe to
          // do since we've already accounted for this op's gas above.
          uint256 op_output_value =
              StaticOpProcessor::StaticallyProcessOp(op.op_code, input_values);
          output_id = value_table.AddConstant(ssa_op.id, op_output_value, op_output_size);

          // Overwrite the op with an approriate PUSH, which has no inputs
          ssa_op.op_code =
              static_cast<EVMOpCode>(static_cast<std::size_t>(EVMOpCode::PUSH0) + op_output_size);
          ssa_op.inputs.clear();
        } else {
          output_id = value_table.AddVariable(ssa_op.id, op_output_size);
        }
        ssa_op.output = output_id;
        stack.Push(output_id);

        if (op.op_code != EVMOpCode::KECCAK256) {
          // This is an op which is creating a value, and it is not a KECCAK256 op. The value is
          // therefore definitely not a lazy hash.
          value_table.GetValue(output_id).definitely_not_lazy_hash = true;
        }
      }

      // If this op requires the EVM gas to be updated for correctness, or jumps to a different
      // block, flush our running gas and consume it immediately here.
      if (OpRequiresLatestGas(op.op_code) || IsJumpOp(op.op_code)) {
        ssa_op.static_gas_to_consume_this_op = running_gas_cost;
        running_gas_cost = 0;
      }

      ssa_op_candidates.emplace_back(std::move(ssa_op));

      // If this op writes to Ice, we have to be check for EVM stack bound errors before and after
      // this op.
      // The reason for this is all writes to Ice must be exactly the same in both interpreter and
      // Prism, and this we cannot optimisitically throw a stack out of bounds revert at the start
      // of a block which has any op writing to ice. If the offending OOB op is meant to be executed
      // after an Ice-writing op, then we must complete the latter before reverting.
      if (OpWritesToIce(op.op_code)) {
        // Flush the current bounds checks to be executed before the op, and prepare a new
        // one to be executed after the op.
        ssa_op_candidates.back().stack_bound_check.emplace();
        bound_check = &ssa_op_candidates.back().stack_bound_check.value();
      }
    }

    // And add any remaining running gas cost to the block.
    ssa_block.block.final_gas_consumption = running_gas_cost;
    running_gas_cost = 0;

    // Certain EVM Ops can be processed statically. Hence, we can eliminate this from the final SSA
    // block. In particular, we can eliminate any op producing a constant that is consumed within
    // the block.
    ssa_block.output_stack_assignment.resize(block.info.num_outputs);

    // Assign values given to the block
    for (SSAValueId id = 0; id < block.info.num_inputs; id++) {
      if (stack.IsValueInStack(id)) {
        SSAValue& val = value_table.GetValue(id);
        val.output_stack_index = stack.GetValueIndex(id);
        ssa_block.output_stack_assignment[*val.output_stack_index] = id;
        val.is_output_by_block = true;
      }
    }

    // And now we eliminate as many candidate SSA ops as possible. We inline ops whose outputs can
    // be statically computed and DUP ops if they are unnecessary.
    std::vector<SSAOpInternal> ssa_ops;
    for (auto& op : ssa_op_candidates) {
      if (Optional<SSAValueId> output = op.output; output.has_value()) {
        SSAValue& output_value = value_table.GetValue(*output);
        if (stack.IsValueInStack(*output)) {
          // This op outputs a value that is present in the stack at the end of the block
          // invocation, therefore it must be compiled.

          // Record the location of this value in the final stack.
          output_value.output_stack_index = stack.GetValueIndex(*output);
          ssa_block.output_stack_assignment[*output_value.output_stack_index] = *output;
          output_value.is_output_by_block = true;

          // And this op must never produce a constant output, unless it is (or has been compiled
          // into) a PUSH.
          RELEASE_ASSERT(!output_value.IsConstant() || IsPush(op.op_code));
        } else if (output_value.IsConstant()) {
          // This op outputs a constant value that is not present in the final stack.
          // Hence we can skip compiling this op completely, as its output value would be passed
          // directly to the consuming op.
          RELEASE_ASSERT(output_value.GetLifetime().IsConsumed());
          continue;
        }

        // Try to inline value duplications.
        if (IsDup(op.op_code)) {
          SSAValue& original_value = value_table.GetValue(op.inputs[0]);

          static auto should_skip_dup = [](const SSAValue& original_value,
                                           const SSAValue& output_value) -> bool {
            // We can skip DUP ops only when one or both of its original or produced value is
            // consumed within this block. Otherwise, we need to keep both values live for future
            // block to consume.
            return original_value.GetLifetime().IsConsumed() ||
                output_value.GetLifetime().IsConsumed();
          };

          if (should_skip_dup(original_value, output_value)) {
            // The duplicated value must always be newer than the original.
            RELEASE_ASSERT(output_value.id > original_value.id);
            // And join the proprties of the values.
            value_table.JoinDuplicateValue(original_value.id, output_value.id);
            continue;
          }
        }
      }

      ssa_ops.emplace_back(op);
    }

    // Iterate through the ops backwards, assigning stack location to each op output.
    std::size_t max_stack_height = std::max(block.info.num_outputs, block.info.num_inputs);
    for (auto it = ssa_ops.rbegin(); it != ssa_ops.rend(); it++) {
      auto& op = *it;

      // Assign any intermediary values into the scrap stack location. Iterating backwards on op
      // inputs so that the leading arguments are placed lowest in the stack.
      for (std::int64_t input_idx = static_cast<std::int64_t>(op.inputs.size()) - 1; input_idx >= 0;
           input_idx--) {
        SSAValueId input_id = op.inputs[input_idx];
        SSAValue& input = value_table.GetValue(input_id);
        if (input.output_stack_index) {
          // This value is passed to the next block, do nothing. We will use it from its final
          // location.
        } else {
          // This value is consumed by the block.
          RELEASE_ASSERT(input.GetLifetime().IsConsumed());
          // Assign a scrap stack slot for this value.
          // TODO: we are pre-assigning a scrap stack here for debugging. Maybe assign a different
          // stack space for intermediate values?
          input.output_stack_index = max_stack_height++;
          ssa_block.output_stack_assignment.emplace_back(input_id);

          if (input.id < block.info.num_inputs) {
            // This value is actually an input to the block. Perhaps we can skip assigning it a new
            // location.
            std::size_t initial_stack_index = input.id;

            // Check if it resides in the output region.
            if (input.id >= block.info.num_outputs) {
              // We can guarantee that no value is written to this slot. Just assign it it's
              // original location.
              input.output_stack_index = initial_stack_index;
              continue;
            }

            // This will be overwritten by an output value. Check its consumption.
            SSAValueId replacing_value_id = ssa_block.output_stack_assignment[initial_stack_index];
            SSAValue& replacing_value = value_table.GetValue(replacing_value_id);

            // We can skip unnecessary stack reallocation of this value if any of the following is
            // true:
            // 1. It is assigned to its own slot
            // 2. It is later popped without being used by any other op
            // 3. It is consumed strictly before the value that will eventually take its slot is
            // created.
            bool skip_move = false;
            skip_move |= input.id == replacing_value_id;
            skip_move |=
                !input.is_input_for_op && input.GetLifetime().GetConsumingOp() == EVMOpCode::POP;
            skip_move |= input.GetLifetime().GetConsumptionTime() <
                replacing_value.GetLifetime().GetCreationTime();

            if (skip_move) {
              // We do not need to move this value.
              input.output_stack_index = initial_stack_index;
              input.is_consumed_before_replaced = true;
              continue;
            }
          }
        }
      }
    }

    internal_block.max_stack_height = max_stack_height;
    internal_block.ops = std::move(ssa_ops);

    MinimiseEVMSwaps(ssa_block);

    return ssa_block;
  }

  static void MinimiseEVMSwaps(SSABlock& ssa_block) {
    // In emulating the block we remove all SWAP EVM ops as most of them are redundant for assembly,
    // and can be inlined by writing values to the desired stack location directly.

    // However, swaps that specifically involve input values to the block may need to still be
    // performed if they affect the output values of the block.

    // This stage adds the minimum number of value movements and swaps to the start of the block in
    // order to achieve the desired output stack layout.

    std::vector<SSAOpInternal> minimum_swap_ops;

    const auto& value_table = ssa_block.value_table;

    static constexpr SSAValueId kGarbageValueId = std::numeric_limits<SSAValueId>::max();

    // Initialise the stack locations of input values. On entry to the block, this will always
    // correspond to their SSAValueId.
    std::vector<SSAValueId> value_locations;
    std::vector<SSAValueId> data;
    for (SSAValueId input_id = 0; input_id < ssa_block.block.info.num_inputs; input_id++) {
      value_locations.emplace_back(input_id);
      data.emplace_back(input_id);
    }

    // Iterate through the input values, moving them if necessary.
    for (SSAValueId input_id = 0; input_id < ssa_block.block.info.num_inputs; input_id++) {
      int initial_location = value_locations.at(input_id);

      // Get the desired output location for this value.
      const SSAValue& input = value_table.GetValue(input_id);
      int assigned_location = *input.output_stack_index;

      if (initial_location != assigned_location) {
        auto stack_location_available = [&](std::size_t location) {
          SSAValueId value_in_assigned_location = data[assigned_location];
          if (value_in_assigned_location == kGarbageValueId) {
            // This value is marked garbage, its slot is available.
            return true;
          }

          // If the residing value is later popped without being used, we can simply overwrite it.
          const auto& value = value_table.GetValue(value_in_assigned_location);
          return !value.is_input_for_op && value.GetLifetime().IsConsumed() &&
              value.GetLifetime().GetConsumingOp() == EVMOpCode::POP;
        };

        // This value must be moved before it's used.

        // This value must be moved to another input location, so we need to check if value
        // residing in that location is active. If it is, then we must swap their value locations.
        // Otherwise, we are free to simply move this value to its assigned location (which is
        // cheaper).

        // The value can be moved directly if either
        // 1. The value is assigned a location outside the input region in which case it won't be
        // overriding other input values.
        // 2. The value at the assigned location is non-active.
        bool value_can_be_moved = assigned_location >= ssa_block.block.info.num_inputs ||
            stack_location_available(assigned_location);

        if (value_can_be_moved) {
          // We can do a move op.
          SSAOpInternal move_op;

          // SWAP1 is a placeholder op that means to move a value from one stack location to
          // another. This is safe because all other SWAP operations have been inlined and removed
          // by this point.
          move_op.op_code = EVMOpCode::SWAP1;
          move_op.inputs.emplace_back(initial_location);
          move_op.inputs.emplace_back(assigned_location);

          // And emulate the move, marking the old location as garbage.
          data[initial_location] = kGarbageValueId;
          if (assigned_location < value_locations.size()) {
            value_locations[input_id] = assigned_location;
            data[assigned_location] = input_id;
          }

          minimum_swap_ops.emplace_back(move_op);
        } else {
          // The value residing in the assigned location is active, hence we must do a swap op.
          SSAOpInternal swap_op;

          // SWAP2 is a placeholder op that means to swap two values in one stack location with
          // another. This is safe because all other SWAP operations have been inlined and removed
          // by this point.
          swap_op.op_code = EVMOpCode::SWAP2;
          swap_op.inputs.emplace_back(initial_location);
          swap_op.inputs.emplace_back(assigned_location);

          // And emulate the swap.
          SSAValueId value_in_assigned_location = data[assigned_location];
          std::swap(data[assigned_location], data[initial_location]);
          value_locations[input_id] = assigned_location;
          value_locations[value_in_assigned_location] = initial_location;

          minimum_swap_ops.emplace_back(swap_op);
        }
      }
    }

    // And add the rest of the ops, dropping any EVM SWAP ops.
    for (auto op : ssa_block.block.ops) {
      if (IsSwap(op.op_code)) {
        continue;
      }
      minimum_swap_ops.emplace_back(op);
    }

    ssa_block.block.ops = minimum_swap_ops;
  }

  static void ResolveBlockExit(SSABlock& ssa_block,
                               const UnorderedMap<std::size_t, BlockId>& block_pc_to_id) {
    SSABlockInternal& block = ssa_block.block;

    if (block.ops.empty()) {
      // And empty block just fallsthrough to the next one.
      block.exit.type = BlockExit::Type::FALLTHROUGH;
      block.exit.static_jump_targets.emplace_back(block.info.block_id + 1);
      return;
    }

    auto& last_op = block.ops.back();

    if (OpStopsExecution(last_op.op_code)) {
      // This block terminates the contract execution.
      block.exit.type = BlockExit::Type::TERMINATES;
      return;
    }

    if (last_op.op_code == EVMOpCode::JUMP || last_op.op_code == EVMOpCode::JUMPI) {
      // This block ends in a jump.
      block.exit.type = BlockExit::Type::JUMPS;

      // The jump target PC is always the first argument.
      SSAValueId jump_target_id = last_op.inputs[0];
      if (SSAValue& jump_target = ssa_block.value_table.GetValue(jump_target_id);
          jump_target.IsConstant()) {
        // If the target PC is constant, try to statically resolve the target block.
        uint256 pc = jump_target.GetConstantValue();
        if (pc.FitsIn64Bit() && block_pc_to_id.contains(pc.To64BitUnsafe())) {
          block.exit.static_jump_targets.emplace_back(block_pc_to_id.at(pc.To64BitUnsafe()));
        } else {
          // We statically know that this jump does not map to a valid JUMPDEST. Mark this as a jump
          // to an invalid block.
          block.exit.static_jump_targets.emplace_back(kInvalidBlockId);
        }
      }
    }

    // If the block falls through to the next one, add the next block to the jump targets.
    if (last_op.op_code != EVMOpCode::JUMP) {
      block.exit.static_jump_targets.emplace_back(block.info.block_id + 1);
    }
  }
};

}  // namespace somnia::prism