#include "somnia/genesis/genesis_block_generator.h"

#include "somnia/contracts/genesis_deploy_contract.h"
#include "somnia/contracts/staking_contract.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/history/types.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/compression.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/state/contract_storage.impl.h"
#include "somnia/state/transaction_encoding.h"

namespace somnia {

GenesisBlockGenerator::GenesisBlockGenerator(const ChainParameters& in_chain_parameters,
                                             StorageDatabase& storage_database,
                                             std::vector<crypto::PublicKeys> genesis_validators,
                                             const GenesisState& genesis_state,
                                             bool add_development_admin_to_contract,
                                             Address genesis_delegation_address)
: chain_parameters{in_chain_parameters}, storage_database{storage_database} {
  // Force disable the debug recorder on the genesis world state.
  chain_parameters.local_parameters.world_state_local_parameters.ForEachParameters(
      [](ice::IceLocalParameters& parameters) { parameters.enable_debug_recorder = false; });

  // Don't compile contracts during genesis.
  chain_parameters.local_parameters.prism_parameters.enable_compiler = false;

  // Create the genesis world state.
  world_state = std::make_unique<WorldState>(chain_parameters);
  world_state_modifier = std::make_unique<WorldStateModifier>(*world_state);

  // Create a transaction executor.
  transaction_executor = std::make_unique<TransactionExecutor>(chain_parameters, *world_state);

  // Create the singleton state.
  SingletonKey singleton_key;
  world_state_modifier->singleton_state.CreateValue(singleton_key).value();

  // Add the genesis accounts.
  for (const auto& [address, account_data] : genesis_state.accounts) {
    AddAccount(address, account_data.balance, account_data.account_nonce,
               account_data.contract_code);

    for (const auto& [key, value] : account_data.storage_slots) {
      SetContractStorageSlot(address, key, value);
    }
  }

  // Make sure the zero address account is created because it is used to deploy the enshrined
  // contracts
  if (!HasAccount(ZeroAddress())) {
    AddAccount(ZeroAddress(), 0, 0);
  }

  // Deploy the enshrined contracts using the genesis deployer contract.
  GenesisDeployContract::DeployAtGenesis(*transaction_executor);

  if (add_development_admin_to_contract) {
    // And create the DEVELOPMENT_ADMIN account, with the correct role to the hardcoded account.
    AddAccount(StakingContract::kDeveloperAdminAddress, uint256(1) << 200, 0);
    ExecuteTransaction(StakingContract::CreateGrantRoleTransaction(
        ZeroAddress(), StakingContract::kDeveloperAdminAddress, "DEVELOPMENT_ADMIN"));
    spdlog::info("Added DEVELOPMENT_ADMIN account to staking contract");
  }

  spdlog::info("Setting up delegated staking with {}", genesis_delegation_address);

  // Grant the STAKER_ROLE to the genesis delegation address to allow it to perform staking
  ExecuteTransaction(StakingContract::CreateGrantRoleTransaction(
      ZeroAddress(), genesis_delegation_address, "STAKER_ROLE"));

  // Add the genesis validators to the genesis committee.
  for (const auto& genesis_validator : genesis_validators) {
    // The genesis validators must be one of the accounts.
    RELEASE_ASSERT(HasAccount(genesis_validator.GetAddress()));
    spdlog::info("Adding {} to genesis committee with delegation from {}",
                 genesis_validator.GetAddress(), genesis_delegation_address);

    // Grant the STAKER_ROLE to the validator.
    ExecuteTransaction(StakingContract::CreateGrantRoleTransaction(
        ZeroAddress(), genesis_validator.GetAddress(), "STAKER_ROLE"));

    // Add the validator to the genesis committee via delegated stake
    GenesisDeployContract::AddDelegatedNodeToGenesisCommittee(
        *transaction_executor, genesis_validator.GetAddress(), genesis_delegation_address,
        genesis_validator);

    // Set the delegated stake rate to 100%.
    ExecuteTransaction(StakingContract::CreateSetValidatorDelegatedStakeRateTransaction(
        genesis_validator.GetAddress(), 10000));
  }

  // These validators will have been added to the FUTURE epoch, so move forwards two epochs to
  // make the genesis epoch the CURRENT epoch, finalising each FUTURE epoch before we move to the
  // next one.
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(*transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(*transaction_executor, 0));
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(*transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(*transaction_executor, 0));
}

void GenesisBlockGenerator::ApplyTransactionLog(const std::string& filename, bool allow_failures) {
  spdlog::info("Applying transaction log from {}", filename);

  // Load the file.
  FileReader reader{filename};

  // And load a streaming decompressor.
  ZstdCompression decompressor{ZstdCompression::Mode::kStreaming, {}};

  // And read messages one at a time. The APICreateTransactionLogRPCHandler writes the serialised
  // ConsensusBlock, followed by the transaction.
  std::vector<std::uint8_t> compressed_data;
  auto read_message = [&](std::vector<std::uint8_t>& message) {
    // Load the compressed data.
    std::uint32_t next_compressed_length;
    RELEASE_ASSERT(reader.ReadStaticType(next_compressed_length));
    compressed_data.resize(next_compressed_length);
    RELEASE_ASSERT(reader.ReadSizedData(compressed_data));

    // Decompress it.
    message.clear();
    RELEASE_ASSERT(decompressor.Decompress(compressed_data, message, 1ull * 1024 * 1024 * 1024));
  };

  // Keep track of the result distributions.
  std::array<std::size_t, static_cast<std::size_t>(TransactionStatus::kNumValues)>
      result_distribution;
  result_distribution.fill(0);

  // Then read and apply the transactions.
  std::vector<TransactionView> transactions;
  std::vector<std::uint8_t> encoded_consensus_block;
  std::vector<std::uint8_t> encoded_transaction_bundle;
  std::uint64_t num_transactions = 0;
  while (reader.HasMoreData()) {
    // Load the consensus block.
    read_message(encoded_consensus_block);
    ConsensusBlock consensus_block =
        smash::DeserialiseFromBufferChecked<ConsensusBlock>(encoded_consensus_block);

    // Then load the transaction.
    read_message(encoded_transaction_bundle);

    // This is a new encoded bundle. Load the transaction.
    switch (TransactionBundleDecoder::GetTransactionBundleType(encoded_transaction_bundle)) {
    case TransactionBundleType::SINGLE_TRANSACTION: {
      transactions.resize(1);
      if (!TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
              chain_parameters,
              chain_parameters.protocol_parameters.GetGenesisVersionedParameters(),
              encoded_transaction_bundle, std::nullopt, transactions[0])) {
        spdlog::warn("Attempt to replay invalid transaction {}. Skipping.",
                     TransactionBundleDecoder::GetSingleTransactionId(encoded_transaction_bundle));
        transactions.clear();
        break;
      }
      break;
    }
    case TransactionBundleType::TRANSACTION_BATCH: {
      transactions.resize(TransactionBundleDecoder::GetNumTransactions(encoded_transaction_bundle));
      if (!TransactionBundleDecoder::DecodeAndValidateTransactionBatch(
              chain_parameters, consensus_block.block_number, *world_state,
              encoded_transaction_bundle, transactions)) {
        spdlog::warn("Attempt to replay invalid transaction batch . Skipping.");
        transactions.clear();
        break;
      }
    }
    default:
      UNREACHABLE
    }

    // Then load the consensus block into the chain state, so that the transactions are executed
    // with the same context. We need to override the expected next block number here since
    // transaction log blocks may not be incremental from 0.
    world_state->chain_state.ResetBlockHashStore();
    // We need to provide the most recent 256 blocks to the chain state, otherwise execution will
    // block waiting for them. We don't, however, have all of the blocks in the replay log, so we
    // just fill with zeros seeing as this is a best effort replay.
    //
    // TODO add full block history to replay log.
    std::size_t num_previous_blocks = std::min<std::size_t>(consensus_block.block_number, 256);
    for (std::size_t i = 0; i < num_previous_blocks; i++) {
      world_state->chain_state.SetLedgerBlockHash(
          consensus_block.block_number - num_previous_blocks + i, ZeroHash());
    }

    // We don't have the gas price included in the transaction logs, so we just use the base fee for
    // now.
    uint256 gas_price = chain_parameters.protocol_parameters
                            .GetVersionedParametersForBlock(consensus_block.block_number)
                            .base_execution_gas_price;
    world_state->chain_state.SetBlock(consensus_block, gas_price);

    // Then execute each of the transactions.
    for (const auto& transaction : transactions) {
      if (transaction.to == EnshrinedContracts::kNodeCommitteeAddress) {
        // Skip node committee transactions, as this interfers with this new chain's epochs.
        continue;
      }

      TransactionExecutor::ExecutionParameters execution_parameters;
      TransactionReceipt receipt;
      transaction_executor->ExecuteTransaction(transaction, receipt, execution_parameters);
      if (!allow_failures && receipt.status != TransactionStatus::SUCCESS) {
        spdlog::error("Replayed transaction failed:\n{}\n{}", transaction, receipt);
        RELEASE_ASSERT(false);
      }
      // And update our result distribution.
      result_distribution[static_cast<std::size_t>(receipt.status)]++;
      num_transactions++;
    }
  }

