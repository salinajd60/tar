#pragma once

#include "somnia/api/tracing/api_gas_correction_tracer.h"
#include "somnia/contracts/enshrined_contracts.h"

#include <evmc/evmc.hpp>
#include <evmone/evmone.h>
#include <evmone/vm.hpp>
#include <precompiles.hpp>

namespace somnia::cuthbert {

// These are helpers to convert to and from the evmone data format.
Address FromEVMC(const evmc::address& evmc_address) {
  static_assert(sizeof(Address) == sizeof(evmc_address.bytes));
  Address address;
  memcpy(&address, &evmc_address.bytes[0], sizeof(Address));
  return address;
}

uint256 FromEVMCInt(const evmc::uint256be& evmc_int) {
  static_assert(sizeof(uint256) == sizeof(evmc_int.bytes));
  uint256 value;
  memcpy(&value, &evmc_int.bytes[0], sizeof(uint256));
  // Swap the endian-ness as we store uint256 as little-endian.
  value = SwapEndian(value);
  return value;
}

Hash FromEVMCHash(const evmc::uint256be& evmc_int) {
  static_assert(sizeof(Hash) == sizeof(evmc_int.bytes));
  Hash value;
  memcpy(&value, &evmc_int.bytes[0], sizeof(Hash));
  return value;
}

evmc::address ToEVMC(Address address) {
  evmc::address evmc_address;
  static_assert(sizeof(Address) == sizeof(evmc_address.bytes));
  memcpy(&evmc_address.bytes[0], &address, sizeof(Address));
  return evmc_address;
}

evmc::uint256be ToEVMC(uint256 value) {
  // Swap the endian-ness as we store uint256 as little-endian.
  value = SwapEndian(value);

  evmc::uint256be evmc_int;
  static_assert(sizeof(uint256) == sizeof(evmc_int.bytes));
  memcpy(&evmc_int.bytes[0], &value, sizeof(uint256));
  return evmc_int;
}

evmc::bytes32 ToEVMC(Hash value) {
  evmc::bytes32 evmc_value;
  static_assert(sizeof(Hash) == sizeof(evmc_value.bytes));
  memcpy(&evmc_value.bytes[0], &value, sizeof(Hash));
  return evmc_value;
}

// Cuthbert uses this data structure as its "state of the world" for each transaction. Cuthbert
// populates this state with the transaction pre-state before it starts to execute. In order to
// snapshot the database before a call frame is executed, Cuthbert simply copies the entire world
// state.
struct CuthbertExecutionState {
  struct AccountState {
    uint256 balance = 0;
    std::uint64_t nonce = 0;
    // This is set iff the account is a contract.
    Optional<std::vector<std::uint8_t>> code;

    bool IsEmpty() const {
      return balance == 0 && nonce == 0 && !code;
    }
  };

  struct AccountStorageKey {
    Address address;
    uint256 key;

    template <typename H>
    friend H AbslHashValue(H h, const AccountStorageKey& c) {
      return H::combine(std::move(h), c.address, c.key);
    }

    bool operator==(const AccountStorageKey&) const = default;
  };

  UnorderedMap<Address, AccountState> account_state;
  UnorderedMap<AccountStorageKey, uint256> contract_state;
  UnorderedMap<AccountStorageKey, uint256> transient_state;
  std::vector<TransactionLog> logs;
  UnorderedSet<Address> contracts_created_during_transaction;
  UnorderedSet<Address> accounts_to_self_destruct_after_transaction;
};

// The `CuthbertExecutor` is the host implementation for `evmc/evmone`. It is the equivelent to the
// `TransactionExecutor` in Somnia, as `evmone` only handles the EVM execution itself.
struct CuthbertExecutor : evmc::Host {
  CuthbertExecutor(const ChainParameters& chain_parameters) : chain_parameters{chain_parameters} {
    // Add the op tracer to the evmone VM, so that we can correct Somnia specific gas operations.
    evmone::VM& evmone_vm = *reinterpret_cast<evmone::VM*>(evmc_vm.get_raw_pointer());
    auto op_tracer_ptr = std::make_unique<OpTracer>(*this);
    op_tracer = op_tracer_ptr.get();
    evmone_vm.add_tracer(std::move(op_tracer_ptr));
  }

  bool ExecuteTransaction(const TransactionId& transaction_id, const LedgerBlock& ledger_block,
                          const TransactionView& transaction,
                          const TransactionReceipt& expected_receipt,
                          const api::APIGasCorrectionTracer& in_gas_correction_trace,
                          const BlockHashStore& in_previous_block_hashes,
                          bool in_privileged_execution) {
    // Reset all state.
    transaction_context = {};
    current_execution_state = {};
    previous_block_hashes = &in_previous_block_hashes;
    has_diverged = false;
    gas_correction_trace = &in_gas_correction_trace;
    privileged_execution = in_privileged_execution;
    op_tracer->Reset();

    // Always load the zero account into the starting execution state,
    // as SELFDESTRUCT always reads this.
    if (!current_execution_state.account_state.contains(ZeroAddress())) {
      current_execution_state.account_state[ZeroAddress()] = {};
    }

    // Load the pre-state into the starting execution state.
    for (const auto& [address, pre_account_data] : gas_correction_trace->pre_state) {
      auto& account_data = current_execution_state.account_state[address.value];
      account_data.balance = pre_account_data.balance.value;
      account_data.nonce = pre_account_data.nonce;
      if (pre_account_data.code) {
        account_data.code = pre_account_data.code->data;
      }
      for (const auto& [storage_key, storage_value] : pre_account_data.storage) {
        CuthbertExecutionState::AccountStorageKey account_key{address.value,
                                                              Uint256FromHash(storage_key.value)};
        current_execution_state.contract_state[account_key] = Uint256FromHash(storage_value);
      }
    }

    // Load the versioned parameters for the current block.
    const VersionedProtocolParameters& versioned_parameters =
        chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
            transaction_context.block_number);

