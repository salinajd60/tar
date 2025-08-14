#include "somnia/state/execution_state.h"

#include "balance_manager.h"
#include "somnia/ice/ice_implementation.h"
#include "somnia/state/contract_storage.impl.h"
#include "somnia/state/execution_resource_manager.h"

namespace somnia {

IMPLEMENT_ICE_DB(ExecutionSingletonState::Key, ExecutionSingletonState)
IMPLEMENT_ICE_DB(ExecutionAccountState::Key, ExecutionAccountState)
IMPLEMENT_ICE_DB(ContractStorage::ContractKey, ContractStorage::ContractValue)
IMPLEMENT_ICE_DB(BLSLinkState::Key, BLSLinkState)
IMPLEMENT_ICE_DB(BLSUsedKeyState::Key, BLSUsedKeyState)

IMPLEMENT_ICE_DB_STATE_FUNCTIONS(ExecutionSingletonState::Key, ExecutionSingletonState,
                                 ExecutionResourceManager)
IMPLEMENT_ICE_DB_STATE_FUNCTIONS(ExecutionAccountState::Key, ExecutionAccountState,
                                 ExecutionResourceManager)
IMPLEMENT_ICE_DB_STATE_FUNCTIONS(ContractStorage::ContractKey, ContractStorage::ContractValue,
                                 ExecutionResourceManager)

WorldStateHistoricalReader::WorldStateHistoricalReader(const ChainParameters& chain_parameters,
                                                       StorageDatabase& storage_database,
                                                       const std::string& cabinet_file_path)
: singleton_state{storage_database}
, account_state{storage_database}
, contract_storage_state{storage_database}
, bls_link_state{storage_database}
, bls_used_key_state{storage_database}
, chain_state{chain_parameters}
, cabinet_reader{cabinet_file_path}
, storage_database{storage_database} {}

Result<void> WorldStateHistoricalReader::ResetToSnapshot(LedgerBlockNumber ledger_block_number,
                                                         const Hash& snapshot_hash) {
  // Load the snapshot.
  current_snapshot_block_number = ledger_block_number;
  current_snapshot = TRY(storage_database.TryGetSmashData<WorldState::Snapshot>(
      StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_hash)));
  replayed_checkpoints.clear();

  // Load the ice group snapshot from that.
  ice::IceGroup::Snapshot ice_snapshot =
      TRY(storage_database.TryGetSmashData<ice::IceGroup::Snapshot>(StorageKey::KeyFromHash(
          StorageKeyType::SNAPSHOT_BLOB, current_snapshot->ice_group_snapshot)));

  // And then reset to each snapshot.
  RELEASE_ASSERT(ice_snapshot.database_snapshots.size() == 5);
  TRY(singleton_state.ResetToSnapshot(ice_snapshot.database_snapshots[0]));
  TRY(account_state.ResetToSnapshot(ice_snapshot.database_snapshots[1]));
  TRY(contract_storage_state.ResetToSnapshot(ice_snapshot.database_snapshots[2]));
  TRY(bls_link_state.ResetToSnapshot(ice_snapshot.database_snapshots[3]));
  TRY(bls_used_key_state.ResetToSnapshot(ice_snapshot.database_snapshots[4]));
  return ResultOk();
}

void WorldStateHistoricalReader::ReplayBlock(LedgerBlockNumber ledger_block_number,
                                             const WorldStateBlockWrites& block_writes) {
  // This must be the next block number we expect.
  RELEASE_ASSERT(current_snapshot_block_number);
  RELEASE_ASSERT(ledger_block_number == GetCurrentlyLoadedBlockNumber().value_checked() + 1);

  // Create a replay checkpoint _before_ we apply the writes.
  ReplayCheckpoint& checkpoint = replayed_checkpoints.emplace_back();
  checkpoint.singleton_state = singleton_state.CreateReplayCheckpoint();
  checkpoint.account_state = account_state.CreateReplayCheckpoint();
  checkpoint.contract_storage_state = contract_storage_state.CreateReplayCheckpoint();
  checkpoint.bls_link_state = bls_link_state.CreateReplayCheckpoint();
  checkpoint.bls_used_key_state = bls_used_key_state.CreateReplayCheckpoint();

  // Then apply the writes.
  singleton_state.ReplayWrites(block_writes.singleton_state);
  account_state.ReplayWrites(block_writes.account_state);
  contract_storage_state.ReplayWrites(block_writes.contract_storage_state);
  bls_link_state.ReplayWrites(block_writes.bls_link_state);
  bls_used_key_state.ReplayWrites(block_writes.bls_used_key_state);
}

