#include "somnia/contracts/node_committee.h"

#include "enshrined_contracts.h"
#include "somnia/epoch/epoch_manager.h"

namespace somnia {

NodeCommitteeContract::PublicKeys
NodeCommitteeContract::PublicKeys::FromPublicKeys(const crypto::PublicKeys& public_keys) {
  PublicKeys result;
  result.ecdsa_public_key = public_keys.GetECDSAPublicKey();
  result.bls_public_key = public_keys.GetBLSPublicKey();
  result.proof_of_address = public_keys.GetAccountBLSLink().proof_of_address;
  result.proof_of_possession = public_keys.GetAccountBLSLink().proof_of_possession;
  return result;
}

NodeCommitteeContract::PublicKeys
NodeCommitteeContract::PublicKeys::FromEncodedType(EncodedType encoded) {
  PublicKeys public_keys;

  // Force each key to be the correct size. For invalid sized keys this will result in an invalid
  // key.
  std::get<0>(encoded).resize(public_keys.ecdsa_public_key.size());
  std::get<1>(encoded).resize(public_keys.bls_public_key.size());
  std::get<2>(encoded).resize(public_keys.proof_of_possession.size());
  std::get<3>(encoded).resize(public_keys.proof_of_address.size());

  // Copy in the data.
  memcpy(public_keys.ecdsa_public_key.data(), std::get<0>(encoded).data(),
         public_keys.ecdsa_public_key.size());
  memcpy(public_keys.bls_public_key.data(), std::get<1>(encoded).data(),
         public_keys.bls_public_key.size());
  memcpy(public_keys.proof_of_possession.data(), std::get<2>(encoded).data(),
         public_keys.proof_of_possession.size());
  memcpy(public_keys.proof_of_address.data(), std::get<3>(encoded).data(),
         public_keys.proof_of_address.size());

  return public_keys;
}

NodeCommitteeContract::PublicKeys::EncodedType
NodeCommitteeContract::PublicKeys::ToEncodedType() const {
  EncodedType encoded;
  std::get<0>(encoded) = {ecdsa_public_key.begin(), ecdsa_public_key.end()};
  std::get<1>(encoded) = {bls_public_key.begin(), bls_public_key.end()};
  std::get<2>(encoded) = {proof_of_possession.begin(), proof_of_possession.end()};
  std::get<3>(encoded) = {proof_of_address.begin(), proof_of_address.end()};
  return encoded;
}

NodeCommitteeContract::Node
NodeCommitteeContract::Node::FromEncodedType(const EncodedType& encoded) {
  Node node;
  node.node_address = std::get<0>(encoded);
  node.staked_amount = std::get<1>(encoded);
  node.public_keys = PublicKeys::FromEncodedType(std::get<2>(encoded));
  return node;
}

const Contract& NodeCommitteeContract::GetContract() {
  static Contract kContract = ContractLoader::LoadContract("NodeCommittee");
  return kContract;
}

history::PrivilegedTransactionReceipt
NodeCommitteeContract::MoveToNextEpoch(TransactionExecutor& transaction_executor,
                                       uint256 rewards_payed_to_contract) {
  // Encode the function signature.
  static thread_local std::vector<std::uint8_t> storage;
  GetContract().EncodeFunctionCall(storage, "moveToNextEpoch", rewards_payed_to_contract);

  // Create the transaction.
  TransactionView transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = EnshrinedContracts::kNodeCommitteeAddress;
  transaction.to = EnshrinedContracts::kNodeCommitteeAddress;
  transaction.execution_gas_limit = kMaxPossibleGas;
  transaction.data = storage;

  // Execute the transaction using the transaction executor.
  TransactionExecutor::ExecutionParameters execution_parameters;
  WorldStateRecording recording;
  execution_parameters.privileged_execution = true;
  execution_parameters.output_recording = recording;
  TransactionReceipt receipt;
  transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

  // This must succeed.
  RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);

  // Return the privileged transaction receipt.
  history::PrivilegedTransactionReceipt privileged_transaction_receipt;
  privileged_transaction_receipt.transaction = transaction.ToOwned();
  privileged_transaction_receipt.transaction_receipt = std::move(receipt);
  privileged_transaction_receipt.recording = std::move(recording);
  return privileged_transaction_receipt;
}

