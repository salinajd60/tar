#include "somnia/epoch/epoch_manager.h"
#include <cstddef>
#include <cstdint>

namespace somnia {

// Apportion votes to a set of nodes in proportion to the size of their stakes,
// such that the total number of votes exactly equals kTotalCommitteeVotes.
void AllocateVotesToNodeCommittee(
    const std::size_t num_nodes_on_committee,
    const FunctionView<uint256(std::size_t)> read_stake_callback,
    const FunctionView<void(std::size_t, std::uint64_t)> write_votes_callback) {
  static_assert(kTotalCommitteeVotes <= std::numeric_limits<std::uint64_t>::max());

  uint256 sum_of_stakes = 0;
  for (std::size_t i = 0; i < num_nodes_on_committee; i++) {
    sum_of_stakes += read_stake_callback(i);
  }
  RELEASE_ASSERT(sum_of_stakes > 0);

  struct ScaledStake {
    std::size_t node_index;
    std::uint64_t quotient;
    uint256 remainder;
  };
  std::vector<ScaledStake> scaled_stakes;

  uint256 sum_of_quotients = 0;
  for (std::size_t i = 0; i < num_nodes_on_committee; i++) {
    const uint256 stake = read_stake_callback(i);
    const uint256 quotient = (stake * kTotalCommitteeVotes) / sum_of_stakes;
    const uint256 remainder = (stake * kTotalCommitteeVotes) % sum_of_stakes;
    RELEASE_ASSERT(quotient <= kTotalCommitteeVotes);
    scaled_stakes.emplace_back(i, quotient.To64BitUnsafe(), remainder);
    sum_of_quotients += quotient;
  }
  RELEASE_ASSERT(sum_of_quotients <= kTotalCommitteeVotes);

  const std::uint64_t num_missing_votes = kTotalCommitteeVotes - sum_of_quotients.To64BitUnsafe();
  RELEASE_ASSERT(num_missing_votes <= num_nodes_on_committee);

  // Sort the largest remainders to the front, using index as tie breaker.
  std::sort(scaled_stakes.begin(), scaled_stakes.end(),
            [](const ScaledStake& a, const ScaledStake& b) {
              return (a.remainder != b.remainder) ? a.remainder > b.remainder
                                                  : a.node_index < b.node_index;
            });

  // Add 1 to the N elements with the largest remainders.
  // This gives us the correct number of votes, while minimising the
  // discrepancy between a node's stake and its vote share.
  for (std::uint64_t i = 0; i < num_missing_votes; i++) {
    scaled_stakes[i].quotient += 1;
  }

  DEBUG_ASSERT(kTotalCommitteeVotes ==
               std::accumulate(scaled_stakes.begin(), scaled_stakes.end(), 0u,
                               [&](std::uint64_t sum, const ScaledStake& stake) {
                                 return sum + stake.quotient;
                               }));

  // Set the number of votes on each node.
  for (std::size_t i = 0; i < scaled_stakes.size(); i++) {
    write_votes_callback(scaled_stakes[i].node_index, scaled_stakes[i].quotient);
  }
}

EpochData::EpochData(EpochNumber in_epoch_number, std::vector<EpochNode> in_committee_nodes,
                     std::vector<Address> in_invalid_node_addresses) {
  epoch_number = in_epoch_number;
  committee_nodes = std::move(in_committee_nodes);
  invalid_node_addresses = std::move(in_invalid_node_addresses);
  // We should never add an empty epoch.
  RELEASE_ASSERT(!committee_nodes.empty());

  std::uint64_t sum_of_votes = 0;
  for (const EpochNode& node : committee_nodes) {
    sum_of_votes += node.num_votes;
  }
  RELEASE_ASSERT(sum_of_votes == kTotalCommitteeVotes);

  std::size_t committee_size = committee_nodes.size();
  committee_node_addresses.resize(committee_size);
  validators.clear();
  address_to_committee_index.clear();
  bls_public_key_to_committee_index.clear();

  for (std::size_t validator_index = 0; validator_index < committee_size; validator_index++) {
    crypto::PublicKeys validator_keys = committee_nodes[validator_index].public_keys;
    committee_node_addresses[validator_index] = validator_keys.GetAddress();
    validators.emplace_back(EpochValidator{validator_keys.GetAddress(), validator_keys,
                                           validator_keys.ProveBLSPublicKey()});
    address_to_committee_index.emplace(validator_keys.GetAddress(), validator_index);
    bls_public_key_to_committee_index.emplace(validator_keys.GetBLSPublicKey(), validator_index);
  }

  for (std::size_t validator_index = 0; validator_index < committee_size; validator_index++) {
    spdlog::info("Setting peer {} to {} with {} votes in epoch {}.", validator_index,
                 GetValidator(validator_index).address, GetNumVotes(validator_index), epoch_number);
  }
}

Address EpochData::ConsensusLeaderForView(std::uint64_t view_number) const {
  return committee_node_addresses[view_number % committee_node_addresses.size()];
}

const EpochValidator& EpochData::GetValidator(std::size_t replica_index) const {
  RELEASE_ASSERT(replica_index < validators.size());
  return validators[replica_index];
}

const EpochValidator& EpochData::GetValidator(const Address& peer) const {
  return GetValidator(GetReplicaIndex(peer));
}

std::size_t EpochData::GetReplicaIndex(const Address& address) const {
  return address_to_committee_index.at(address);
}

std::size_t EpochData::GetReplicaIndex(const bls::PublicKey& bls_public_key) const {
  return bls_public_key_to_committee_index.at(bls_public_key);
}

Address EpochData::GetAddressForReplica(std::size_t replica_index) const {
  return committee_node_addresses.at(replica_index);
}

bool EpochData::IsInCommittee(const Address& address) const {
  return address_to_committee_index.count(address);
}

bool EpochData::IsInCommittee(const bls::PublicKey& bls_public_key) const {
  return bls_public_key_to_committee_index.count(bls_public_key);
}

uint64_t EpochData::GetNumVotes(std::size_t replica_index) const {
  RELEASE_ASSERT(replica_index < committee_nodes.size());
  return committee_nodes[replica_index].num_votes;
}

uint64_t EpochData::GetNumVotes(const Address& address) const {
  return GetNumVotes(GetReplicaIndex(address));
}

std::size_t EpochData::GetCommitteeSize() const {
  return committee_node_addresses.size();
}

EpochManager::EpochManager(const ChainParameters& chain_parameters) {
  // Apply any overrides
  for (const auto& [epoch_number, epoch_committee_nodes] :
       chain_parameters.protocol_parameters.epoch_committee_override_parameters.overrides) {
    RELEASE_ASSERT(!epoch_overrides.contains(epoch_number) &&
                   "Epoch committee overrides shouldn't contain any duplicate epoch numbers.");
    spdlog::info("Applying epoch committee override for epoch {} with {} validators.", epoch_number,
                 epoch_committee_nodes.size());
    std::vector<EpochNode> validators;

    // Setup node public keys
    for (const auto& node : epoch_committee_nodes) {
      validators.emplace_back(0, node.ToPublicKeys());
    }

    // Allocate votes evenly - we do this by saying each node has an equal stake (of 1).
    AllocateVotesToNodeCommittee(
        validators.size(), [](std::size_t index) { return 1; },
        [&](std::size_t index, std::uint64_t num_votes) {
          validators[index].num_votes = num_votes;
        });

    // Create the epoch data.
    std::unique_ptr<EpochData> epoch_data =
        std::make_unique<EpochData>(epoch_number, std::move(validators));

    // Apply the override.
    epoch_overrides.emplace(epoch_number, std::move(epoch_data));
  }
}

void EpochManager::SetEpoch(EpochNumber epoch_number, const std::vector<EpochNode>& validators,
                            const std::vector<Address>& invalid_node_addresses) {
  std::unique_lock guard{*epochs_lock};
  RELEASE_ASSERT(!epochs.contains(epoch_number));
  epochs.emplace(epoch_number,
                 std::make_unique<EpochData>(epoch_number, validators, invalid_node_addresses));
}

bool EpochManager::HasEpoch(EpochNumber epoch_number) const {
  std::shared_lock guard{*epochs_lock};
  return epochs.contains(epoch_number);
}

const EpochData& EpochManager::GetEpoch(EpochNumber epoch_number) const {
  RELEASE_ASSERT(HasEpoch(epoch_number));
  std::shared_lock guard{*epochs_lock};
  if (auto it = epoch_overrides.find(epoch_number); it != epoch_overrides.end()) {
    return *it->second;
  }
  return *epochs.at(epoch_number);
}

}  // namespace somnia