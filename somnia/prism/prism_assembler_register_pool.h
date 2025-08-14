#pragma once
#include "somnia/lib/collections.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/prism/prism_assembler_common.h"
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace somnia::prism::assembler {

template <typename RegisterType>
struct RegisterInfo {
  RegisterType reg;
  bool is_caller_saved = true;

  bool operator==(const RegisterInfo& other) const {
    return reg == other.reg;
  }
  bool operator!=(const RegisterInfo& other) const {
    return !(reg == other.reg);
  }
};

// 64-bit caller saved registers.
static constexpr RegisterInfo<Register64> reg_rax{rax, true};
static constexpr RegisterInfo<Register64> reg_rdi{rdi, true};
static constexpr RegisterInfo<Register64> reg_rsi{rsi, true};
static constexpr RegisterInfo<Register64> reg_rdx{rdx, true};
static constexpr RegisterInfo<Register64> reg_rcx{rcx, true};
static constexpr RegisterInfo<Register64> reg_r8{r8, true};
static constexpr RegisterInfo<Register64> reg_r9{r9, true};
static constexpr RegisterInfo<Register64> reg_r10{r10, true};
static constexpr RegisterInfo<Register64> reg_r11{r11, true};

// 64-bit caller saved registers.
static constexpr RegisterInfo<Register64> reg_rbx{rbx, false};
static constexpr RegisterInfo<Register64> reg_r12{r12, false};
static constexpr RegisterInfo<Register64> reg_r13{r13, false};
static constexpr RegisterInfo<Register64> reg_r14{r14, false};
static constexpr RegisterInfo<Register64> reg_r15{r15, false};

// 256-bit registers, all caller saved.
static constexpr RegisterInfo<Register256> reg_ymm0{ymm0, true};
static constexpr RegisterInfo<Register256> reg_ymm1{ymm1, true};
static constexpr RegisterInfo<Register256> reg_ymm2{ymm2, true};
static constexpr RegisterInfo<Register256> reg_ymm3{ymm3, true};
static constexpr RegisterInfo<Register256> reg_ymm4{ymm4, true};
static constexpr RegisterInfo<Register256> reg_ymm5{ymm5, true};
static constexpr RegisterInfo<Register256> reg_ymm6{ymm6, true};
static constexpr RegisterInfo<Register256> reg_ymm7{ymm7, true};
static constexpr RegisterInfo<Register256> reg_ymm8{ymm8, true};
static constexpr RegisterInfo<Register256> reg_ymm9{ymm9, true};
static constexpr RegisterInfo<Register256> reg_ymm10{ymm10, true};

static const UnorderedMap<Register64, RegisterInfo<Register64>> kAsmRegisterMap64 = {
    {rax, reg_rax}, {rdi, reg_rdi}, {rsi, reg_rsi}, {rdx, reg_rdx}, {r8, reg_r8},
    {r9, reg_r9},   {r10, reg_r10}, {r11, reg_r11}, {rbx, reg_rbx}, {r12, reg_r12},
    {r13, reg_r13}, {r14, reg_r14}, {r15, reg_r15}};

static const UnorderedMap<Register256, RegisterInfo<Register256>> kAsmRegisterMap256 = {
    {ymm0, reg_ymm0}, {ymm1, reg_ymm1}, {ymm2, reg_ymm2},  {ymm3, reg_ymm3},
    {ymm4, reg_ymm4}, {ymm5, reg_ymm5}, {ymm6, reg_ymm6},  {ymm7, reg_ymm7},
    {ymm8, reg_ymm8}, {ymm9, reg_ymm9}, {ymm10, reg_ymm10}};

// A set of 64-bit registers that are usable for storage of intermediate values.
// Stored from lowest to highest priority. Generally callee saved registers should be used first to
// simplify assembly.
static const std::vector<RegisterInfo<Register64>> kAssignableRegisterByPriority = {
    reg_rax, reg_rdi, reg_rsi, reg_rdx, reg_rcx, reg_r8,  reg_r9,
    reg_r10, reg_r11, reg_rax, reg_r12, reg_r13, reg_r14, reg_r15};

static const std::vector<RegisterInfo<Register64>> kAssignableRegisterByPriorityNoInput = {
    reg_r10, reg_r11, reg_rax, reg_r12, reg_r13, reg_r14, reg_r15};

static const std::vector<RegisterInfo<Register256>> k256Registers = {
    reg_ymm0, reg_ymm1, reg_ymm2, reg_ymm3, reg_ymm4, reg_ymm5,
    reg_ymm6, reg_ymm7, reg_ymm8, reg_ymm9, reg_ymm10};

template <typename RegisterType>
struct RegisterInfoMap {
  static const RegisterInfo<RegisterType>& GetRegister(RegisterType reg);
};

template <>
inline const RegisterInfo<Register64>& RegisterInfoMap<Register64>::GetRegister(Register64 reg) {
  return kAsmRegisterMap64.at(reg);
}

template <>
inline const RegisterInfo<Register256>& RegisterInfoMap<Register256>::GetRegister(Register256 reg) {
  return kAsmRegisterMap256.at(reg);
}

// The RegisterPool keeps track of the liveness of registers for the Prism Assembler. This provides
// guarantee to the assembler that it can both (1) reserve registers for extended use/storage, and
// (2) temporaily borrow registers for short operations, without overlapping register assignment
// (potentially by spilling when it is safe to do so).
//
// The RegisterPool is also used to keep track of active caller-saved registers for spilling before
// function calls.
template <typename RegisterType>
struct RegisterPool {
  // BorrowedRegisterHandle is a handle class for registers temporarily "borrowed" for general
  // purpose usage. This is ideal for registers which only need to be live for a few lines of
  // assembly, i.e. for temporary storage of quick arithmetics. This handle returns the borrowed
  // register to its owning register pool at the end of its lifetime.
  struct BorrowedRegisterHandle {
    friend struct RegisterPool<RegisterType>;

    // A borrowed register must only be returned once on destruction. Therefore any moved
    // BorrowedRegisterHandle must not be returned to the register pool at the end of its
    // lifetime.
    BorrowedRegisterHandle(BorrowedRegisterHandle&& other)
    : reg{other.reg}, owner_pool{other.owner_pool} {
      other.should_be_returned = false;
    }

    BorrowedRegisterHandle& operator=(BorrowedRegisterHandle&& other) {
      reg = other.reg;
      owner_pool = other.owner_pool;
      other.should_be_returned = false;
    }

    // This handle cannot be copied, as it should only ever be returned to the RegisterPool once.
    BorrowedRegisterHandle(const BorrowedRegisterHandle& other) = delete;
    BorrowedRegisterHandle& operator=(const BorrowedRegisterHandle& other) = delete;

    // We allow implicit conversion to the undelying register type.
    operator RegisterType() const {
      return reg;
    }

    RegisterType GetRegister() const {
      return reg;
    }

    ~BorrowedRegisterHandle() {
      if (should_be_returned) {
        // Return register to the owning pool.
        owner_pool.ReturnBorrowedRegister(reg);
      }
    }

  private:
    // This class must only be explicitly constructed by the owning register pool.
    explicit BorrowedRegisterHandle(RegisterType reg, RegisterPool<RegisterType>& owner_pool)
    : reg{reg}, owner_pool{owner_pool} {}

    RegisterType reg;
    RegisterPool<RegisterType>& owner_pool;
    bool should_be_returned = true;
  };

  friend struct BorrowedRegisterHandle;

  using OnSpill = std::function<void(const RegisterType&)>;
  using OnUnspill = std::function<void(const RegisterType&)>;

  static RegisterPool WithAllRegisters();
  static RegisterPool WithLimitedRegisters();

  void SetOnSpill(OnSpill&& in_on_spill) {
    RELEASE_ASSERT(!on_spill);
    on_spill = in_on_spill;
  }

  void SetOnUnspill(OnUnspill&& in_on_unspill) {
    RELEASE_ASSERT(!on_unspill);
    on_unspill = in_on_unspill;
  }

  // Resets the pool of available registers.
  void Reset() {
    available_registers = all_registers;
  }

  // This reserves a random register and permanently removes it from the pool, even if it is reset.
  Optional<RegisterType> TryPermanentlyReserveRegister() {
    // Try to get a register.
    if (!available_registers.Size()) {
      return std::nullopt;
    }
    auto output_register = ReserveRegister();

    // And delete it from our reset registers.
    all_registers.Erase(output_register);

    return output_register.reg;
  }

  // This reserves a random register from the pool until explicitly unreserved or the pool is reset.
  Optional<RegisterType> TryReserveRegister() {
    if (!available_registers.Size()) {
      return std::nullopt;
    }

    return ReserveRegister().reg;
  }

  // This unreserves a register and returns it to the pool.
  void UnreserveRegister(RegisterType returned_register) {
    RegisterInfo reg = RegisterInfoMap<RegisterType>::GetRegister(returned_register);
    RELEASE_ASSERT(reserved_registers.Contains(reg));
    available_registers.PushBack(reg);
    reserved_registers.Erase(reg);
  }

  // This returns a tuple of `BorrowedRegisterHandle`s which will remove the given registers from
  // the pool until the handle goes out of scope.

  // This is useful for intermediary operations where registers only need to be reserved for a
  // few assembly lines, such as when loading value from memory or doing short arithmetics.
  // The caller can explicitly exclude certain registers to borrow if it is required for said
  // registers to be live at the same time as the borrowed ones.
  template <std::size_t N>
  auto BorrowTemporaryRegisters(std::vector<RegisterType> registers_to_exclude = {}) {
    return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
      return std::make_tuple((static_cast<void>(Is), [&]() {
        RegisterInfo reg = ForceBorrowRegister(registers_to_exclude);
        registers_to_exclude.emplace_back(reg.reg);
        return BorrowedRegisterHandle(reg.reg, *this);
      }())...);
    }(std::make_index_sequence<N>());
  }

  // Spills all currently reserved caller-saved registers.
  std::size_t SpillCallerSavedRegisters() {
    if (!on_spill) {
      return 0;
    }

    std::size_t num_spilled = 0;
    reserved_registers.template ForEach<true>([&](const RegisterInfo<RegisterType>& reserved_reg) {
      if (reserved_reg.is_caller_saved) {
        on_spill(reserved_reg.reg);
        num_spilled++;
      }
    });

    return num_spilled;
  }

  // Unspills all currently reserved caller-saved registers.
  void UnspillCallerSavedRegisters() {
    if (!on_unspill) {
      return;
    }

    reserved_registers.template ForEach<false>([&](const RegisterInfo<RegisterType>& reserved_reg) {
      if (reserved_reg.is_caller_saved) {
        on_unspill(reserved_reg.reg);
      }
    });
  }

private:
  RegisterPool(std::vector<RegisterInfo<RegisterType>> assignable_register_pool)
  : all_registers{std::move(assignable_register_pool)} {
    available_registers = all_registers;
  }

  // This should only be called at the end of a BorrowedRegisterHandle's lifetime.
  // Registers must be returned in the reverse order in which they were borrowed.
  void ReturnBorrowedRegister(RegisterType reg) {
    BorrowedRegister& last_borrowed_register = temporary_borrowed_registers.back();
    RELEASE_ASSERT(last_borrowed_register.reg.reg == reg);

    if (last_borrowed_register.is_spilled) {
      if (on_unspill) {
        on_unspill(last_borrowed_register.reg.reg);
      }
    } else {
      UnreserveRegister(last_borrowed_register.reg.reg);
    }

    temporary_borrowed_registers.pop_back();
  }

  // This borrows the next available register from the pool, spilling any reserved register when
  // necessary.
  RegisterInfo<RegisterType>
  ForceBorrowRegister(const std::vector<RegisterType>& registers_to_exclude = {}) {
    RELEASE_ASSERT(registers_to_exclude.size() < all_registers.Size());
    auto is_register_excluded = [&](RegisterInfo<RegisterType> reg) {
      bool result = false;
      for (auto& excluded_reg : registers_to_exclude) {
        result |= excluded_reg == reg.reg;
      }
      return result;
    };

    Optional<RegisterInfo<RegisterType>> register_borrowed;
    bool is_spilled = false;
    if (available_registers.Size()) {
      register_borrowed = ReserveRegister();
    } else {
      // All registers are reserved. Force borrow a register from the reserved set, which will spill
      // a register.
      reserved_registers.template ForEach<true>([&](const RegisterInfo<RegisterType>& reg) {
        if (is_register_excluded(reg)) {
          return;
        }

        // And mark this register as spilled.
        register_borrowed = reg;
        if (on_spill) {
          on_spill(register_borrowed->reg);
        }
        is_spilled = true;
      });
    }

    RELEASE_ASSERT(register_borrowed);

    temporary_borrowed_registers.emplace_back(BorrowedRegister{*register_borrowed, is_spilled});

    return *register_borrowed;
  }

  struct RegisterCollection {
    RegisterCollection() = default;

    RegisterCollection(std::vector<RegisterInfo<RegisterType>> regs) : vec{std::move(regs)} {}

    std::size_t Size() const {
      return vec.size();
    }

    void Erase(const RegisterInfo<RegisterType>& reg) {
      auto it = std::find(vec.begin(), vec.end(), reg);
      if (it != vec.end()) {
        vec.erase(it);
      }
    }

    bool Contains(const RegisterInfo<RegisterType>& reg) const {
      return std::find(vec.begin(), vec.end(), reg) != vec.end();
    }

    RegisterInfo<RegisterType> PopBack() {
      DEBUG_ASSERT(!vec.empty());
      auto reg = std::move(vec.back());
      vec.pop_back();
      return reg;
    }

    void PushBack(RegisterInfo<RegisterType> reg) {
      vec.emplace_back(std::move(reg));
    }

    void Clear() {
      vec.clear();
    }

    template <bool forward_order, typename Func>
    void ForEach(Func&& callback) const {
      if constexpr (forward_order) {
        for (auto it = vec.begin(); it != vec.end(); ++it) {
          callback(*it);
        }
      } else {
        for (auto it = vec.rbegin(); it != vec.rend(); ++it) {
          callback(*it);
        }
      }
    }

  private:
    std::vector<RegisterInfo<RegisterType>> vec;
  };

  FORCE_INLINE RegisterInfo<RegisterType> ReserveRegister() {
    RegisterInfo reg = available_registers.PopBack();
    reserved_registers.PushBack(reg);
    return reg;
  }

  RegisterCollection available_registers;
  RegisterCollection reserved_registers;
  RegisterCollection all_registers;

  std::function<void(const RegisterType&)> on_spill;
  std::function<void(const RegisterType&)> on_unspill;

  struct BorrowedRegister {
    RegisterInfo<RegisterType> reg;
    bool is_spilled = false;
  };

  std::vector<BorrowedRegister> temporary_borrowed_registers;
};

template <>
inline RegisterPool<Register64> RegisterPool<Register64>::WithAllRegisters() {
  return RegisterPool<Register64>{kAssignableRegisterByPriority};
}

template <>
inline RegisterPool<Register64> RegisterPool<Register64>::WithLimitedRegisters() {
  return RegisterPool<Register64>{kAssignableRegisterByPriorityNoInput};
}
template <>
inline RegisterPool<Register256> RegisterPool<Register256>::WithAllRegisters() {
  return RegisterPool<Register256>{k256Registers};
}
template <>
inline RegisterPool<Register256> RegisterPool<Register256>::WithLimitedRegisters() {
  return RegisterPool<Register256>{k256Registers};
}

}  // namespace somnia::prism::assembler