history::PrivilegedTransactionReceipt
NodeCommitteeContract::FinaliseEpoch(TransactionExecutor& transaction_executor) {
  // Encode the function signature.
  static thread_local std::vector<std::uint8_t> storage;
  GetContract().EncodeFunctionCall(storage, "finaliseEpoch");

  // Create the transaction.
  TransactionView transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = EnshrinedContracts::kNodeCommitteeAddress;
  transaction.to = EnshrinedContracts::kNodeCommitteeAddress;
  transaction.execution_gas_limit = kMaxPossibleGas;
  transaction.data = storage;

  // Execute the transaction using the transaction executor.
  TransactionExecutor::ExecutionParameters execution_parameters;
  WorldStateRecording recording;
  execution_parameters.privileged_execution = true;
  execution_parameters.output_recording = recording;
  TransactionReceipt receipt;
  transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

  // This must succeed.
  RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);

  // Return the privileged transaction receipt.
  history::PrivilegedTransactionReceipt privileged_transaction_receipt;
  privileged_transaction_receipt.transaction = transaction.ToOwned();
  privileged_transaction_receipt.transaction_receipt = std::move(receipt);
  privileged_transaction_receipt.recording = std::move(recording);
  return privileged_transaction_receipt;
}

NodeCommitteeContract::FinalisedNodes
NodeCommitteeContract::GetFinalisedNodes(TransactionExecutor& transaction_executor,
                                         EpochStatus epoch_status) {
  // To protect the node from any bugs in the the Committee Contract, we double check that the
  // validator nodes are not duplicated, have a valid stake, and that the public keys are valid.
  //
  // We collect addresses of invalid nodes, and return them to the caller. With the intention
  // that the caller at one point will start "vote out" procedure for these nodes. This
  // cannot be done in this method, as it requires a transaction to be sent to the contract
  // via standard mempool.
  //
  // Alternatively, we could have another "validate committee" contract that would make
  // the same checks on-chain and vote them out, but we still face the same dilemma of
  // when and how calling that contract.

  // Encode the function signature.
  static thread_local std::vector<std::uint8_t> storage;
  switch (epoch_status) {
  case EpochStatus::CURRENT:
    GetContract().EncodeFunctionCall(storage, "getCurrentEpochCommittee");
    break;
  case EpochStatus::NEXT:
    GetContract().EncodeFunctionCall(storage, "getNextEpochCommittee");
    break;
  case EpochStatus::FUTURE:
    GetContract().EncodeFunctionCall(storage, "getFinalisedNodes");
    break;
  }

  // Create the transaction.
  TransactionView transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = EnshrinedContracts::kNodeCommitteeAddress;
  transaction.to = EnshrinedContracts::kNodeCommitteeAddress;
  transaction.execution_gas_limit = kMaxPossibleGas;
  transaction.data = storage;

  // Execute the transaction using the direct executor.
  std::vector<std::uint8_t> output;
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.return_data = output;
  execution_parameters.should_simulate = true;
  execution_parameters.privileged_execution = true;
  TransactionReceipt receipt;
  transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);
  // This must succeed.
  RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);

  // Decode the Solidity type for (Node[]).
  std::tuple<std::vector<Node::EncodedType>> encoded_nodes;
  std::size_t cursor = 0;
  bool result = SolidityABIDecoding::DecodeValue(output, cursor, encoded_nodes);
  RELEASE_ASSERT(result);
  RELEASE_ASSERT(cursor == output.size());

  // And extract that into nodes.
  std::vector<Node> all_nodes;
  for (const auto& encoded_node : std::get<0>(encoded_nodes)) {
    all_nodes.emplace_back(Node::FromEncodedType(encoded_node));
  }

  struct UnfinalisedNode {
    uint256 staked_amount;
    crypto::PublicKeys public_keys;
  };

  FinalisedNodes finalised_nodes;

  std::vector<UnfinalisedNode> valid_nodes;
  UnorderedSet<HashableAddress> added_addresses;

  for (const auto& node : all_nodes) {
    if (node.staked_amount == 0) {
      // Every node must have something at stake.
      spdlog::warn(
          "Node with ECDSA public key {} had nothing at stake when finalising epoch. Skipping.",
          node.public_keys.ecdsa_public_key);
      finalised_nodes.invalid_nodes.push_back(node.node_address);
      continue;
    }

    // Create the public keys with the ECDSA signature.
    Optional<crypto::PublicKeys> public_keys =
        crypto::PublicKeys::PublicKeysFromECDSAPublicKey(node.public_keys.ecdsa_public_key);
    if (!public_keys) {
      // The ECDSA public key was invalid.
      spdlog::warn("Node had invalid ECDSA public key {} when finalising epoch. Skipping.",
                   node.public_keys.ecdsa_public_key);
      finalised_nodes.invalid_nodes.push_back(node.node_address);
      continue;
    }

    if (added_addresses.contains(public_keys->GetAddress())) {
      // We have already added this node.
      spdlog::warn("Duplicate node {} when finalising epoch. Skipping.", public_keys->GetAddress());
      finalised_nodes.invalid_nodes.push_back(node.node_address);
      continue;
    }

    // Then try and add the BLS public keys.
    if (!public_keys->TryAddBLSPublicKey(node.public_keys.bls_public_key,
                                         node.public_keys.proof_of_possession,
                                         node.public_keys.proof_of_address)) {
      // The public keys were invalid. Skip this node.
      spdlog::warn("Node {} had invalid BLS public key {} when finalising epoch. Skipping.",
                   public_keys->GetAddress(), node.public_keys.bls_public_key);
      finalised_nodes.invalid_nodes.push_back(node.node_address);
      continue;
    }

    valid_nodes.emplace_back(node.staked_amount, *public_keys);
    added_addresses.emplace(public_keys->GetAddress());
  }

  if (valid_nodes.empty()) {
    spdlog::fatal("No valid nodes were added during finalisation of epoch. This is fatal.");
  }

  // Sort the nodes by address to ensure that the vote allocation algorithm runs deterministically.
  std::sort(valid_nodes.begin(), valid_nodes.end(),
            [](const UnfinalisedNode& a, const UnfinalisedNode& b) {
              return a.public_keys.GetAddress() < b.public_keys.GetAddress();
            });

  finalised_nodes.epoch_nodes.resize(valid_nodes.size());

  AllocateVotesToNodeCommittee(
      valid_nodes.size(),
      [&](std::size_t node_index) { return valid_nodes[node_index].staked_amount; },
      [&](std::size_t node_index, std::uint64_t num_votes) {
        finalised_nodes.epoch_nodes[node_index] = {num_votes, valid_nodes[node_index].public_keys};
      });

  // Check that the total number of votes is correct.
  MAYBE_UNUSED std::uint64_t sum_of_votes = 0;
  for (const EpochNode& node : finalised_nodes.epoch_nodes) {
    sum_of_votes += node.num_votes;
  }
  RELEASE_ASSERT(sum_of_votes == kTotalCommitteeVotes);

  return finalised_nodes;
}