  spdlog::info("Transaction log finished with {} transactions.", num_transactions);

  // Log the frequency of each transaction status in the replay.
  for (std::size_t status = 0; status < result_distribution.size(); status++) {
    spdlog::info("Transaction status {}: {}.", static_cast<TransactionStatus>(status),
                 result_distribution[status]);
  }
}

LedgerBlock GenesisBlockGenerator::Finalise(bool generate_hash_prefix) {
  RELEASE_ASSERT(world_state);

  // Create the genesis consensus block.
  ConsensusBlock consensus_block;
  consensus_block.block_number = 0;
  consensus_block.timestamp = 0;
  consensus_block.proposer_address = ZeroAddress();
  consensus_block.parent_consensus_block_hash = ZeroHash();
  consensus_block.delayed_ledger_block_number = 0;
  consensus_block.delayed_ledger_block_hash = ZeroHash();
  consensus_block.proposer_address = ZeroAddress();
  consensus_block.block_resources = {};
  consensus_block.consensus_block_hash = consensus_block.CalculateHash();

  // Use the genesis base gas fee.
  uint256 gas_price =
      chain_parameters.protocol_parameters.GetGenesisVersionedParameters().base_execution_gas_price;

  // Reset the execution chain state and apply the genesis consensus block.
  world_state->chain_state.ResetBlockHashStore();
  world_state->chain_state.SetBlock(consensus_block, gas_price);

  // Snapshot the world states. This will write the snapshots into the blob store.
  Hash execution_state_snapshot = world_state->TakeSnapshot(storage_database);

  // Then destroy the databases.
  world_state.reset();
  transaction_executor.reset();

  // Then create the genesis ledger block.
  LedgerBlock genesis_block;
  genesis_block.parent_ledger_block_hash = ZeroHash();
  genesis_block.consensus_block = consensus_block;
  genesis_block.execution_block.transaction_ids_hash = smash::HashValue<std::vector<Hash>>({});
  genesis_block.execution_block.receipts_hash = BLAKE3::HashData(ByteSpanConst());
  genesis_block.execution_block.execution_gas_used = 0;
  genesis_block.execution_block.execution_state_snapshot = execution_state_snapshot;
  genesis_block.execution_block.state_snapshot_block_number = 0;
  genesis_block.execution_block.operation_sequence_hash = 0;
  if (generate_hash_prefix) {
    AdjustGenesisBlockToGetHashPrefix(genesis_block);
  }
  genesis_block.ledger_block_hash = genesis_block.CalculateHash(chain_parameters);

  // Then place the genesis block into the storage database, as a historical ledger block (the
  // same way the HistoryStage adds ledger blocks), as well as a protocol ledger block (so that it
  // can be requested by other peers, and used for consensus commitments).
  storage_database.SetSmashData(
      StorageKey::KeyFromHash(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH,
                              genesis_block.ledger_block_hash),
      genesis_block);
  history::HistoricalLedgerBlock historical_ledger_block;
  historical_ledger_block.ledger_block = genesis_block;
  storage_database.SetSmashData(
      StorageKey::KeyFromHash(StorageKeyType::HISTORICAL_BLOCKS, genesis_block.ledger_block_hash),
      historical_ledger_block);
  storage_database.SetSmashData(StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER,
                                                       genesis_block.consensus_block.block_number),
                                genesis_block.ledger_block_hash);

  // And update the latest startable block number to make the bootstrapping logic attempt to load
  // the genesis block.
  storage_database.SetSmashData<std::pair<LedgerBlockNumber, Hash>>(
      StorageKey::SingletonKey(StorageKeyType::LATEST_STARTABLE_LEDGER_BLOCK),
      {genesis_block.consensus_block.block_number, genesis_block.ledger_block_hash});

  // And set the genesis block hash, which the bootstrapping logic will then use when it tries to
  // load from the genesis block.
  storage_database.SetSmashData(StorageKey::SingletonKey(StorageKeyType::GENESIS_BLOCK_HASH),
                                genesis_block.ledger_block_hash);

  // We also need to copy the SNAPSHOT_BLOBs generated from the world state snapshot into the
  // GENESIS_SNAPSHOT_BLOB key type. We use a dedicated non-pruned key type for these blobs to
  // ensure that all nodes in the network have saved this data, as it is required for a chain
  // replay.
  std::vector<Hash> genesis_snapshot_blobs;
  RELEASE_ASSERT(WorldState::EnsureDataForSnapshot(
      storage_database, genesis_block.execution_block.execution_state_snapshot,
      genesis_snapshot_blobs));
  for (const Hash& genesis_blob_hash : genesis_snapshot_blobs) {
    storage_database.SetData(
        StorageKey::KeyFromHash(StorageKeyType::GENESIS_SNAPSHOT_BLOB, genesis_blob_hash),
        storage_database.GetDataChecked(
            StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, genesis_blob_hash)));
  }

  return genesis_block;
}

