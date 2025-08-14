#pragma once

#include "genesis_state.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/block.h"
#include "somnia/state/execution_state.h"

namespace somnia {

struct GenesisBlockGenerator {
  GenesisBlockGenerator(const ChainParameters& in_chain_parameters,
                        StorageDatabase& storage_database,
                        std::vector<crypto::PublicKeys> genesis_validators,
                        const GenesisState& genesis_state, bool add_development_admin_to_contract,
                        Address genesis_delegation_address = ZeroAddress());

  // These transaction logs are created via `somnia_createTransactionLog`. They are Zstd streaming
  // compressed transactions to apply.
  void ApplyTransactionLog(const std::string& filename, bool allow_failures = false);
  LedgerBlock Finalise(bool generate_hash_prefix = false);
  bool HasAccount(const Address& address);
  void AddAccount(const Address& address, uint256 genesis_balance, std::uint64_t account_nonce = 0,
                  Optional<std::vector<std::uint8_t>> contract_code = std::nullopt,
                  Optional<AccountId> account_id = std::nullopt);
  void SetContractStorageSlot(const Address& address, const Hash& key, const uint256& value);
  std::vector<std::uint8_t> ExecuteTransaction(const TransactionView& transaction);
  void DeployEnshrinedContract(const Address& deployer_account, const Address& contract_address,
                               ByteSpanConst init_code);

private:
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  std::unique_ptr<WorldState> world_state;
  std::unique_ptr<WorldStateModifier> world_state_modifier;
  std::unique_ptr<struct TransactionExecutor> transaction_executor;

  void AdjustGenesisBlockToGetHashPrefix(LedgerBlock& ledger_block);
};

}  // namespace somnia