void WorldStateHistoricalReader::UnwindToBlock(LedgerBlockNumber ledger_block_number) {
  RELEASE_ASSERT(current_snapshot_block_number);
  if (*GetCurrentlyLoadedBlockNumber() == ledger_block_number) {
    // We are already at this block number. Nothing to rewind.
    return;
  }

  // Find the replay checkpoint to revert to.
  RELEASE_ASSERT(ledger_block_number >= *current_snapshot_block_number);
  RELEASE_ASSERT(ledger_block_number < GetCurrentlyLoadedBlockNumber().value_checked());
  std::size_t replay_checkpoint_index = ledger_block_number - *current_snapshot_block_number;
  RELEASE_ASSERT(replay_checkpoint_index < replayed_checkpoints.size());
  const ReplayCheckpoint& replay_checkpoint = replayed_checkpoints[replay_checkpoint_index];

  // Revert to this checkpoint.
  singleton_state.UnwindToReplayCheckpoint(replay_checkpoint.singleton_state);
  account_state.UnwindToReplayCheckpoint(replay_checkpoint.account_state);
  contract_storage_state.UnwindToReplayCheckpoint(replay_checkpoint.contract_storage_state);
  bls_link_state.UnwindToReplayCheckpoint(replay_checkpoint.bls_link_state);
  bls_used_key_state.UnwindToReplayCheckpoint(replay_checkpoint.bls_used_key_state);

  // Then reset the replay checkpoints.
  replayed_checkpoints.resize(replay_checkpoint_index);
}

Optional<LedgerBlockNumber> WorldStateHistoricalReader::GetCurrentlyLoadedBlockNumber() const {
  if (current_snapshot_block_number) {
    return *current_snapshot_block_number + replayed_checkpoints.size();
  } else {
    return std::nullopt;
  }
}

cabinet::Cabinet::ContractHandle
WorldStateHistoricalReader::LoadContract(cabinet::Cabinet::ContractKey contract_key) {
  // Load the contract using the thread safe reader.
  return cabinet_reader.GetContractHandle(contract_key);
}

WorldState::WorldState(const ChainParameters& chain_parameters)
: singleton_state{chain_parameters.GetWorldStateParameters().GetSingletonStateParameters()}
, account_state{chain_parameters.GetWorldStateParameters().GetAccountStateParameters()}
, contract_storage_state{chain_parameters.GetWorldStateParameters().GetContractStorageParameters()}
, cabinet{chain_parameters.GetWorldStateParameters().local.cabinet_parameters,
          chain_parameters.local_parameters.storage_database_directory}
, chain_state{chain_parameters}
, chain_parameters{chain_parameters}
, bls_link_state(chain_parameters.GetWorldStateParameters().GetBlsLinkStateParameters())
, bls_used_key_state{chain_parameters.GetWorldStateParameters().GetBlsUsedKeyStateParameters()} {
  ice_group.RegisterIceDb(singleton_state);
  ice_group.RegisterIceDb(account_state);
  ice_group.RegisterIceDb(contract_storage_state);
  ice_group.RegisterIceDb(bls_link_state);
  ice_group.RegisterIceDb(bls_used_key_state);
}