    // Setup the transaction context.
    transaction_context.tx_gas_price = ToEVMC(GasPriceOracle::GetGasPrice(
        ledger_block.execution_block.execution_gas_price, versioned_parameters));
    transaction_context.tx_origin = ToEVMC(transaction.from);
    transaction_context.block_coinbase = ToEVMC(ledger_block.consensus_block.proposer_address);
    transaction_context.block_number =
        static_cast<std::int64_t>(ledger_block.consensus_block.block_number);
    transaction_context.block_timestamp =
        static_cast<std::int64_t>(ledger_block.consensus_block.timestamp / 1000);
    transaction_context.block_gas_limit = static_cast<std::int64_t>(
        chain_parameters.protocol_parameters.maximum_execution_gas_per_consensus_block);
    transaction_context.block_prev_randao =
        ToEVMC(ledger_block.consensus_block.consensus_block_hash);
    transaction_context.chain_id = ToEVMC(chain_parameters.protocol_parameters.chain_id);
    transaction_context.block_base_fee = transaction_context.tx_gas_price;
    transaction_context.blob_base_fee = ToEVMC(uint256{0});
    transaction_context.blob_hashes = nullptr;
    transaction_context.blob_hashes_count = 0;
    transaction_context.initcodes = nullptr;
    transaction_context.initcodes_count = 0;

    // Then run the transaction.
    evmc::Result result = ExecuteTransaction(transaction);

    if (result.status_code == EVMC_REJECTED) {
      // This transaction was itself invalid. In this case we consume no gas.
      result.gas_left = transaction.execution_gas_limit;
    }

    if (has_diverged) {
      // The transaction was detected to have diverged during execution. In this case we return
      // false early as the result of the execution will be undefined.
      spdlog::warn("Cuthbert detected a divergence on {} during transaction execution.",
                   transaction_id);
      return false;
    }

    // Check the result against the transaction receipt.
    if (result.gas_left !=
        (transaction.execution_gas_limit - expected_receipt.execution_gas_consumed)) {
      spdlog::warn("Cuthbert detected a mismatched gas remaining on {}. Expected {} got {}.",
                   transaction_id,
                   transaction.execution_gas_limit - expected_receipt.execution_gas_consumed,
                   result.gas_left);
      has_diverged = true;
    }
    if ((result.status_code == EVMC_SUCCESS) !=
        (expected_receipt.status == TransactionStatus::SUCCESS)) {
      spdlog::warn("Cuthbert detected a mismatched status code on {}. Expected {} got {}.",
                   transaction_id, expected_receipt.status, result.status_code);
      has_diverged = true;
    }

    // Check the logs.
    if (!SpanDeepEquals(current_execution_state.logs, expected_receipt.logs)) {
      spdlog::warn("Cuthbert detected mismatched logs on {}. Expected {} got {}.", transaction_id,
                   expected_receipt.logs, current_execution_state.logs);
      has_diverged = true;
    }

    // Check the post-state, to make sure it is identical. If the transaction attempted to access or
    // create any different accounts a divergence will have already been flagged, so we can just
    // detect the current state against the post-state for the accounts in the post-state.
    for (const auto& [address, post_account_data] : gas_correction_trace->post_state) {
      // Lookup the account data which must exist.
      const auto& account_data = current_execution_state.account_state.at(address.value);

      // And make sure they are identical.
      if (account_data.balance != post_account_data.balance.value) {
        spdlog::warn("Cuthbert detected mismatched balance on {} account {}. Expected {} got {}.",
                     transaction_id, address.value, post_account_data.balance.value,
                     account_data.balance);
        has_diverged = true;
      }
      if (account_data.nonce != post_account_data.nonce) {
        spdlog::warn("Cuthbert detected mismatched nonce on {} account {}. Expected {} got {}.",
                     transaction_id, address.value, post_account_data.nonce, account_data.nonce);
        has_diverged = true;
      }
      if (post_account_data.code.value_or(json::HexEncodedBytes{}).data !=
          account_data.code.value_or(std::vector<std::uint8_t>{})) {
        spdlog::warn("Cuthbert detected mismatched code on {} account {}. Expected {} got {}.",
                     transaction_id, address.value,
                     post_account_data.code.value_or(json::HexEncodedBytes{}).data,
                     account_data.code.value_or(std::vector<std::uint8_t>{}));
        has_diverged = true;
      }
      if (post_account_data.code.has_value() != account_data.code.has_value()) {
        spdlog::warn(
            "Cuthbert detected mismatched is_contract on {} account {}. Expected {} got {}.",
            transaction_id, address.value, post_account_data.code.has_value(),
            account_data.code.has_value());
        has_diverged = true;
      }

      // Then check the storage slots.
      for (const auto& [storage_key, storage_value] : post_account_data.storage) {
        // The storage slot must already exist in the state if its in the post state.
        CuthbertExecutionState::AccountStorageKey account_key{address.value,
                                                              Uint256FromHash(storage_key.value)};
        uint256 value = current_execution_state.contract_state.at(account_key);
        if (value != Uint256FromHash(storage_value)) {
          spdlog::warn(
              "Cuthbert detected mismatched storage slot: \n"
              " -      txn {}\n"
              " -  account {}\n"
              " -      key {}\n"
              " - expected {}\n"
              " -      got {}",
              transaction_id, address.value, storage_key.value, storage_value, value);
          has_diverged = true;
        }
      }
    }

