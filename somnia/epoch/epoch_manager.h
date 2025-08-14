#pragma once

#include "somnia/crypto/crypto.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/parameters/parameters.h"

#include <shared_mutex>

namespace somnia {

// Each epoch has a committee of nodes who vote on decisions. Each node gets a number of
// votes proportionate to the size of its stake. For convenience we scale the stakes to
// sum to a fixed number of votes, and we use this strange number because it represents
// 3f + 1 in the terminology of Byzantine fault tolerance.
constexpr std::uint64_t kTotalCommitteeVotes = 3'000'000'001;

// Byzantine fault tolerance (BFT) shows that it's possible for a distributed system to
// preserve consensus provided that fewer than a third of replicas are faulty or malicious.
// (In BFT terminology, that's expressed as f out of 3f + 1 replicas.) Equivalently, in our
// proof-of-stake system, we proceed as though one third of the total votes are malicious.

// f + 1 votes: this is the threshold at which we assume at least one vote from a non-Byzantine
// node.
constexpr std::uint64_t kFPlusOneVotes = 1 + kTotalCommitteeVotes / 3;
static_assert(kFPlusOneVotes == 1'000'000'001);

// 2f + 1 votes: this is the threshold at which we assume that non-Byzantine nodes are outvoting
// Byzantine ones.
constexpr std::uint64_t kTwoFPlusOneVotes = 1 + 2 * kTotalCommitteeVotes / 3;
static_assert(kTwoFPlusOneVotes == 2'000'000'001);

// A utility to allocate the normalised voting share to a set of nodes given their stake.
void AllocateVotesToNodeCommittee(
    std::size_t num_nodes_on_committee, FunctionView<uint256(std::size_t)> read_stake_callback,
    FunctionView<void(std::size_t, std::uint64_t)> write_votes_callback);

// Finalised data for one of the nodes on an epoch's committee.
struct EpochNode {
  std::uint64_t num_votes;
  crypto::PublicKeys public_keys;

  auto CollectProperties() const {
    return smash::Properties(num_votes, public_keys);
  }
};

struct EpochValidator {
  Address address;
  crypto::PublicKeys public_keys;
  bls::pop::ProofOfPossessedPublicKey proved_public_key;
};

struct EpochData {
  EpochNumber epoch_number;
  std::vector<EpochNode> committee_nodes;
  std::vector<Address> committee_node_addresses;
  std::vector<EpochValidator> validators;
  UnorderedMap<HashableAddress, std::size_t> address_to_committee_index;
  UnorderedMap<bls::HashablePublicKey, std::size_t> bls_public_key_to_committee_index;
  std::vector<Address> invalid_node_addresses;

  EpochData(EpochNumber in_epoch_number, std::vector<EpochNode> in_committee_nodes,
            std::vector<Address> in_invalid_node_addresses = std::vector<Address>{});

  Address ConsensusLeaderForView(std::uint64_t view_number) const;
  const EpochValidator& GetValidator(std::size_t replica_index) const;
  const EpochValidator& GetValidator(const Address& peer) const;
  std::size_t GetReplicaIndex(const Address& address) const;
  std::size_t GetReplicaIndex(const bls::PublicKey& bls_public_key) const;
  Address GetAddressForReplica(std::size_t replica_index) const;
  bool IsInCommittee(const Address& address) const;
  bool IsInCommittee(const bls::PublicKey& bls_public_key) const;
  std::uint64_t GetNumVotes(std::size_t replica_index) const;
  std::uint64_t GetNumVotes(const Address& address) const;
  std::size_t GetCommitteeSize() const;
};

// This contains the validator set for a given epoch.
struct EpochManager {
  EpochManager(const ChainParameters& chain_parameters);

  void SetEpoch(EpochNumber in_epoch_number, const std::vector<EpochNode>& validators,
                const std::vector<Address>& invalid_node_addresses = std::vector<Address>{});
  bool HasEpoch(EpochNumber epoch_number) const;
  const EpochData& GetEpoch(EpochNumber epoch_number) const;

private:
  UnorderedMap<EpochNumber, std::unique_ptr<EpochData>> epochs;
  UnorderedMap<EpochNumber, std::unique_ptr<EpochData>> epoch_overrides;
  std::unique_ptr<std::shared_mutex> epochs_lock = std::make_unique<std::shared_mutex>();
};

}  // namespace somnia