void WorldState::Tick(StorageDatabase& storage_database, const ConsensusBlock& consensus_block) {
  // Load the versioned parameters for this block.
  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
          consensus_block.block_number);

  // Tick the Ice group every N blocks in the epoch, as it requires a write lock on the BLS
  // databases.
  std::uint64_t block_index_in_epoch =
      chain_parameters.protocol_parameters.GetBlockIndexInEpoch(consensus_block.block_number);
  if (block_index_in_epoch % chain_parameters.protocol_parameters.world_state_tick_interval == 0) {
    std::unique_lock write_lock{bls_link_state_lock};
    ice_group.Tick(storage_database, consensus_block.timestamp,
                   consensus_block.consensus_block_hash);

    // Set the versioned parameters inside of this lock, as it modifies all databases including
    // the BLS databases.
    SetVersionedParameters(storage_database, versioned_parameters.world_state_versioned_parameters);
  }

  // Ensure we have the correct Ice cache sizes. These result in no-ops if there is no change.
  account_state.ChangeCacheSize(storage_database, versioned_parameters.account_state_cache_size);
  contract_storage_state.ChangeCacheSize(storage_database,
                                         versioned_parameters.contract_storage_cache_size);
}

Optional<bls::pop::ProofOfPossessedPublicKey>
WorldState::GetAccountBLSLink(const ChainParameters& chain_parameters,
                              const LedgerBlockNumber current_block_number,
                              const Address& address) const {
  std::shared_lock read_lock{bls_link_state_lock};
  // We're not using a resource manager so shouldn't get an error here.
  Optional<BLSLinkState> account = bls_link_state.GetWithoutModifyingDatabase(address);
  if (!account) {
    return std::nullopt;
  }
  if (UNLIKELY(!chain_parameters.protocol_parameters.IsBLSLinkUsable(
          current_block_number, account->linked_bls_block_number))) {
    return std::nullopt;
  }
  return account->linked_bls_public_key;
}

ice::IceOperationSequenceHash WorldState::GetIceOperationSequenceHash() const {
  return ice_group.GetOperationSequenceHash();
}

Hash WorldState::TakeSnapshot(StorageDatabase& storage_database) {
  // Take a snapshot of the ice group and cabinet.
  Snapshot snapshot;
  {
    // We need to lock since the ice group includes the bls state.
    std::unique_lock write_lock{bls_link_state_lock};
    snapshot.ice_group_snapshot = ice_group.TakeBlockingSnapshot(storage_database);
  }
  snapshot.cabinet_snapshot = cabinet.TakeSnapshot(storage_database);
  snapshot.chain_state_snapshot = chain_state.TakeSnapshot();

  // Load the versioned parameters for the current block number.
  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
          chain_state.BlockNumber());

  // Serialise the snapshot, using the correct snapshot versions for this block number.
  ByteSpanConst serialised_snapshot = smash::SerialiseToBufferWithPrefixVersions(
      snapshot, std::make_tuple(versioned_parameters.execution_chain_state_snapshot_version));

  // Hash the snapshot.
  Hash snapshot_hash = BLAKE3::HashData(serialised_snapshot);

  // And add to the storage database.
  storage_database.SetData(StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_hash),
                           serialised_snapshot);
  return snapshot_hash;
}

void WorldState::LoadSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash) {
  std::string snapshot_data;
  storage_database.GetDataChecked(
      StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_hash), snapshot_data);

  Snapshot snapshot;
  if (!smash::DeserialiseFromBuffer(snapshot_data, snapshot)) {
    RELEASE_ASSERT(false && "snapshot should be valid");
  }

  // First load the chain state, so that we know which block number this snapshot was taken on.
  chain_state.LoadSnapshot(snapshot.chain_state_snapshot);

  // This then lets us know the sizes of the Ice databases. This must be set before loading their
  // snapshots as this is a modifying operation.
  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
          chain_state.BlockNumber());

  // Change the cache sizes in parallel as this takes time to allocate the large hash maps.
  ParallelForEachOnNewThreads(2, [&](std::size_t worker_index) {
    if (worker_index == 0) {
      account_state.ChangeCacheSize(storage_database,
                                    versioned_parameters.account_state_cache_size);
    } else {
      contract_storage_state.ChangeCacheSize(storage_database,
                                             versioned_parameters.contract_storage_cache_size);
    }
  });

  // Set the versioned ice parameters on all databases.
  SetVersionedParameters(storage_database, versioned_parameters.world_state_versioned_parameters);

  // Then load the Ice database snapshots, and cabinet in parallel.
  ParallelForEachOnNewThreads(2, [&](std::size_t worker_index) {
    if (worker_index == 0) {
      // We need to lock since the ice group includes the bls state.
      std::unique_lock write_lock{bls_link_state_lock};
      ice_group.LoadSnapshot(storage_database, snapshot.ice_group_snapshot);
    } else {
      cabinet.LoadSnapshot(storage_database, snapshot.cabinet_snapshot);
    }
  });
}