    return !has_diverged;
  }

private:
  ChainParameters chain_parameters;

  // This is the EVMC VM, used to execute the bytecode.
  evmc::VM evmc_vm{evmc_create_evmone()};

  // This contains all of the details for the current transaction.
  evmc_tx_context transaction_context;

  // This can be used to load the previous 256 block hashes, for BLOCKHASH ops.
  const BlockHashStore* previous_block_hashes;

  // This contains the current execution state, across the transaction.
  CuthbertExecutionState current_execution_state;

  // This contains the gas corrections needed to be applied to an Ethereum execution client in order
  // to match Somnia gas semantics.
  const api::APIGasCorrectionTracer* gas_correction_trace;

  // This matches the privileged_execution semantics in the TransactionExecutor.
  bool privileged_execution = false;

  // This is flagged to true if any divergence has been detected, in which case Cuthbert will fail
  // the transaction validation.
  mutable bool has_diverged = false;

  struct OpTracer : evmone::Tracer {
    OpTracer(CuthbertExecutor& executor) : executor{executor} {
      Reset();
    }

    void Reset() {
      call_frame_stack.clear();
      next_replay_call_frame_index = 0;
    }

    // This will return false iff the call frame should immediately fail with an out of gas error.
    // `on_call_frame_end` will still be called in this case.
    bool on_call_frame_start(const evmc_message&) {
      LOG_TRACE("on_call_frame_start {}", call_frame_stack.size() + 1);

      // Load this new call frame.
      if (next_replay_call_frame_index >=
          executor.gas_correction_trace->call_frame_gas_corrections.size()) {
        spdlog::warn("Attempt to start unexpected call frame.");
        executor.has_diverged = true;
        return false;
      }
      const api::APIGasCorrectionTracer::CallFrameGasCorrection& replay_call_frame =
          executor.gas_correction_trace->call_frame_gas_corrections[next_replay_call_frame_index];
      next_replay_call_frame_index++;

      // And add this to our call frame stack so that we can keep track of the op corrections for
      // this call frame.
      CallFrameState& call_frame_state = call_frame_stack.emplace_back();
      call_frame_state.replay_call_frame = &replay_call_frame;

      if (replay_call_frame.ran_out_of_gas_before_any_op) {
        // This call frame ran out of gas before any op could be executed. Indicate this to the
        // caller.
        return false;
      }

      return true;
    }

    void on_call_frame_end(evmc_result& result) {
      // Load the current call frame.
      RELEASE_ASSERT(!call_frame_stack.empty());
      CallFrameState& call_frame_state = call_frame_stack.back();

      // And update the gas remaining after this call frame has executed.
      result.gas_left = call_frame_state.replay_call_frame->gas_remaining_after_call_frame;

      // Pop the call frame off the stack.
      call_frame_stack.pop_back();

      LOG_TRACE("on_call_frame_end {}   {}", call_frame_stack.size() + 1, result.status_code);
    }

    virtual void on_instruction_start(uint32_t pc, const intx::uint256* stack_top, int stack_height,
                                      int64_t& gas,
                                      const evmone::ExecutionState& state) noexcept override {
      // Look up the current call frame.
      RELEASE_ASSERT(!call_frame_stack.empty());
      CallFrameState& call_frame_state = call_frame_stack.back();
      RELEASE_ASSERT(!call_frame_state.correcting_current_op);

      LOG_TRACE("cuthbert index={} depth={} gas={} op={}",
                call_frame_state.next_op_index_in_call_frame, call_frame_stack.size(), gas,
                PrintOp(pc, stack_top, stack_height, state));

      if (call_frame_state.next_gas_correction_index >=
          call_frame_state.replay_call_frame->op_gas_corrections.size()) {
        // There are no more gas corrections in this call frame.
        return;
      }
      const api::APIGasCorrectionTracer::OpGasCorrection& gas_correction =
          call_frame_state.replay_call_frame
              ->op_gas_corrections[call_frame_state.next_gas_correction_index];

      if (call_frame_state.next_op_index_in_call_frame != gas_correction.op_index_in_call_frame) {
        // The next gas correction is for a future op, not this one.
        return;
      }

      // This op is being gas corrected. Apply the pre-op correction.
      call_frame_state.correcting_current_op = true;
      gas = gas_correction.gas_correction_before;

      if (gas_correction.resulted_in_out_of_gas) {
        // This tells evmone that the op resulted in an out-of-gas error. In this case we do not go
        // on to actually run the op, as the gas checks for each op happen before the actual op
        // execution.
        gas = -1;
      }
    }

