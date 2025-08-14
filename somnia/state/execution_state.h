#pragma once

#include "contract_storage.h"
#include "somnia/cabinet/cabinet.h"
#include "somnia/cabinet/cabinet_thread_safe_reader.h"
#include "somnia/cabinet/contract_stager.h"
#include "somnia/ice/common.h"
#include "somnia/ice/ice.h"
#include "somnia/ice/ice_group.h"
#include "somnia/ice/ice_modifier.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/state/common_state.h"
#include "somnia/state/execution_chain_state.h"
#include "somnia/state/execution_state_parameters.h"

namespace somnia {

// This is singleton state stored at execution time.
struct ExecutionSingletonState {
  using Key = SingletonKey;

  bool operator==(const ExecutionSingletonState& other) const {
    return next_account_id == other.next_account_id;
  }

  AccountId GetNewAccountId() {
    RELEASE_ASSERT(next_account_id <= kMaxAccountId);
    return next_account_id++;
  }

  std::size_t GetTotalNumAccounts() const {
    return next_account_id;
  }

  auto CollectProperties() const {
    return smash::Properties(next_account_id);
  }

private:
  AccountId next_account_id = 0;
};

// This is state stored for each user account at execution time.
struct ExecutionAccountState {
  using Key = Address;

  AccountId account_id = 0;
  std::uint64_t account_transaction_nonce = 0;
  // If is_contract == true && contract_key == ContractKey::Zero(), then the contract code has
  // not been committed to Cabinet yet and must be in staging.
  cabinet::Cabinet::ContractKey contract_key = cabinet::Cabinet::ContractKey::Zero();
  bool account_has_bls_key_linked = false;

private:
  // We keep the balance private, and make sure it can only be modified while maintaining total
  // conserved balance. This balance can be modified using `BalanceManager` and accessed with
  // `GetBalance`.
  uint256 balance = 0;
  friend struct BalanceManager;
  friend struct GenesisBalanceManager;
  friend struct TestBalanceManager;

  // And we control if this is a contract via exposed methods only.
  bool is_contract = false;

public:
  auto CollectProperties() const {
    return smash::Properties(account_id, account_transaction_nonce, balance, contract_key,
                             account_has_bls_key_linked, is_contract);
  }

  void SetAsContractAccount() {
    // As per EIP-161, new contracts must set its account nonce to 1.
    // https://eips.ethereum.org/EIPS/eip-161

    // Note that it is possible to have a valid contract account with nonce 0 when running Somnia
    // with state override. This is useful only for Ethereum equivalence tests.
    is_contract = true;
    account_transaction_nonce = 1;
  }

  void SetAsEmptyContractAccount() {
    // This account must be a contract.
    RELEASE_ASSERT(is_contract);
    // Only accounts with 0 balance can be emptied. Otherwise, it may belong to a user.
    RELEASE_ASSERT(balance == 0);
    // A contract account cannot have a BLS key linked to it.
    RELEASE_ASSERT(!account_has_bls_key_linked);

    is_contract = false;
    account_transaction_nonce = 0;
    contract_key = cabinet::Cabinet::ContractKey::Zero();
  }

  bool IsEmpty() const {
    // As per EIP-161, Ethereum defines an "empty" account as an account with nonce = 0, empty
    // balance, and no contract code.
    return account_transaction_nonce == 0 && balance == 0 && !is_contract &&
        contract_key == cabinet::Cabinet::ContractKey::Zero() && !account_has_bls_key_linked;
  }

  // Ethereum allows a contract to be created with the address of an existent account, if the nonce,
  // code, and storage is empty. The balance is allowed to be non-zero.
  bool IsEmptyExceptBalance() const {
    return account_transaction_nonce == 0 && !is_contract &&
        contract_key == cabinet::Cabinet::ContractKey::Zero() && !account_has_bls_key_linked;
  }

  bool IsContract() const {
    return is_contract;
  }

  // Returns the contract key for this account, or none if there is no contract key (contract_key is
  // the 'zero key')
  Optional<cabinet::Cabinet::ContractKey> GetContractKey() const {
    if (contract_key.IsZero()) {
      return std::nullopt;
    } else {
      return contract_key;
    }
  }

  FORCE_INLINE const uint256& GetBalance() const {
    return balance;
  }