bool WorldState::HasDataForSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash,
                                    StorageKeyType storage_key_type) {
  std::vector<Hash> accessed_snapshot_blobs;
  return EnsureDataForSnapshot(storage_database, snapshot_hash, accessed_snapshot_blobs,
                               storage_key_type, true);
}

bool WorldState::EnsureDataForSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash,
                                       StorageKeyType storage_key_type) {
  std::vector<Hash> accessed_snapshot_blobs;
  return EnsureDataForSnapshot(storage_database, snapshot_hash, accessed_snapshot_blobs,
                               storage_key_type);
}

bool WorldState::EnsureDataForSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash,
                                       std::vector<Hash>& accessed_snapshot_blobs,
                                       StorageKeyType storage_key_type,
                                       bool disable_peer_requesting) {
  accessed_snapshot_blobs.clear();

  // Load the `Snapshot` object.
  StorageValue snapshot_data;
  accessed_snapshot_blobs.emplace_back(snapshot_hash);
  if (!storage_database.GetOrRequestProtocolData(
          StorageKey::KeyFromHash(storage_key_type, snapshot_hash), snapshot_data,
          disable_peer_requesting)) {
    return false;
  }
  Snapshot snapshot =
      smash::DeserialiseFromBufferChecked<Snapshot>(StringViewToByteSpan(snapshot_data));

  // Then load the inner snapshots.
  bool have_ice_group_snapshot = ice::IceGroup::EnsureDataForSnapshot(
      storage_database, snapshot.ice_group_snapshot, accessed_snapshot_blobs, storage_key_type,
      disable_peer_requesting);
  bool have_cabinet_snapshot = cabinet::Cabinet::EnsureDataForSnapshot(
      storage_database, snapshot.cabinet_snapshot, accessed_snapshot_blobs, storage_key_type,
      disable_peer_requesting);

  return have_ice_group_snapshot && have_cabinet_snapshot;
}

void WorldState::SetVersionedParameters(StorageDatabase& storage_database,
                                        const WorldStateVersionedParameters& versioned_parameters) {
  singleton_state.SetVersionedParameters(storage_database,
                                         versioned_parameters.singleton_state_parameters);
  account_state.SetVersionedParameters(storage_database,
                                       versioned_parameters.account_state_parameters);
  contract_storage_state.SetVersionedParameters(storage_database,
                                                versioned_parameters.contract_storage_parameters);
  bls_link_state.SetVersionedParameters(storage_database,
                                        versioned_parameters.bls_link_state_parameters);
  bls_used_key_state.SetVersionedParameters(storage_database,
                                            versioned_parameters.bls_used_key_state_parameters);
}

WorldStateModifier::WorldStateModifier(WorldState& world_state)
: singleton_state{world_state.singleton_state}
, account_state{world_state.account_state}
, contract_storage_state{world_state.contract_storage_state}
, cabinet{world_state.cabinet}
, bls_link_state_lock{world_state.bls_link_state_lock}
, bls_link_state{world_state.bls_link_state}
, bls_used_key_state{world_state.bls_used_key_state}
, database_chain_state{world_state.chain_state} {
  Reset(false);
}

WorldStateModifier::WorldStateModifier(WorldStateHistoricalReader& historical_reader)
: singleton_state{historical_reader.singleton_state}
, account_state{historical_reader.account_state}
, contract_storage_state{historical_reader.contract_storage_state}
, historical_reader{historical_reader}
, bls_link_state_lock{historical_reader_mode_bls_link_state_lock}
, bls_link_state{historical_reader.bls_link_state}
, bls_used_key_state{historical_reader.bls_used_key_state}
, database_chain_state{historical_reader.chain_state} {
  Reset(true);
}

