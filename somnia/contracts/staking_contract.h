#pragma once

#include "somnia/contracts/contract_loader.h"
#include "somnia/crypto/bls.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/ice/ice.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"

namespace somnia {

// This is a wrapper for the `ISomniaStaking` contract which gets deployed at genesis time. The
// nodes don't interact with this contract themselves at runtime, but it is used to add validators
// to the committee.
struct StakingContract {
  // For development, we currently grant this private key the ability to add other validator nodes.
  // This role is granted during genesis time, and then we can call
  // `CreateAddValidatorToCommitteeTransaction` to add other validator nodes to the epoch.
  inline static const ecdsa::PrivateKey kDeveloperAdminPrivateKey = HexToArray<ecdsa::PrivateKey>(
      "0xeeec942b705f59000bd53371053be53cd013c33fe68cc571c058daed34cbfaa5");
  inline static const Address kDeveloperAdminAddress =
      ecdsa::AddressFromPublicKey(ecdsa::GetPublicKey(kDeveloperAdminPrivateKey)).value_checked();

  static const Contract& GetContract();
  static TransactionOwned CreateGrantRoleTransaction(const Address& granter_address,
                                                     const Address& grantee_address,
                                                     const std::string& role);
  static TransactionOwned
  CreateStakeAndAddValidatorToCommitteeTransaction(const crypto::PublicKeys& new_validator);
  static TransactionOwned CreateStakerCreationTransaction(Address node_address);
  static TransactionOwned CreateDelegateStakeTransaction(Address staker_address,
                                                         Address node_address, uint256 amount);
  static TransactionOwned CreateEmergencyUnstakeRequestTransaction(const Address& validator);
  static TransactionOwned CreateLeaveCommitteeTransaction(const Address& validator);
  static TransactionOwned CreateRejoinCommitteeTransaction(const crypto::PublicKeys& validator);
  static TransactionOwned
  CreateSetValidatorDelegatedStakeRateTransaction(Address validator, uint256 delegated_stake_rate);
};

}  // namespace somnia