  bool operator==(const ExecutionAccountState& other) const = default;

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output,
        "ExecutionAccountState(account_id {} account_transaction_nonce {} balance {} contract_key "
        "{} account_has_bls_key_linked {} is_contract {})",
        account_id, account_transaction_nonce, balance, !contract_key.IsZero(),
        account_has_bls_key_linked, is_contract);
  }
};

// This is BLS key state stored for each user account.
struct BLSLinkState {
  using Key = Address;

  bls::pop::ProofOfPossessedPublicKey linked_bls_public_key;
  // The block number of the consensus block containing the BLS link transaction.
  LedgerBlockNumber linked_bls_block_number;

  bool operator==(const BLSLinkState& other) const = default;

  auto CollectProperties() const {
    return smash::Properties(linked_bls_public_key, linked_bls_block_number);
  }
};

// We also store a boolean to determine if a BLS public key has been linked to any account. A BLS
// key is not allowed to be used on multiple accounts. We store the BLAKE3 hash of the public key to
// save space (while still enforcing uniqueness).
struct BLSUsedKeyState {
  using Key = Hash;

  bool in_use = false;

  bool operator==(const BLSUsedKeyState& other) const = default;

  auto CollectProperties() const {
    return smash::Properties(in_use);
  }
};

using ExecutionAccountHandleView = ice::IceHandleView<Address, ExecutionAccountState>;
using ExecutionContractHandle = cabinet::Cabinet::ContractHandle;
using ExecutionStagedContractHandle = cabinet::ContractStagerHandle;

struct SimulatorAccountStateOverrides {
  Optional<uint256> balance;
  Optional<std::uint64_t> nonce;
  Optional<std::vector<std::uint8_t>> code;
  UnorderedMap<uint256, uint256> state;
  bool clear_state = false;
};

// This contains state overrides which can be applied to a simulated world state.
struct SimulatorStateOverrides {
  UnorderedMap<Address, SimulatorAccountStateOverrides> account_state_overrides;
};

// This contains all state accessed via an access log, including the values before the access
// log started. This can be applied to a simulator in order to re-run a transaction for the purposes
// of tracing.
struct WorldStateRecording {
  ice::IceRecording<ExecutionSingletonState::Key, ExecutionSingletonState> singleton_state;
  ice::IceRecording<ExecutionAccountState::Key, ExecutionAccountState> account_state;
  ice::IceRecording<ContractStorage::ContractKey, ContractStorage::ContractValue>
      contract_storage_state;
  ice::IceRecording<BLSLinkState::Key, BLSLinkState> bls_link_state;
  ice::IceRecording<BLSUsedKeyState::Key, BLSUsedKeyState> bls_used_key_state;

  auto CollectProperties() const {
    return smash::Properties(
        smash::Tombstone<ice::IceHashedUnorderedMap<ExecutionSingletonState::Key,
                                                    Optional<ExecutionSingletonState>>>(),
        smash::Tombstone<ice::IceHashedUnorderedMap<ExecutionAccountState::Key,
                                                    Optional<ExecutionAccountState>>>(),
        smash::Tombstone<ice::IceHashedUnorderedMap<ContractStorage::ContractKey,
                                                    Optional<ContractStorage::ContractValue>>>(),
        smash::Tombstone<ice::IceHashedUnorderedMap<BLSLinkState::Key, Optional<BLSLinkState>>>(),
        smash::Tombstone<
            ice::IceHashedUnorderedMap<BLSUsedKeyState::Key, Optional<BLSUsedKeyState>>>(),
        singleton_state, account_state, contract_storage_state, bls_link_state, bls_used_key_state);
  }
};

// This contains all state _modified_ by a block, after that block has been executed. It can be used
// to replay the writes of each block onto a simulated state.
struct WorldStateBlockWrites {
  ice::IceWrites<ExecutionSingletonState::Key, ExecutionSingletonState> singleton_state;
  ice::IceWrites<ExecutionAccountState::Key, ExecutionAccountState> account_state;
  ice::IceWrites<ContractStorage::ContractKey, ContractStorage::ContractValue>
      contract_storage_state;
  ice::IceWrites<BLSLinkState::Key, BLSLinkState> bls_link_state;
  ice::IceWrites<BLSUsedKeyState::Key, BLSUsedKeyState> bls_used_key_state;