WorldStateModifier::Checkpoint WorldStateModifier::CreateCheckpoint() {
  Checkpoint checkpoint;
  checkpoint.singleton_state = singleton_state.CreateCheckpoint();
  checkpoint.account_state = account_state.CreateCheckpoint();
  checkpoint.contract_storage_state = contract_storage_state.CreateCheckpoint();
  checkpoint.contract_stager_state = contract_stager.CreateCheckpoint();
  checkpoint.bls_link_state = bls_link_state.CreateCheckpoint();
  checkpoint.bls_used_key_state = bls_used_key_state.CreateCheckpoint();
  return checkpoint;
}

void WorldStateModifier::RevertToCheckpoint(const Checkpoint& checkpoint) {
  singleton_state.RevertToCheckpoint(checkpoint.singleton_state);
  account_state.RevertToCheckpoint(checkpoint.account_state);
  contract_storage_state.RevertToCheckpoint(checkpoint.contract_storage_state);
  contract_stager.RevertToCheckpoint(checkpoint.contract_stager_state);
  bls_link_state.RevertToCheckpoint(checkpoint.bls_link_state);
  bls_used_key_state.RevertToCheckpoint(checkpoint.bls_used_key_state);
}

void WorldStateModifier::Reset(bool in_is_simulating) {
  is_simulating = in_is_simulating;
  singleton_state.Reset(is_simulating);
  account_state.Reset(is_simulating);
  contract_storage_state.Reset(is_simulating);
  contract_stager.Reset();
  bls_link_state.Reset(is_simulating);
  bls_used_key_state.Reset(is_simulating);
  contract_stager.Reset();
  simulated_chain_state = &database_chain_state;
  if (!is_simulating) {
    // We cannot be using the historical reader if we are not simulated.
    RELEASE_ASSERT(!historical_reader);
  }
}

void WorldStateModifier::CreateRecording(WorldStateRecording& recording) const {
  singleton_state.CreateRecording(recording.singleton_state);
  account_state.CreateRecording(recording.account_state);
  contract_storage_state.CreateRecording(recording.contract_storage_state);
  bls_link_state.CreateRecording(recording.bls_link_state);
  bls_used_key_state.CreateRecording(recording.bls_used_key_state);
}

void WorldStateModifier::InstallRecording(const WorldStateRecording& recording) {
  singleton_state.InstallRecording(recording.singleton_state);
  account_state.InstallRecording(recording.account_state);
  contract_storage_state.InstallRecording(recording.contract_storage_state);
  bls_link_state.InstallRecording(recording.bls_link_state);
  bls_used_key_state.InstallRecording(recording.bls_used_key_state);
}

void WorldStateModifier::AddToBlockWrites(WorldStateBlockWrites& block_writes) const {
  singleton_state.AddToWrites(block_writes.singleton_state);
  account_state.AddToWrites(block_writes.account_state);
  contract_storage_state.AddToWrites(block_writes.contract_storage_state);
  bls_link_state.AddToWrites(block_writes.bls_link_state);
  bls_used_key_state.AddToWrites(block_writes.bls_used_key_state);
}

void WorldStateModifier::SimulateChainState(ExecutionChainState& chain_state) {
  RELEASE_ASSERT(IsSimulating());
  simulated_chain_state = &chain_state;
}

bool WorldStateModifier::AnyReadFailedHistoricalReader() const {
  return singleton_state.AnyReadFailedHistoricalReader() ||
      account_state.AnyReadFailedHistoricalReader() ||
      contract_storage_state.AnyReadFailedHistoricalReader() ||
      bls_link_state.AnyReadFailedHistoricalReader() ||
      bls_used_key_state.AnyReadFailedHistoricalReader();
}