uint256
NodeCommitteeContract::GetCurrentGasPrice(const VersionedProtocolParameters& versioned_parameters,
                                          TransactionExecutor& transaction_executor) {
  // Create the transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = EnshrinedContracts::kNodeCommitteeAddress;
  transaction.to = EnshrinedContracts::kNodeCommitteeAddress;
  transaction.execution_gas_limit = kMaxPossibleGas;
  GetContract().EncodeFunctionCall(transaction.data, "getCurrentGasPrice",
                                   versioned_parameters.base_execution_gas_price);

  // Execute the transaction using the direct executor.
  std::vector<std::uint8_t> output;
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.return_data = output;
  execution_parameters.should_simulate = true;
  execution_parameters.privileged_execution = true;
  TransactionReceipt receipt;
  transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);
  // This must succeed.
  RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);

  // Decode the gas price.
  uint256 gas_price;
  std::size_t cursor = 0;
  bool result = SolidityABIDecoding::DecodeValue(output, cursor, gas_price);
  RELEASE_ASSERT(result);
  RELEASE_ASSERT(cursor == output.size());

  // And bound this by the maximum gas price.
  if (gas_price > versioned_parameters.maximum_execution_gas_price) {
    gas_price = versioned_parameters.maximum_execution_gas_price;
  }
  return gas_price;
}

TransactionOwned NodeCommitteeContract::CreateGasPriceVoteTransaction(const Address& validator,
                                                                      uint256 gas_price_vote,
                                                                      RealClock::duration expiry) {
  UnixTimestampMillis expiry_time = TimePointToUnixMillis(RealClock::now() + expiry);
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = validator;
  transaction.to = EnshrinedContracts::kNodeCommitteeAddress;
  transaction.execution_gas_limit = 10000000;
  GetContract().EncodeFunctionCall(transaction.data, "setNodeGasPriceVote", gas_price_vote,
                                   expiry_time);
  return transaction;
}

TransactionOwned NodeCommitteeContract::CreateVoteInactiveNodesTransaction(
    const Address& our_address, const std::vector<Address>& peer_addresses,
    RealClock::duration expiry) {
  UnixTimestampMillis expiry_time = TimePointToUnixMillis(RealClock::now() + expiry);
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = our_address;
  transaction.to = EnshrinedContracts::kNodeCommitteeAddress;
  transaction.execution_gas_limit = 10000000;
  GetContract().EncodeFunctionCall(transaction.data, "voteInactiveNodes", peer_addresses, false,
                                   expiry_time);
  return transaction;
}

}  // namespace somnia