    virtual void on_instruction_end(int64_t& gas) noexcept override {
      // Look up the current call frame.
      RELEASE_ASSERT(!call_frame_stack.empty());
      CallFrameState& call_frame_state = call_frame_stack.back();

      LOG_TRACE("cuthbert finish index={} depth={} gas={}",
                call_frame_state.next_op_index_in_call_frame, call_frame_stack.size(), gas);

      if (!call_frame_state.correcting_current_op) {
        // The current op is not being corrected, so just bump the op index.
        call_frame_state.next_op_index_in_call_frame++;
        return;
      }

      // Lookup the gas correction for this op.
      RELEASE_ASSERT(call_frame_state.next_gas_correction_index <
                     call_frame_state.replay_call_frame->op_gas_corrections.size());
      const api::APIGasCorrectionTracer::OpGasCorrection& gas_correction =
          call_frame_state.replay_call_frame
              ->op_gas_corrections[call_frame_state.next_gas_correction_index];
      RELEASE_ASSERT(gas_correction.op_index_in_call_frame ==
                     call_frame_state.next_op_index_in_call_frame);

      // And apply the post-op correction.
      gas = gas_correction.gas_correction_after;

      // If this op resulted in an out-of-gas, the `on_instruction_start` hook should have caused
      // this op not to run.
      RELEASE_ASSERT(!gas_correction.resulted_in_out_of_gas);

      // Then move to the next op.
      call_frame_state.next_op_index_in_call_frame++;
      call_frame_state.next_gas_correction_index++;
      call_frame_state.correcting_current_op = false;
    }

  private:
    struct CallFrameState {
      const api::APIGasCorrectionTracer::CallFrameGasCorrection* replay_call_frame;
      std::size_t next_op_index_in_call_frame = 0;
      std::size_t next_gas_correction_index = 0;
      bool correcting_current_op = false;
    };

    CuthbertExecutor& executor;
    std::vector<CallFrameState> call_frame_stack;
    std::uint64_t next_replay_call_frame_index = 0;

    static std::string PrintOp(uint32_t pc, const intx::uint256* stack_top, int stack_height,
                               const evmone::ExecutionState& state) {
      EVMOpCode op = static_cast<EVMOpCode>(state.original_code[pc]);
      OpCodeInfo opinfo = OpCodeInfo::Get(op);
      std::string args_string;
      if (IsPush(op)) {
        std::size_t num_pushed = PushIndex(op);
        auto code = state.original_code;

        if (pc + num_pushed < code.size()) {
          std::array<std::uint8_t, 32> value_bytes{};
          std::copy(code.begin() + pc + 1, code.begin() + pc + 1 + num_pushed,
                    value_bytes.end() - num_pushed);

          uint256 value = Uint256FromHash(value_bytes);
          args_string = fmt::format("#{}", value.ToShortHexString());
        } else {
          args_string = "error";
        }
      } else {
        if (opinfo.num_elements_popped <= stack_height) {
          for (int i = 0; i < opinfo.num_elements_popped; i++) {
            if (i != 0) {
              args_string += ", ";
            }
            intx::uint256 evmone_arg = *(stack_top - i);
            evmc::uint256be evmc_arg = intx::be::store<evmc::uint256be>(evmone_arg);
            uint256 arg = FromEVMCInt(evmc_arg);
            args_string += arg.ToShortHexString();
          }
        } else {
          args_string = fmt::format("failed parsing args, stack too small (got {}, need {})",
                                    opinfo.num_elements_popped, stack_height);
        }
      }

      return fmt::format("{}({})", op, args_string);
    }
  };
  OpTracer* op_tracer;

  void TransferBalance(const Address& sender, const Address& receiver, uint256 value) {
    if (sender == receiver) {
      // The sender and receiver are the same. Nothing to transfer.
      return;
    }

    CuthbertExecutionState::AccountState sender_account = GetAccount(sender);
    CuthbertExecutionState::AccountState receiver_account = GetAccount(receiver);
    RELEASE_ASSERT(sender_account.balance >= value);

    // Move the value.
    sender_account.balance -= value;
    receiver_account.balance += value;
    SetAccount(sender, sender_account);
    SetAccount(receiver, receiver_account);
  }

  evmc::Result ExecuteTransaction(const TransactionView& transaction) {
    // Load the versioned parameters for the current block.
    const VersionedProtocolParameters& versioned_parameters =
        chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
            transaction_context.block_number);

    // Calculate the transaction base fee.
    std::uint64_t base_gas_fee =
        transaction.GetBaseExecutionGasFee(chain_parameters, versioned_parameters);