void WorldStateModifier::GetContractWithoutModifyingCache(const Address& address,
                                                          const ExecutionAccountState& account,
                                                          std::vector<std::uint8_t>& output) const {
  RELEASE_ASSERT(account.IsContract());
  Optional<cabinet::Cabinet::ContractKey> contract_key = account.GetContractKey();
  if (contract_key.has_value()) {
    // The contract requested is a committed contract, so we can get the code from Cabinet or the
    // historical reader.
    if (cabinet) {
      cabinet->GetContractWithoutModifyingCache(*contract_key, output);
    } else {
      auto contract_handle = historical_reader->LoadContract(*contract_key);
      output.assign(contract_handle->begin(), contract_handle->end());
    }
  } else {
    // The contract requested has not yet been committed, so it must be in staging.
    auto contract_code = contract_stager.GetStaged(address);
    RELEASE_ASSERT(contract_code.has_value() && "Contract should be staged.");
    output = {contract_code->begin(), contract_code->end()};
  }
}

ExecutionStagedContractHandle
WorldStateModifier::GetContractHandle(const Address& address, ExecutionAccountHandleView& account) {
  RELEASE_ASSERT(account->IsContract());
  Optional<cabinet::Cabinet::ContractKey> contract_key = account->GetContractKey();
  if (contract_key.has_value()) {
    // The contract requested is a committed contract, so we can get the code from the contract
    // key.
    return ExecutionStagedContractHandle{GetContractHandle(*contract_key)};
  } else {
    // The contract requested has not yet been committed, so it must be in staging.
    auto contract_code = contract_stager.GetStaged(address);
    RELEASE_ASSERT(contract_code.has_value() && "Contract should be staged.");
    return ExecutionStagedContractHandle(*contract_code);
  }
}

ExecutionContractHandle
WorldStateModifier::GetContractHandle(const cabinet::Cabinet::ContractKey& contract_key) const {
  if (cabinet) {
    return cabinet->GetContractHandle(contract_key);
  } else {
    return historical_reader->LoadContract(contract_key);
  }
}

ExecutionStagedContractHandle
WorldStateModifier::GetContractHandle(ExecutionAccountHandleView& account) {
  return GetContractHandle(account.GetKey(), account);
}

void WorldStateModifier::CommitContracts() {
  // Only commit contract when we're not simulating
  if (UNLIKELY(IsSimulating())) {
    return;
  }
  RELEASE_ASSERT(cabinet);

  // See if there are any staged contracts to commit.
  if (LIKELY(contract_stager.NumStagedContracts() == 0)) {
    return;
  }

  // Otherwise commit each contract.
  static thread_local std::vector<std::pair<Address, ByteSpanConst>> new_contracts;
  contract_stager.ToVector(new_contracts);
  for (const auto& [account_address, contract_data] : new_contracts) {
    auto account = GetOrCreateAccountHandleView(account_address, ice::kDefaultNoOpResourceManager);
    RELEASE_ASSERT(account);
    (*account)->contract_key = cabinet->AddContract(contract_data);
  }
  GetChainState().GetCurrentEpochStatistics().num_contracts_added += new_contracts.size();
}

void WorldStateModifier::UpdateCabinetCache() {
  if (cabinet) {
    cabinet->UpdateCache();
  }
}

Result<void>
WorldStateModifier::LinkAccountBLSKey(LedgerBlockNumber block_number, const Address& address,
                                      const bls::pop::ProofOfPossessedPublicKey& verified_proof) {
  // First look up the account being linked, before acquiring the BLS lock.
  Optional<ExecutionAccountState&> account = EXPECT(account_state.GetReference(address));
  if (!account) {
    // This account does not exist, so we cannot link the BLS key.
    return ResultError{};
  }

  if (account->account_has_bls_key_linked) {
    // This account already has a linked BLS key, so it cannot link another one.
    return ResultError{};
  }

  if (account->IsContract()) {
    // Contracts cannot link their account (as account linking is only used to submit signed
    // transactions from external accounts).
    return ResultError{};
  }

  // Check to see if this BLS public key has been linked to an existing account.
  Hash bls_public_key_hash = smash::HashValue(verified_proof.GetPublicKey());
  if (auto used_bls_key = *bls_used_key_state.GetReference(bls_public_key_hash)) {
    return ResultError{};
  }

  // This is a unique BLS key being linked to an existing account which has not been linked yet.
  // This is now guaranteed to succeed.
  //
  // Mark the account as now being linked.
  account->account_has_bls_key_linked = true;

  // And save this BLS key so that we will not use it again for a different account.
  (*bls_used_key_state.CreateValue(bls_public_key_hash))->in_use = true;

  // Then acquire the `bls_link_state` lock, and add the BLS link to the `bls_link_state`
  // database. The `bls_link_state` must not already have an entry for this address as
  // `account_has_bls_key_linked` was false.
  std::unique_lock writer_lock{bls_link_state_lock};
  auto bls_account = EXPECT(bls_link_state.CreateValue(address));
  bls_account->linked_bls_public_key = verified_proof;
  bls_account->linked_bls_block_number = block_number;
  return ResultOk{};
}

