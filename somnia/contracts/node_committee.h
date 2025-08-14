#pragma once

#include "somnia/contracts/contract_loader.h"
#include "somnia/crypto/bls.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/history/types.h"
#include "somnia/ice/ice.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"

namespace somnia {

// This is a wrapper for the `INodeCommittee` contract which gets deployed at genesis time, and is
// responsible for managing which nodes are in the proof of stake epoch.
struct NodeCommitteeContract {
  enum class EpochStatus { CURRENT, NEXT, FUTURE };

  struct PublicKeys {
    ecdsa::PublicKey ecdsa_public_key;
    bls::PublicKey bls_public_key;
    bls::pop::ProofOfPossession proof_of_possession;
    bls::ProofOfAddress proof_of_address;

    // Solidity encodes structs as tuples.
    using EncodedType = std::tuple<std::vector<std::uint8_t>, std::vector<std::uint8_t>,
                                   std::vector<std::uint8_t>, std::vector<std::uint8_t>>;

    static PublicKeys FromPublicKeys(const crypto::PublicKeys& public_keys);
    static PublicKeys FromEncodedType(EncodedType encoded);
    EncodedType ToEncodedType() const;
  };

  struct Node {
    Address node_address;
    uint256 staked_amount;
    PublicKeys public_keys;

    using EncodedType = std::tuple<Address, uint256, PublicKeys::EncodedType>;

    static Node FromEncodedType(const EncodedType& encoded);
  };

  struct FinalisedNodes {
    std::vector<EpochNode> epoch_nodes;
    std::vector<Address> invalid_nodes;
  };

  static const Contract& GetContract();
  NO_DISCARD static history::PrivilegedTransactionReceipt
  MoveToNextEpoch(TransactionExecutor& transaction_executor, uint256 rewards_payed_to_contract);
  NO_DISCARD static history::PrivilegedTransactionReceipt
  FinaliseEpoch(TransactionExecutor& transaction_executor);
  static FinalisedNodes GetFinalisedNodes(TransactionExecutor& transaction_executor,
                                          EpochStatus epoch_status);
  static uint256 GetCurrentGasPrice(const VersionedProtocolParameters& versioned_parameters,
                                    TransactionExecutor& transaction_executor);
  static TransactionOwned CreateGasPriceVoteTransaction(const Address& validator,
                                                        uint256 gas_price_vote,
                                                        RealClock::duration expiry);
  static TransactionOwned
  CreateVoteInactiveNodesTransaction(const Address& our_address,
                                     const std::vector<Address>& peer_addresses,
                                     RealClock::duration expiry);
};

}  // namespace somnia