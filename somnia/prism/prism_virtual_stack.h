#pragma once

#include "somnia/execution/evm_execution_environment.h"

namespace somnia::prism {

// The VirtualStack is a stack implementation consisting of:
//   1. A stack of element pointers, and
//   2. An storage array of (potentially large) elements.
// It's main benefit is to allow efficient swapping of stack elements in runtime (by simply swapping
// 8-byte pointers), at the cost of an additional meemory lookup for accessing element values.
// This is primarily used by Prism-compiled programs as an optimisation for EVM SWAP opetations.
struct VirtualStack {
  struct StackEntryData {
    EvmExecutionEnvironment::StackEntry stack_entry;
    std::uint64_t max_size_bytes;
    std::uint64_t pad1;
    std::uint64_t pad2;
  };
  using StackElement = StackEntryData*;
  // The cursor points to just above the top element of the stack.
  using Cursor = StackElement*;
  static constexpr std::size_t kMaxStackSize = 2048;

  // The caller is responsible for keeping the program state, which can be modified with the static
  // methods below. This is to allow this state to stay in registers.
  struct ProgramState {
    // The cursor points to just above the top element of the stack.
    Cursor cursor;
    // These point to the bounds of the stack.
    Cursor stack_start;
    Cursor stack_end;

    bool AdjustStack(std::int32_t adjustment) {
      Cursor new_cursor = cursor + adjustment;
      if (new_cursor > stack_end || new_cursor < stack_start) {
        return false;
      }
      cursor = new_cursor;
      return true;
    }
    std::size_t GetStackSize() const {
      return cursor - stack_start;
    }
  };

  VirtualStack() {
    element_storage.resize(kMaxStackSize);
    stack.resize(kMaxStackSize);

    for (int i = 0; i < stack.size(); i++) {
      stack[i] = &element_storage[i];
    }
  }

  FORCE_INLINE ProgramState Reset() {
    ProgramState state;
    state.stack_start = stack.data();
    state.stack_end = stack.data() + stack.size();
    state.cursor = stack.data();
    return state;
  }

  static FORCE_INLINE bool StackChangeWithinBounds(const ProgramState& state,
                                                   std::size_t num_pushed, std::size_t num_popped) {
    if (UNLIKELY((num_pushed > 0 && state.cursor + num_pushed > state.stack_end) ||
                 (num_popped > 0 && state.cursor < state.stack_start + num_popped))) {
      return false;
    }

    return true;
  }

  static FORCE_INLINE std::size_t Size(const ProgramState& state) {
    return state.cursor - state.stack_start;
  }

  static FORCE_INLINE void Push(ProgramState& state, EvmExecutionEnvironment::StackEntry element) {
    DEBUG_ASSERT(state.cursor < state.stack_end);
    (*state.cursor)->stack_entry = element;
    state.cursor++;
  }

  static FORCE_INLINE EvmExecutionEnvironment::StackEntry& Pop(ProgramState& state) {
    DEBUG_ASSERT(state.cursor > state.stack_start);
    state.cursor--;
    return (*state.cursor)->stack_entry;
  }

  static FORCE_INLINE EvmExecutionEnvironment::StackEntry& Peek(const ProgramState& state,
                                                                std::size_t index_from_top) {
    DEBUG_ASSERT(Size(state) > index_from_top);
    return (*(state.cursor - 1 - index_from_top))->stack_entry;
  }

  static FORCE_INLINE void Swap(const ProgramState& state, std::size_t index_from_top) {
    // When we swap we only need to swap the StackElement pointers. That's the point of the virtual
    // stack!
    DEBUG_ASSERT(index_from_top > 0);
    DEBUG_ASSERT(Size(state) > index_from_top);
    std::swap(*(state.cursor - 1), *(state.cursor - 1 - index_from_top));
  }

  static FORCE_INLINE void Swap(const ProgramState& state, std::size_t src_from_top,
                                std::size_t dest_from_top) {
    // When we swap we only need to swap the StackElement pointers. That's the point of the virtual
    // stack!
    DEBUG_ASSERT(Size(state) > src_from_top && Size(state) > dest_from_top);
    std::swap(*(state.cursor - 1 - src_from_top), *(state.cursor - 1 - dest_from_top));
  }

  static FORCE_INLINE void Dup(const ProgramState& state, std::size_t src_from_top,
                               std::size_t dest_from_top) {
    DEBUG_ASSERT(Size(state) > src_from_top && Size(state) > dest_from_top);
    Peek(state, dest_from_top) = Peek(state, src_from_top);
  }

private:
  std::vector<StackEntryData> element_storage;
  std::vector<StackElement> stack;
};
}  // namespace somnia::prism
