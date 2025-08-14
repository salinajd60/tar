#pragma once

#include "somnia/state/execution_state.h"

namespace somnia {

// We do not allow direct write access to the `balance` on an `ExecutionAccountState`. We force all
// code to use these safe wrappers which maintain conservation of balance.
struct BalanceManager {
  // This struct represents an amount of money which has been "borrowed" from an account. This money
  // must later be refunded to a (potentially difference) account using the balance manager. This
  // struct cannot be destructed until its money has been refunded (it will crash if this happens).
  struct BorrowedMoney {
    // This borrowed money handle can be moved but not copied. The borrowed money moves with the
    // struct.
    BorrowedMoney(const BorrowedMoney&) = delete;

    BorrowedMoney(BorrowedMoney&& other) {
      amount_borrowed = other.amount_borrowed;
      other.amount_borrowed = 0;
    }

    BorrowedMoney& operator=(const BorrowedMoney&) = delete;

    BorrowedMoney& operator=(BorrowedMoney&& other) {
      amount_borrowed = other.amount_borrowed;
      other.amount_borrowed = 0;
      return *this;
    }

    // All borrowed money must be returned via the balance manager before destructing this type.
    ~BorrowedMoney() {
      RELEASE_ASSERT(amount_borrowed == 0);
    }

    FORCE_INLINE const uint256& GetAmountBorrowed() const {
      return amount_borrowed;
    }

  private:
    friend struct BalanceManager;

    uint256 amount_borrowed = 0;

    // A borrowed can only be created using `BorrowMoney`.
    BorrowedMoney(uint256 amount_borrowed) : amount_borrowed{amount_borrowed} {}
  };

  // Money can be "borrowed" from an account, and returned to any other account. The returned
  // `BorrowedMoney` must be fully returned to any account before it is destructed.
  FORCE_INLINE static BorrowedMoney BorrowMoney(ExecutionAccountState& from, uint256 amount) {
    RELEASE_ASSERT(from.balance >= amount);
    from.balance -= amount;
    return BorrowedMoney{amount};
  }

  // You can partially return borrowed money. This will reduce the amount borrowed.
  FORCE_INLINE static void PartiallyReturnMoney(BorrowedMoney& borrowed_money,
                                                ExecutionAccountState& to, uint256 amount) {
    RELEASE_ASSERT(borrowed_money.amount_borrowed >= amount);
    borrowed_money.amount_borrowed -= amount;
    to.balance += amount;
  }

  // You can also fully return borrowed money. All remaining money will be given to the target
  // account. After calling this the `BorrowedMoney` can be safely destroyed.
  FORCE_INLINE static void ReturnMoney(BorrowedMoney& borrowed_money, ExecutionAccountState& to) {
    to.balance += borrowed_money.amount_borrowed;
    borrowed_money.amount_borrowed = 0;
  }

  FORCE_INLINE static void Transfer(ExecutionAccountState& from, ExecutionAccountState& to,
                                    uint256 amount) {
    RELEASE_ASSERT(from.balance >= amount);
    from.balance -= amount;
    to.balance += amount;
  }

  // We burn money by sending it to the zero account, so that we still maintain conservation of
  // balance at all points. We pass in `kTestingWithEthereumGasModel` as it changes the burn logic.
  template <bool kTestingWithEthereumGasModel, typename DatabaseType>
  FORCE_INLINE static void Burn(DatabaseType& database, ExecutionAccountState& from,
                                uint256 amount) {
    // Remove the amount from the account.
    RELEASE_ASSERT(from.balance >= amount);
    from.balance -= amount;

    // And send to the burn address.
    SendToBurnAddress<kTestingWithEthereumGasModel>(database, amount);
  }

  // We can also burn borrowed money, by also sending it to the zero account.
  template <bool kTestingWithEthereumGasModel, typename DatabaseType>
  FORCE_INLINE static void Burn(DatabaseType& database, BorrowedMoney& from, uint256 amount) {
    // Remove the amount from the borrowed money.
    RELEASE_ASSERT(from.amount_borrowed >= amount);
    from.amount_borrowed -= amount;

    // And send to the burn address.
    SendToBurnAddress<kTestingWithEthereumGasModel>(database, amount);
  }

private:
  template <bool kTestingWithEthereumGasModel, typename DatabaseType>
  FORCE_INLINE static void SendToBurnAddress(DatabaseType& database, uint256 amount) {
    if constexpr (kTestingWithEthereumGasModel) {
      // Ethereum burns money by removing it, not sending to the zero account. We do the same in
      // this mode.
      return;
    }

    if (amount == 0) {
      // Nothing to burn, so avoid looking up the zero account.
      return;
    }

    // Get or create the zero account.
    auto zero_account = EXPECT(
        database.GetOrCreateAccountHandleView(ZeroAddress(), ice::kDefaultNoOpResourceManager));

    // And add the burnt money.
    zero_account->balance += amount;
  }
};

struct GenesisBalanceManager {
  FORCE_INLINE static void SetGenesisBalance(ExecutionAccountState& account, uint256 amount) {
    account.balance = amount;
  }
};

// This allows setting account balances in tests. It must only be used in tests.
struct TestBalanceManager {
  FORCE_INLINE static void SetBalance(ExecutionAccountState& account, uint256 amount) {
    account.balance = amount;
  }
};

}  // namespace somnia