  auto CollectProperties() const {
    return smash::Properties(singleton_state, account_state, contract_storage_state, bls_link_state,
                             bls_used_key_state);
  }

  void ReserveFromExpectedNumWrites(const WorldStateBlockWrites& expected) {
    // We reserve space in our writes vectors, at double the number of writes in `expected` (which
    // is writes from the previous block).
    singleton_state.writes.reserve(expected.singleton_state.writes.size() * 2);
    account_state.writes.reserve(expected.account_state.writes.size() * 2);
    contract_storage_state.writes.reserve(expected.contract_storage_state.writes.size() * 2);
    bls_link_state.writes.reserve(expected.bls_link_state.writes.size() * 2);
    bls_used_key_state.writes.reserve(expected.bls_used_key_state.writes.size() * 2);
  }
};

// This is all state kept at execution time.
struct WorldState {
  friend struct WorldStateModifier;

  struct Snapshot {
    Hash ice_group_snapshot = ZeroHash();
    Hash cabinet_snapshot = ZeroHash();
    ExecutionChainState::Snapshot chain_state_snapshot;

    auto CollectProperties() const {
      return smash::Properties(ice_group_snapshot, cabinet_snapshot, smash::Tombstone<Hash>(),
                               chain_state_snapshot);
    }

    bool operator==(const Snapshot&) const = default;

    template <typename Output>
    auto FormatTo(Output output) const {
      return fmt::format_to(
          output, "Snapshot(ice_group_snapshot {} cabinet_snapshot {} chain_state_snapshot {})",
          ice_group_snapshot, cabinet_snapshot, chain_state_snapshot);
    }
  };

  ice::IceDb<ExecutionSingletonState::Key, ExecutionSingletonState> singleton_state;
  ice::IceDb<ExecutionAccountState::Key, ExecutionAccountState> account_state;
  ice::IceDb<ContractStorage::ContractKey, ContractStorage::ContractValue> contract_storage_state;
  cabinet::Cabinet cabinet;
  ExecutionChainState chain_state;

  WorldState(const ChainParameters& chain_parameters);

  NON_COPYABLE_OR_MOVABLE(WorldState)

  void Tick(StorageDatabase& storage_database, const ConsensusBlock& consensus_block);
  Optional<bls::pop::ProofOfPossessedPublicKey>
  GetAccountBLSLink(const ChainParameters& chain_parameters,
                    const LedgerBlockNumber current_block_number, const Address& address) const;
  ice::IceOperationSequenceHash GetIceOperationSequenceHash() const;
  Hash TakeSnapshot(StorageDatabase& storage_database);
  void LoadSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash);
  static bool HasDataForSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash,
                                 StorageKeyType storage_key_type = StorageKeyType::SNAPSHOT_BLOB);
  static bool
  EnsureDataForSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash,
                        StorageKeyType storage_key_type = StorageKeyType::SNAPSHOT_BLOB);
  static bool EnsureDataForSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash,
                                    std::vector<Hash>& accessed_snapshot_blobs,
                                    StorageKeyType storage_key_type = StorageKeyType::SNAPSHOT_BLOB,
                                    bool disable_peer_requesting = false);

private:
  friend struct SharedWorldState;

  void SetVersionedParameters(StorageDatabase& storage_database,
                              const WorldStateVersionedParameters& versioned_parameters);

  ChainParameters chain_parameters;

  // bls_link_state_lock protects the bls_link_state_lock database.
  mutable std::shared_mutex bls_link_state_lock;
  ice::IceDb<BLSLinkState::Key, BLSLinkState> bls_link_state;
  ice::IceDb<BLSUsedKeyState::Key, BLSUsedKeyState> bls_used_key_state;

  // Note that this ice group includes bls state, so be careful to lock when using it.
  ice::IceGroup ice_group;
};