    // Apply the pre-transaction checks and logic.
    {
      // Verify that the transaction nonce itself is valid.
      if (transaction.nonce == std::numeric_limits<std::uint64_t>::max() && !privileged_execution) {
        return evmc::Result{EVMC_REJECTED};
      }

      // Lookup the sender account.
      CuthbertExecutionState::AccountState sender_account = GetAccount(transaction.from);

      // Verify the account nonce.
      if (sender_account.nonce != transaction.nonce && !privileged_execution) {
        return evmc::Result{EVMC_REJECTED};
      }

      // Verify that the sender is an EOA.
      if (sender_account.code && !privileged_execution) {
        return evmc::Result{EVMC_REJECTED};
      }

      // Verify the init-code.
      if (transaction.transaction_type == TransactionType::CREATE_CONTRACT &&
          transaction.data.size() >
              chain_parameters.protocol_parameters.maximum_contract_initcode_size) {
        return evmc::Result{EVMC_REJECTED};
      }

      // Verify the gas price.
      if (transaction.gas_price_limit < FromEVMCInt(transaction_context.tx_gas_price)) {
        return evmc::Result{EVMC_REJECTED};
      }

      // Check the transaction base fee.
      if (transaction.execution_gas_limit < base_gas_fee) {
        return evmc::Result{EVMC_REJECTED};
      }

      if (!privileged_execution) {
        // Verify the account balance.
        if (sender_account.balance < transaction.value +
                FromEVMCInt(transaction_context.tx_gas_price) * transaction.execution_gas_limit) {
          return evmc::Result{EVMC_REJECTED};
        }

        // Deduct the gas fee from the sender.
        sender_account.balance -=
            FromEVMCInt(transaction_context.tx_gas_price) * transaction.execution_gas_limit;

        // Increment the account nonce, but only if this is not a create transaction.
        if (transaction.transaction_type != TransactionType::CREATE_CONTRACT) {
          sender_account.nonce += 1;
        }
      }

      // And apply the sender account changes before the transaction begins.
      SetAccount(transaction.from, sender_account);
    }

    // Create the outer evmc message.
    evmc_message message;
    if (transaction.transaction_type == TransactionType::CREATE_CONTRACT) {
      message.kind = EVMC_CREATE;
    } else {
      message.kind = EVMC_CALL;
    }
    message.flags = 0;
    message.depth = 0;
    message.gas = static_cast<std::int64_t>(transaction.execution_gas_limit);
    message.recipient = ToEVMC(transaction.to);
    message.sender = ToEVMC(transaction.from);
    message.input_data = transaction.data.data();
    message.input_size = transaction.data.size();
    message.value = ToEVMC(transaction.value);
    message.code_address = message.recipient;

    // Deduct the base fee from the gas.
    RELEASE_ASSERT(base_gas_fee <= message.gas);
    message.gas -= static_cast<std::int64_t>(base_gas_fee);

    // Then run the call of the outer message.
    evmc::Result result = call(message);

    // Destroy any contracts which were self destructed during the transaction.
    for (const Address& address :
         current_execution_state.accounts_to_self_destruct_after_transaction) {
      // First burn any balance in this account.
      TransferBalance(address, ZeroAddress(), FromEVMCInt(get_balance(ToEVMC(address))));

      // Then set the account to the empty account.
      CuthbertExecutionState::AccountState account_state = GetAccount(address);
      account_state.code.reset();
      account_state.balance = 0;
      account_state.nonce = 0;
      SetAccount(address, account_state);
    }

    if (!privileged_execution) {
      // Refund the gas which was not used to the sender.
      std::uint64_t unused_gas = result.gas_left;
      {
        CuthbertExecutionState::AccountState sender_account = GetAccount(transaction.from);
        sender_account.balance +=
            uint256{unused_gas} * FromEVMCInt(transaction_context.tx_gas_price);
        SetAccount(transaction.from, sender_account);
      }

      // And send the non-refunded gas money to the node committee contract.
      std::uint64_t used_gas = transaction.execution_gas_limit - unused_gas;
      CuthbertExecutionState::AccountState node_committee_account =
          GetAccount(EnshrinedContracts::kNodeCommitteeAddress);
      node_committee_account.balance +=
          uint256{used_gas} * FromEVMCInt(transaction_context.tx_gas_price);
      SetAccount(EnshrinedContracts::kNodeCommitteeAddress, node_committee_account);
    }

