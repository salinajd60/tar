#pragma once

#include "../lib/checkpointed_map.h"
#include "somnia/cabinet/cabinet.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/optional.h"

namespace somnia::cabinet {

// `ContractStager` is a simple in-memory key-value store, mapping account addresses to byte arrays
// containing the associated EVM bytecode. Additionally this supports cheap checkpointing. This data
// structure is optimised for a relatively small number of items, and is in most cases empty.
//
// This is designed to be used in conjunction with Cabinet. Since Cabinet is append-only, this is
// used a staging area where data can still be removed before committing it to the Cabinet DB. This
// ability to remove data is necessary EVM contracts can revert state, which includes created
// contracts.
//
// Internally this uses a `CheckpointedMap` to map addresses to indices into a list of contract
// data vectors.
struct ContractStager {
private:
  using ContractIndex = std::size_t;

public:
  struct Checkpoint {
    friend struct ContractStager;

  private:
    CheckpointedMapCheckpoint map_checkpoint;
    std::size_t num_staged_contracts;
  };

  // Stage a contract.
  void Stage(const Address& account_address, ByteSpanConst contract_data);
  // Get the bytes of a staged contract if it exists in staging, `std:nullopt` otherwise. The
  // ByteSpanConst is guaranteed to live until the contract stager is reset or reverted to a
  // checkpoint before this contract was staged.
  Optional<ByteSpanConst> GetStaged(const Address& account_address) const;
  // Unstage a contract.
  void Unstage(const Address& account_address);
  // Clear the staging area.
  void Reset();
  // Create a checkpoint that can later be reverted to using `RevertToCheckpoint`.
  //
  // Note that these `Checkpoint`s are only valid between calls to `Reset`.
  Checkpoint CreateCheckpoint() const;
  // Revert to a checkpoint previously created by `CreateCheckpoint`.
  void RevertToCheckpoint(const Checkpoint& checkpoint);
  // Write a list of current (address, byte span) pairs in staging.
  void ToVector(std::vector<std::pair<Address, ByteSpanConst>>& output);

  std::size_t NumStagedContracts() const {
    return contract_map.NumValues();
  }

private:
  // List of pairs of hash -> contract index into staged_contract_storage.
  CheckpointedMap<Address, ContractIndex> contract_map;
  std::vector<std::vector<std::uint8_t>> staged_contract_storage;
};

// This is a handle to contract data that is either staged or in Cabinet.
//
// Similar to `Cabinet::ContractHandle`, the `ByteSpanConst` returned by derefencing this handle
// should be considered temporary. Long-lived access is achieved by keeping this handle and
// dereferencing it whenever the bytes are needed.
struct ContractStagerHandle {
  // This constructor is used for when the contract is staged in a `ContractStager`.
  ContractStagerHandle(ByteSpanConst staged_contract_view)
  : commited_handle{std::nullopt}, staged_view{staged_contract_view} {
    // Fill in the jump destination shared pointer so that all copies of the handle share the same
    // calculated bitset. This is only calculated the first time that the jump destinations are
    // requested.
    staged_valid_jump_destinations = std::make_shared<Optional<Bitset>>();
  }

  // This constructor is used for when the contract is commited in `Cabinet`.
  ContractStagerHandle(Cabinet::ContractHandle commited_contract_handle)
  : commited_handle{commited_contract_handle}, staged_view{std::nullopt} {}

  // This ByteSpanConst is valid until the next call to `UpdateCache` on the underlying Cabinet
  // database.
  FORCE_INLINE ByteSpanConst& operator*() {
    if (commited_handle.has_value()) {
      return **commited_handle;
    } else {
      DEBUG_ASSERT(staged_view.has_value());
      return *staged_view;
    }
  }

  // This ByteSpanConst is valid until the next call to `UpdateCache` on the underlying Cabinet
  // database.
  FORCE_INLINE ByteSpanConst* operator->() {
    if (commited_handle.has_value()) {
      return &**commited_handle;
    } else {
      DEBUG_ASSERT(staged_view.has_value());
      return &*staged_view;
    }
  }

  // This Bitset is valid until the next call to `UpdateCache` on the underlying Cabinet database.
  const Bitset& GetValidJumpDestinations() {
    if (LIKELY(commited_handle)) {
      return commited_handle->GetValidJumpDestinations();
    } else {
      // This handle is staged.
      DEBUG_ASSERT(staged_view);
      DEBUG_ASSERT(staged_valid_jump_destinations);
      if (UNLIKELY(!staged_valid_jump_destinations->has_value())) {
        // This is the first time the jump destinations have been requested on this handle.
        // Calculate them.
        staged_valid_jump_destinations->emplace();
        CalculateValidJumpDestinationsForBytecode(*staged_view, **staged_valid_jump_destinations);
      }
      return **staged_valid_jump_destinations;
    }
  }

  FORCE_INLINE bool IsCommitted() const {
    // A contract must be either committed or staged, never both.
    DEBUG_ASSERT(commited_handle.has_value() != staged_view.has_value());
    return commited_handle.has_value();
  }

private:
  Optional<Cabinet::ContractHandle> commited_handle;
  Optional<ByteSpanConst> staged_view;
  // If this is a staged handle, we share the valid jump destinations across all copies of this
  // handle for the same bytecode. This is only lazily filled in.
  std::shared_ptr<Optional<Bitset>> staged_valid_jump_destinations;
};

}  // namespace somnia::cabinet