// This can be used to read historical values from a particular snapshot, with potentially a
// sequence of post-states applied (e.g. for each transaction since a snapshot). Note that this is
// very inefficient, and is only used to read historical data via the API.
//
// This can only be used when `enable_historical_state_indices` has been true when playing the
// chain.
struct WorldStateHistoricalReader {
  ice::IceHistoricalReader<ExecutionSingletonState::Key, ExecutionSingletonState> singleton_state;
  ice::IceHistoricalReader<ExecutionAccountState::Key, ExecutionAccountState> account_state;
  ice::IceHistoricalReader<ContractStorage::ContractKey, ContractStorage::ContractValue>
      contract_storage_state;
  ice::IceHistoricalReader<BLSLinkState::Key, BLSLinkState> bls_link_state;
  ice::IceHistoricalReader<BLSUsedKeyState::Key, BLSUsedKeyState> bls_used_key_state;
  // This must be filled in by the user of the historical reader appropriately if it is being
  // accessed.
  ExecutionChainState chain_state;
  cabinet::CabinetThreadSafeReader cabinet_reader;

  WorldStateHistoricalReader(const ChainParameters& chain_parameters,
                             StorageDatabase& storage_database,
                             const std::string& cabinet_file_path);

  Result<void> ResetToSnapshot(LedgerBlockNumber ledger_block_number, const Hash& snapshot);
  void ReplayBlock(LedgerBlockNumber ledger_block_number,
                   const WorldStateBlockWrites& block_writes);
  void UnwindToBlock(LedgerBlockNumber ledger_block_number);
  // This will only return a block number if a snapshot has been loaded via `ResetToSnapshot`.
  Optional<LedgerBlockNumber> GetCurrentlyLoadedBlockNumber() const;
  cabinet::Cabinet::ContractHandle LoadContract(cabinet::Cabinet::ContractKey contract_key);

private:
  struct ReplayCheckpoint {
    CheckpointedMapCheckpoint singleton_state;
    CheckpointedMapCheckpoint account_state;
    CheckpointedMapCheckpoint contract_storage_state;
    CheckpointedMapCheckpoint bls_link_state;
    CheckpointedMapCheckpoint bls_used_key_state;
  };

  StorageDatabase& storage_database;
  Optional<LedgerBlockNumber> current_snapshot_block_number;
  Optional<WorldState::Snapshot> current_snapshot;
  // These are checkpoints _before_ each block write was applied.
  std::vector<ReplayCheckpoint> replayed_checkpoints;
};

struct WorldStateModifier {
  struct Checkpoint {
    ice::IceModifierCheckpoint singleton_state;
    ice::IceModifierCheckpoint account_state;
    ice::IceModifierCheckpoint contract_storage_state;
    ice::IceModifierCheckpoint bls_link_state;
    ice::IceModifierCheckpoint bls_used_key_state;
    cabinet::ContractStager::Checkpoint contract_stager_state;
  };

  ice::IceModifier<ExecutionSingletonState::Key, ExecutionSingletonState> singleton_state;
  ice::IceModifier<ExecutionAccountState::Key, ExecutionAccountState> account_state;
  ice::IceModifier<ContractStorage::ContractKey, ContractStorage::ContractValue>
      contract_storage_state;
  cabinet::ContractStager contract_stager;

  WorldStateModifier(WorldState& world_state);
  WorldStateModifier(WorldStateHistoricalReader& historical_reader);

  bool IsSimulating() const {
    return is_simulating;
  }

  ExecutionChainState& GetChainState() const {
    return *simulated_chain_state;
  }

  Checkpoint CreateCheckpoint();
  void RevertToCheckpoint(const Checkpoint& checkpoint);
  void Reset(bool in_is_simulating);
  void CreateRecording(WorldStateRecording& recording) const;
  void InstallRecording(const WorldStateRecording& recording);
  void AddToBlockWrites(WorldStateBlockWrites& block_writes) const;
  // The given chain state must outlive the simulation.
  void SimulateChainState(ExecutionChainState& chain_state);
  bool AnyReadFailedHistoricalReader() const;
  void GetContractWithoutModifyingCache(const Address& address,
                                        const ExecutionAccountState& account,
                                        std::vector<std::uint8_t>& output) const;
  ExecutionStagedContractHandle GetContractHandle(const Address& address,
                                                  ExecutionAccountHandleView& account);
  ExecutionContractHandle
  GetContractHandle(const cabinet::Cabinet::ContractKey& contract_key) const;
  ExecutionStagedContractHandle GetContractHandle(ExecutionAccountHandleView& account);
  void CommitContracts();
  void UpdateCabinetCache();
  Result<void> LinkAccountBLSKey(LedgerBlockNumber block_number, const Address& address,
                                 const bls::pop::ProofOfPossessedPublicKey& verified_proof);
  void ApplyStateOverrides(const SimulatorStateOverrides& simulator_overrides);