    return result;
  }

  CuthbertExecutionState::AccountState GetAccount(const Address& address) const {
    // The execution state _must_ contain any accessed data, so the transaction has diverged if it
    // does not contain this account (even if that's representing a non-existent account).
    if (!current_execution_state.account_state.contains(address)) {
      has_diverged = true;
      spdlog::warn("Cuthbert attempted to read account {} which was not in the pre-state.",
                   address);
      // Return the default account as it now does not matter how the transaction executes.
      return {};
    }
    return current_execution_state.account_state.at(address);
  }

  // Gets an account that may or may not exist (i.e. cuthbert will not error if this doesn't exist).
  Optional<CuthbertExecutionState::AccountState> GetAccountOptional(const Address& address) const {
    if (!current_execution_state.account_state.contains(address)) {
      // Return nullopt
      return std::nullopt;
    }
    return current_execution_state.account_state.at(address);
  }

  void SetAccount(const Address& address, const CuthbertExecutionState::AccountState& account) {
    // The execution state _must_ contain any accessed data, so the transaction has diverged if it
    // does not contain this account (even if that's representing a non-existent account).
    if (!current_execution_state.account_state.contains(address)) {
      has_diverged = true;
      spdlog::warn("Cuthbert attempted to set account {} which was not in the pre-state.", address);
      return;
    }
    current_execution_state.account_state.at(address) = account;
  }

  uint256 GetStorageKey(const Address& address, uint256 key) const {
    // The execution state _must_ contain any accessed data, so the transaction has diverged if it
    // does not contain this storage slot.
    CuthbertExecutionState::AccountStorageKey account_key{address, key};
    if (!current_execution_state.contract_state.contains(account_key)) {
      has_diverged = true;
      spdlog::warn(
          "Cuthbert attempted to read storage key {} on account {} which was not in the "
          "pre-state.",
          key, address);
      return 0;
    }
    return current_execution_state.contract_state.at(account_key);
  }

  void SetStorageKey(const Address& address, uint256 key, uint256 value) {
    // The execution state _must_ contain any accessed data, so the transaction has diverged if it
    // does not contain this storage slot.
    CuthbertExecutionState::AccountStorageKey account_key{address, key};
    if (!current_execution_state.contract_state.contains(account_key)) {
      has_diverged = true;
      spdlog::warn(
          "Cuthbert attempted to write storage key {} on account {} which was not in the "
          "pre-state.",
          key, address);
      return;
    }
    current_execution_state.contract_state.at(account_key) = value;
  }

  virtual bool account_exists(const evmc::address& addr) const noexcept override {
    // Ethereum (and Somnia) defines an empty account as balance = nonce = code = 0.
    CuthbertExecutionState::AccountState account = GetAccount(FromEVMC(addr));
    return account.balance != 0 || account.nonce != 0 || !account.code;
  }

  virtual evmc::bytes32 get_storage(const evmc::address& addr,
                                    const evmc::bytes32& key) const noexcept override {
    return ToEVMC(GetStorageKey(FromEVMC(addr), FromEVMCInt(key)));
  }

  virtual evmc_storage_status set_storage(const evmc::address& addr, const evmc::bytes32& key,
                                          const evmc::bytes32& value) noexcept override {
    SetStorageKey(FromEVMC(addr), FromEVMCInt(key), FromEVMCInt(value));
    // Somnia does not use Ethereum's storage gas semantics, the op-gas gets corrected by the
    // tracer.
    return EVMC_STORAGE_ADDED;
  }

  virtual evmc::uint256be get_balance(const evmc::address& addr) const noexcept override {
    return ToEVMC(GetAccount(FromEVMC(addr)).balance);
  }

  virtual size_t get_code_size(const evmc::address& addr) const noexcept override {
    return GetAccount(FromEVMC(addr)).code.value_or(std::vector<std::uint8_t>{}).size();
  }

  virtual evmc::bytes32 get_code_hash(const evmc::address& addr) const noexcept override {
    auto optional_account = GetAccountOptional(FromEVMC(addr));
    if (!optional_account || optional_account->IsEmpty()) {
      // Return zero for non-existent accounts.
      return ToEVMC(ZeroHash());
    }

    if (!optional_account->code) {
      // Return the empty code hash for non-contracts.
      return ToEVMC(Keccak256::HashData({}));
    }

    // Otherwise return the code hash.
    return ToEVMC(Keccak256::HashData(*optional_account->code));
  }

  virtual size_t copy_code(const evmc::address& addr, size_t code_offset, uint8_t* buffer_data,
                           size_t buffer_size) const noexcept override {
    std::vector<std::uint8_t> code =
        GetAccount(FromEVMC(addr)).code.value_or(std::vector<std::uint8_t>{});
    if (code_offset < code.size()) {
      std::size_t bytes_to_copy = std::min(code.size() - code_offset, buffer_size);
      memcpy(buffer_data, code.data() + code_offset, bytes_to_copy);
      return bytes_to_copy;
    } else {
      return 0;
    }
  }

  virtual bool selfdestruct(const evmc::address& addr,
                            const evmc::address& beneficiary) noexcept override {
    // Move the balance of the account to the beneficiary.
    TransferBalance(FromEVMC(addr), FromEVMC(beneficiary), FromEVMCInt(get_balance(addr)));

    if (current_execution_state.contracts_created_during_transaction.contains(FromEVMC(addr))) {
      // This contract was created during this transaction, so it can be destructed. Burn the
      // balance in the contract account by sending it to the zero account.
      TransferBalance(FromEVMC(addr), ZeroAddress(), FromEVMCInt(get_balance(addr)));

      // Then queue the transaction for destruction.
      current_execution_state.accounts_to_self_destruct_after_transaction.emplace(FromEVMC(addr));
    }

    // Determine if this account has already been queued for destruction.
    bool first_destruction =
        !current_execution_state.accounts_to_self_destruct_after_transaction.contains(
            FromEVMC(addr));
    return first_destruction;
  }

  virtual evmc::Result call(const evmc_message& message) noexcept override {
    // Notify the tracer that this call frame has started.
    bool should_run_call_frame = op_tracer->on_call_frame_start(message);

    // Then run the call frame logic.
    evmc::Result result;
    if (!should_run_call_frame) {
      // The call frame should not run as it ran out of gas before any op was executed (and could
      // therefore be corrected).
      result = evmc::Result{EVMC_OUT_OF_GAS};

      // We don't need to execute anything in this case, as all side effects of the call frame will
      // be reverted when this call frame fails with the out of gas. The one exception to this is on
      // contract creations, where the sender account nonce is incremented _regardless_ of the call
      // frame error code. Run the pre-snapshot contract creation logic in this case.
      if (message.kind == EVMC_CREATE || message.kind == EVMC_CREATE2) {
        RunCreatePreSnapshot(message);
      }
    } else if (message.kind == EVMC_CREATE || message.kind == EVMC_CREATE2) {
      result = RunCreate(message);
    } else {
      result = RunCall(message);
    }

    // Notify the tracer that this call frame has ended.
    op_tracer->on_call_frame_end(result.raw());
    return result;
  }

  evmc::Result RunCall(const evmc_message& message) {
    RELEASE_ASSERT(message.kind != EVMC_CREATE && message.kind != EVMC_CREATE2);

    // Check the call stack depth.
    if (message.depth >= 1025) {
      return evmc::Result{EVMC_CALL_DEPTH_EXCEEDED};
    }

    // Take a snapshot of the current execution state before this call, in the case we need to
    // revert back to it.
    auto state_snapshot = current_execution_state;

    if ((message.kind == EVMC_CALL || message.kind == EVMC_CALLCODE) &&
        FromEVMCInt(message.value) > 0) {
      // See if the sender has enough value.
      if (FromEVMCInt(get_balance(message.sender)) < FromEVMCInt(message.value)) {
        return evmc::Result{EVMC_INSUFFICIENT_BALANCE};
      }

      // Move the value.
      TransferBalance(FromEVMC(message.sender), FromEVMC(message.recipient),
                      FromEVMCInt(message.value));
    }

    evmc::Result result;
    if (evmone::state::is_precompile(EVMC_CANCUN, message.code_address)) {
      // This is a precompile. Execute it.
      result = evmone::state::call_precompile(EVMC_CANCUN, message);
    } else {
      // This is not a precompile. Load the code of the contract account. This will be empty if
      // the target is not a contract.
      std::vector<std::uint8_t> code =
          GetAccount(FromEVMC(message.code_address)).code.value_or(std::vector<std::uint8_t>{});

      // Then execute the call frame using the vm.
      result = evmc_vm.execute(*this, EVMC_CANCUN, message, code.data(), code.size());
    }

    if (result.status_code != EVMC_SUCCESS) {
      // The call frame failed, revert to the snapshot before the call frame.
      current_execution_state = std::move(state_snapshot);
    }

    return result;
  }

  evmc::Result RunCreate(const evmc_message& message) {
    // Run the pre-snapshot logic.
    evmc::Result result = RunCreatePreSnapshot(message);
    if (result.status_code != EVMC_SUCCESS) {
      return result;
    }

    // Then run the post-snapshot logic.
    return RunCreatePostSnapshot(message);
  }

  // This runs the part of the contract creation call frame _before_ taking the state snapshot. This
  // is split up, as the contract creation applies certain changes to the world state even if the
  // call frame runs out of gas.
  evmc::Result RunCreatePreSnapshot(const evmc_message& message) {
    RELEASE_ASSERT(message.kind == EVMC_CREATE || message.kind == EVMC_CREATE2);

    // Check the call stack depth.
    if (message.depth >= 1025) {
      return evmc::Result{EVMC_CALL_DEPTH_EXCEEDED};
    }

    // See if the creator has enough value.
    if (FromEVMCInt(get_balance(message.sender)) < FromEVMCInt(message.value)) {
      return evmc::Result{EVMC_INSUFFICIENT_BALANCE};
    }

    // Increment the nonce of the sender account. This is done before taking a snapshot, as it is
    // persisted even if the create reverts. We only do this when not in privileged mode, which
    // matches Somnia.
    if (!privileged_execution) {
      CuthbertExecutionState::AccountState sender_account = GetAccount(FromEVMC(message.sender));
      if (sender_account.nonce == std::numeric_limits<std::uint64_t>::max()) {
        // Incrementing this nonce will overflow.
        return evmc::Result{EVMC_FAILURE};
      }
      sender_account.nonce++;
      SetAccount(FromEVMC(message.sender), sender_account);
    }

    return evmc::Result{EVMC_SUCCESS};
  }

  evmc::Result RunCreatePostSnapshot(evmc_message message) {
    RELEASE_ASSERT(message.kind == EVMC_CREATE || message.kind == EVMC_CREATE2);

    // Calculate the address of the new contract.
    Address contract_address;
    {
      if (message.kind == EVMC_CREATE2) {
        // This contract is created via CREATE2. We need to extract the contract init code from
        // the request call data to create the contract address.
        ByteSpanConst init_code{message.input_data, message.input_size};

        // We then need to run the Keccak256 hash over the init code.
        Hash init_code_hash = Keccak256::HashData(init_code);

        // Then use this hash to calculate the address.
        contract_address = CreateContractAddressSalted(
            FromEVMC(message.sender), FromEVMCInt(message.create2_salt), init_code_hash);
      } else {
        // This contract is created via CREATE. We use the sender nonce - 1 as the sender nonce was
        // incremented in `RunCreatePreSnapshot`, unless we are in privileged mode.
        CuthbertExecutionState::AccountState sender_account = GetAccount(FromEVMC(message.sender));
        std::uint64_t nonce_before_call_frame = sender_account.nonce;
        if (!privileged_execution) {
          RELEASE_ASSERT(sender_account.nonce > 0);
          nonce_before_call_frame = sender_account.nonce - 1;
        }
        contract_address = CreateContractAddress(FromEVMC(message.sender), nonce_before_call_frame);
      }
    }

    // And set this contract address on the EVM message.
    message.recipient = ToEVMC(contract_address);

    // Take a snapshot of the current execution state before this call, in the case we need to
    // revert back to it.
    auto state_snapshot = current_execution_state;

    // Run the pre-execution logic.
    {
      // Load the account of the new contract being created.
      CuthbertExecutionState::AccountState new_account = GetAccount(contract_address);

      // See if this is a collision with an existing account.
      if (new_account.nonce != 0 || new_account.code) {
        return evmc::Result{EVMC_FAILURE};
      }

      // Set the new account nonce to 1.
      new_account.nonce = 1;
      SetAccount(contract_address, new_account);
    }

    // Move the value.
    TransferBalance(FromEVMC(message.sender), contract_address, FromEVMCInt(message.value));

    // Load the init code, which is the call frame data.
    std::vector<std::uint8_t> init_code{message.input_data,
                                        message.input_data + message.input_size};

    // Then clear the call data on the message.
    message.input_data = nullptr;
    message.input_size = 0;

    // Mark that this contract was created in this transaction.
    current_execution_state.contracts_created_during_transaction.insert(contract_address);

    // Then execute the call frame using the vm.
    evmc::Result result =
        evmc_vm.execute(*this, EVMC_CANCUN, message, init_code.data(), init_code.size());

    // Set the created contract account.
    result.create_address = ToEVMC(contract_address);

    if (result.status_code == EVMC_SUCCESS) {
      // The creation succeeded. Load the created code.
      std::vector<std::uint8_t> created_code{result.output_data,
                                             result.output_data + result.output_size};

      // Check failure cases
      if (created_code.size() >
          chain_parameters.protocol_parameters.maximum_contract_bytecode_size) {
        // Size too big.
        result = evmc::Result{EVMC_FAILURE};
      } else if (created_code.size() >= 1 && created_code[0] == 0xEF) {
        // Bytecode cannot start with 0xEF since EIP-3541.
        result = evmc::Result{EVMC_FAILURE};
      }

      // Load the versioned parameters for the current block.
      const VersionedProtocolParameters& versioned_parameters =
          chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
              transaction_context.block_number);

      // Try and consume the gas required to deploy this code.
      std::uint64_t deployment_gas_required =
          versioned_parameters.execution_gas_per_byte_of_created_contract_code *
          created_code.size();
      if (result.gas_left < deployment_gas_required) {
        result = evmc::Result{EVMC_FAILURE};
      } else {
        result.gas_left -= deployment_gas_required;
      }

      // Set the code on the account.
      CuthbertExecutionState::AccountState new_account = GetAccount(contract_address);
      new_account.code = std::move(created_code);
      SetAccount(contract_address, new_account);

      // We then clear the return data to avoid it getting propagated to the caller. We have to
      // re-assign to a new result so that the output data is appropriately freed.
      result = evmc::Result{result.status_code, result.gas_left, result.gas_refund,
                            result.create_address};
    }

    if (result.status_code != EVMC_SUCCESS) {
      // The call frame failed, revert to the snapshot before the call frame.
      current_execution_state = std::move(state_snapshot);
    }

    return result;
  }

  virtual evmc_tx_context get_tx_context() const noexcept override {
    return transaction_context;
  }

  virtual evmc::bytes32 get_block_hash(int64_t block_number) const noexcept override {
    return ToEVMC(previous_block_hashes->GetBlock(block_number));
  }

  virtual void emit_log(const evmc::address& addr, const uint8_t* data, size_t data_size,
                        const evmc::bytes32 topics[], size_t num_topics) noexcept override {
    TransactionLog& log = current_execution_state.logs.emplace_back();
    log.address = FromEVMC(addr);
    log.data.assign(MallocDynamicSlabAllocator(), data, data + data_size);
    log.topics.resize(MallocDynamicSlabAllocator(), num_topics);
    for (std::size_t i = 0; i < num_topics; i++) {
      log.topics[i] = FromEVMCHash(topics[i]);
    }
  }

  virtual evmc_access_status access_account(const evmc::address& addr) noexcept override {
    // Somnia does not treat warm and cold accounts separately.
    return EVMC_ACCESS_COLD;
  }

  virtual evmc_access_status access_storage(const evmc::address& addr,
                                            const evmc::bytes32& key) noexcept override {
    // Somnia does not treat warm and cold storage separately.
    return EVMC_ACCESS_COLD;
  }

  virtual evmc::bytes32 get_transient_storage(const evmc::address& addr,
                                              const evmc::bytes32& key) const noexcept override {
    CuthbertExecutionState::AccountStorageKey account_key{FromEVMC(addr), FromEVMCInt(key)};
    if (current_execution_state.transient_state.contains(account_key)) {
      return ToEVMC(current_execution_state.transient_state.at(account_key));
    } else {
      return ToEVMC(uint256{0});
    }
  }

  virtual void set_transient_storage(const evmc::address& addr, const evmc::bytes32& key,
                                     const evmc::bytes32& value) noexcept override {
    CuthbertExecutionState::AccountStorageKey account_key{FromEVMC(addr), FromEVMCInt(key)};
    current_execution_state.transient_state[account_key] = FromEVMCInt(value);
  }
};

}  // namespace somnia::cuthbert