bool GenesisBlockGenerator::HasAccount(const Address& address) {
  return world_state->account_state.GetWithoutModifyingDatabase(address).has_value();
}

void GenesisBlockGenerator::AddAccount(const Address& address, uint256 genesis_balance,
                                       std::uint64_t account_nonce,
                                       Optional<std::vector<std::uint8_t>> contract_code,
                                       Optional<AccountId> account_id) {
  if (HasAccount(address)) {
    spdlog::warn(
        "GenesisBlockGenerator not adding account {} as it is already present in the genesis "
        "world state.",
        address);
    return;
  }

  // Create the account.
  EXPECT(world_state_modifier->CreateAccount(address));

  // Then set the initial balances.
  ExecutionAccountState& execution_account_state =
      **world_state_modifier->account_state.GetReference(address);
  GenesisBalanceManager::SetGenesisBalance(execution_account_state, genesis_balance);
  execution_account_state.account_transaction_nonce = account_nonce;

  if (account_id) {
    // Override the account ID.
    execution_account_state.account_id = *account_id;
  }

  if (contract_code) {
    // Add the contract code to cabinet.
    execution_account_state.contract_key = world_state->cabinet.AddContract(*contract_code);
    execution_account_state.SetAsContractAccount();
  }
}

void GenesisBlockGenerator::SetContractStorageSlot(const Address& address, const Hash& key,
                                                   const uint256& value) {
  // Load the account state.
  RELEASE_ASSERT(world_state->account_state.GetWithoutModifyingDatabase(address));
  ExecutionAccountState execution_account_state =
      *world_state->account_state.GetWithoutModifyingDatabase(address);

  // And get or create the storage slot.
  EXPECT(ContractStorage::WriteIntegerKey(world_state->chain_state.CurrentVersionedParameters(),
                                          Uint256FromHash(key), execution_account_state.account_id,
                                          *world_state_modifier, value));
}