  template <typename ResourceManager = ice::NoOpResourceManager>
  Result<ExecutionAccountHandleView>
  CreateAccount(const Address& address,
                ResourceManager& resource_manager = ice::kDefaultNoOpResourceManager) {
    // Lookup the current versioned parameters.
    const VersionedProtocolParameters& versioned_parameters =
        GetChainState().CurrentVersionedParameters();

    Optional<ExecutionAccountHandleView> created_handle;
    if (versioned_parameters.charge_for_account_creation) {
      // Try and consume the gas for a new account.
      TRY(resource_manager.ConsumeAccountCreation(1));

      // Create the account using the passed in resource manager.
      created_handle = TRY(account_state.CreateValue(address, resource_manager));
    } else {
      // Create the account using no resource manager.
      created_handle = EXPECT(account_state.CreateValue(address));
    }

    // The create succeeded, assign it an account ID.
    Optional<ExecutionSingletonState&> singleton = EXPECT(singleton_state.GetReference({}));
    (*created_handle)->account_id = singleton->GetNewAccountId();

    return *created_handle;
  }

  template <typename ResourceManager = ice::NoOpResourceManager>
  Result<ExecutionAccountHandleView> GetOrCreateAccountHandleView(
      const Address& address,
      ResourceManager& resource_manager = ice::kDefaultNoOpResourceManager) {
    Optional<ExecutionAccountHandleView> account_handle =
        TRY(account_state.GetHandleView(address, resource_manager));

    if (!account_handle) {
      // This account does not exist. Create it.
      return CreateAccount(address, resource_manager);
    }

    // Otherwise return the account handle.
    return *account_handle;
  }

private:
  // The modifier can be configured with a real cabinet database.
  Optional<cabinet::Cabinet&> cabinet;
  // Or it can alternatively be configured with a historical world state, which can be used to load
  // the contract from a previous cabinet snapshot.
  Optional<WorldStateHistoricalReader&> historical_reader;
  // In the case of the historical reader, we do not use a `bls_link_state_lock`, but we need a lock
  // to assign into that reference.
  std::shared_mutex historical_reader_mode_bls_link_state_lock;
  std::shared_mutex& bls_link_state_lock;
  ice::IceModifier<BLSLinkState::Key, BLSLinkState> bls_link_state;
  ice::IceModifier<BLSUsedKeyState::Key, BLSUsedKeyState> bls_used_key_state;
  bool is_simulating = false;
  ExecutionChainState& database_chain_state;
  ExecutionChainState* simulated_chain_state = &database_chain_state;
};

// A thin wrapper around WorldState that only exposes the fully thread-safe methods.
struct SharedWorldState {
  SharedWorldState(WorldState& world_state);

  // This method allows direct read-access to the BLS linking database, which is separately
  // protected with `bls_link_state_lock` in the world state itself. This special case exists
  // because the BLS state is read frequently in the validation stages, and written rarely in
  // execution.
  Optional<bls::pop::ProofOfPossessedPublicKey>
  GetAccountBLSLink(const ChainParameters& chain_parameters, LedgerBlockNumber current_block_number,
                    const Address& address) const;
  // This method allows direct access to the chain state to add finished ledger block hashes. This
  // is because the `BlockHashStore` is thread safe and requires the history stage to write these in
  // (as the execution thread could be blocked waiting for them).
  void SetFinishedLedgerBlockHash(LedgerBlockNumber ledger_block_number, Hash ledger_block_hash);
  // The `WorldStateHistoricalReader` can be used to read state from historical snapshots.
  // When we create a historical reader from a `SharedWorldState` we use the live ice
  // databases to speed up the historical reads, but this `WorldStateHistoricalReader` can
  // be used from different threads to the ice databases.
  std::unique_ptr<WorldStateHistoricalReader>
  CreateHistoricalReader(StorageDatabase& storage_database) const;
  // This can be used to read contracts from cabinet from any thread.
  std::unique_ptr<cabinet::CabinetThreadSafeReader> CreateCabinetThreadSafeReader() const;

private:
  WorldState& world_state;
};

}  // namespace somnia