void WorldStateModifier::ApplyStateOverrides(const SimulatorStateOverrides& simulator_overrides) {
  // Should only be called on state that is simulating.
  RELEASE_ASSERT(IsSimulating());

  // Fetch the singleton state once.
  SingletonKey singleton_key;
  auto singleton_state_view = **singleton_state.GetHandleView(singleton_key);

  // Apply any account state overrides
  for (const auto& [account_address, overrides] : simulator_overrides.account_state_overrides) {
    // Expect is safe as we use the noop resource manager.
    auto account =
        EXPECT(GetOrCreateAccountHandleView(account_address, ice::kDefaultNoOpResourceManager));

    if (overrides.balance.has_value()) {
      // We use the genesis balance setter, as during simulation we are ok to "invent" money.
      GenesisBalanceManager::SetGenesisBalance(*account, *overrides.balance);
    }
    if (overrides.code.has_value()) {
      contract_stager.Stage(account_address, *overrides.code);
      account->SetAsContractAccount();
    }
    if (overrides.nonce.has_value()) {
      account->account_transaction_nonce = *overrides.nonce;
    }
    if (overrides.clear_state) {
      // We allocate a new account ID, which has the effect of clearing the state out.
      account->account_id = singleton_state_view->GetNewAccountId();
    }

    // Apply each storage slot override.
    for (const auto [key, value] : overrides.state) {
      EXPECT(ContractStorage::WriteIntegerKey(GetChainState().CurrentVersionedParameters(), key,
                                              account->account_id, *this, value));
    }
  }
}

SharedWorldState::SharedWorldState(WorldState& world_state) : world_state{world_state} {}

Optional<bls::pop::ProofOfPossessedPublicKey>
SharedWorldState::GetAccountBLSLink(const ChainParameters& chain_parameters,
                                    LedgerBlockNumber current_block_number,
                                    const Address& address) const {
  return world_state.GetAccountBLSLink(chain_parameters, current_block_number, address);
}

void SharedWorldState::SetFinishedLedgerBlockHash(LedgerBlockNumber ledger_block_number,
                                                  Hash ledger_block_hash) {
  return world_state.chain_state.SetLedgerBlockHash(ledger_block_number, ledger_block_hash);
}

std::unique_ptr<WorldStateHistoricalReader>
SharedWorldState::CreateHistoricalReader(StorageDatabase& storage_database) const {
  // Create the historical reader.
  auto historical_reader = std::make_unique<WorldStateHistoricalReader>(
      world_state.chain_parameters, storage_database, world_state.cabinet.GetCabinetFilePath());

  // And use the live ice databases to optimise the historical reads. This is fully thread safe
  // with the threads running these ice databases, which is why we can create a historical reader
  // from a `SharedWorldState`.
  historical_reader->singleton_state.OptimiseUsingLiveDatabase(world_state.singleton_state);
  historical_reader->account_state.OptimiseUsingLiveDatabase(world_state.account_state);
  historical_reader->contract_storage_state.OptimiseUsingLiveDatabase(
      world_state.contract_storage_state);
  historical_reader->bls_link_state.OptimiseUsingLiveDatabase(world_state.bls_link_state);
  historical_reader->bls_used_key_state.OptimiseUsingLiveDatabase(world_state.bls_used_key_state);

  return historical_reader;
}

std::unique_ptr<cabinet::CabinetThreadSafeReader>
SharedWorldState::CreateCabinetThreadSafeReader() const {
  return std::make_unique<cabinet::CabinetThreadSafeReader>(
      world_state.cabinet.GetCabinetFilePath());
}

}  // namespace somnia