std::vector<std::uint8_t>
GenesisBlockGenerator::ExecuteTransaction(const TransactionView& transaction) {
  std::vector<std::uint8_t> output;
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.return_data = output;
  execution_parameters.privileged_execution = true;
  TransactionReceipt receipt;
  transaction_executor->ExecuteTransaction(transaction, receipt, execution_parameters);
  if (receipt.status != TransactionStatus::SUCCESS) {
    spdlog::error("Genesis transaction execution failed: {}", receipt.status);
    RELEASE_ASSERT(false);
  }
  return output;
}

void GenesisBlockGenerator::DeployEnshrinedContract(const Address& deployer_account,
                                                    const Address& contract_address,
                                                    ByteSpanConst init_code) {
  transaction_executor->DeployEnshrinedContract(deployer_account, contract_address, init_code);
}

void GenesisBlockGenerator::AdjustGenesisBlockToGetHashPrefix(LedgerBlock& ledger_block) {
  static const std::vector<std::uint8_t> hash_prefix = HexToBytes("0xc1a0de00");
  spdlog::info("Searching for hash prefix {}", hash_prefix);

  // We change the `execution_block.operation_sequence_hash` until we get a hash prefix we want. We
  // run this over many threads to speed it up.
  std::vector<std::thread> search_threads;
  std::size_t num_threads = std::thread::hardware_concurrency();
  std::atomic<std::int64_t> matching_value = -1;
  for (std::size_t i = 0; i < num_threads; i++) {
    search_threads.emplace_back(
        [this, i, &matching_value, num_threads, thread_ledger_block = ledger_block] mutable {
          // Start with the value set to the shard of this thread.
          thread_ledger_block.execution_block.operation_sequence_hash = i;
          while (matching_value < 0) {
            Hash block_hash = thread_ledger_block.CalculateHash(chain_parameters);
            if (std::equal(hash_prefix.begin(), hash_prefix.end(), block_hash.begin())) {
              // This is a matching block.
              matching_value = thread_ledger_block.execution_block.operation_sequence_hash;
              return;
            }
            thread_ledger_block.execution_block.operation_sequence_hash += num_threads;
          }
        });
  }
  for (auto& thread : search_threads) {
    thread.join();
  }

  // Then set the matching value.
  RELEASE_ASSERT(matching_value >= 0);
  ledger_block.execution_block.operation_sequence_hash = matching_value;
  spdlog::info("Adjusted genesis block hash for hash {}",
               ledger_block.CalculateHash(chain_parameters));
}

}  // namespace somnia