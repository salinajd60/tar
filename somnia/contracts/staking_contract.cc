#include "somnia/contracts/staking_contract.h"

#include "enshrined_contracts.h"
#include "node_committee.h"
#include "somnia/epoch/epoch_manager.h"

namespace somnia {

const Contract& StakingContract::GetContract() {
  static Contract kContract = ContractLoader::LoadContract("SomniaStaking");
  return kContract;
}

TransactionOwned StakingContract::CreateGrantRoleTransaction(const Address& granter_address,
                                                             const Address& grantee_address,
                                                             const std::string& role) {
  // Hash the role.
  Hash role_hash = Keccak256::HashData(StringViewToByteSpan(role));

  // Create the transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = granter_address;
  transaction.to = EnshrinedContracts::kStakingContractAddress;
  transaction.execution_gas_limit = 20000000;
  GetContract().EncodeFunctionCall(transaction.data, "grantRole", role_hash, grantee_address);
  return transaction;
}

TransactionOwned StakingContract::CreateStakeAndAddValidatorToCommitteeTransaction(
    const crypto::PublicKeys& new_validator) {
  // Collect the public keys.
  NodeCommitteeContract::PublicKeys public_keys =
      NodeCommitteeContract::PublicKeys::FromPublicKeys(new_validator);

  // And stake 5 million Somi, the current stake amount.
  uint256 amount_to_stake = Somi(5000000);

  // Create the transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = amount_to_stake;
  transaction.from = kDeveloperAdminAddress;
  transaction.to = EnshrinedContracts::kStakingContractAddress;
  transaction.execution_gas_limit = 20000000;
  GetContract().EncodeFunctionCall(transaction.data, "nodeCallerStakeAndJoinCommittee",
                                   new_validator.GetAddress(), amount_to_stake,
                                   public_keys.ToEncodedType());
  return transaction;
}

TransactionOwned StakingContract::CreateStakerCreationTransaction(Address node_address) {
  // Encode the function signature.
  static thread_local std::vector<std::uint8_t> storage;
  GetContract().EncodeFunctionCall(storage, "createStaker", node_address, uint256(0));

  // Create the transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  // We always send the deployment transactions from the zero address.
  transaction.from = ZeroAddress();
  transaction.to = EnshrinedContracts::kStakingContractAddress;
  transaction.execution_gas_limit = kMaxPossibleGas;
  transaction.data = storage;

  return transaction;
}

TransactionOwned StakingContract::CreateDelegateStakeTransaction(Address staker_address,
                                                                 Address node_address,
                                                                 uint256 amount) {
  // Encode the function signature.
  static thread_local std::vector<std::uint8_t> storage;
  GetContract().EncodeFunctionCall(storage, "delegateStake", node_address, amount);

  // Create the transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = amount;
  transaction.from = staker_address;
  transaction.to = EnshrinedContracts::kStakingContractAddress;
  transaction.execution_gas_limit = kMaxPossibleGas;
  transaction.data = storage;

  return transaction;
}

TransactionOwned
StakingContract::CreateEmergencyUnstakeRequestTransaction(const Address& validator) {
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = kDeveloperAdminAddress;
  transaction.to = EnshrinedContracts::kStakingContractAddress;
  transaction.execution_gas_limit = 20000000;
  GetContract().EncodeFunctionCall(transaction.data, "emergencyUnstakeRequest", validator);
  return transaction;
}

TransactionOwned StakingContract::CreateLeaveCommitteeTransaction(const Address& validator) {
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = validator;
  transaction.to = EnshrinedContracts::kStakingContractAddress;
  transaction.execution_gas_limit = 20000000;
  GetContract().EncodeFunctionCall(transaction.data, "leaveCommittee");
  return transaction;
}

TransactionOwned
StakingContract::CreateRejoinCommitteeTransaction(const crypto::PublicKeys& validator) {
  // Collect the public keys.
  NodeCommitteeContract::PublicKeys public_keys =
      NodeCommitteeContract::PublicKeys::FromPublicKeys(validator);

  // Create the transaction.
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = validator.GetAddress();
  transaction.to = EnshrinedContracts::kStakingContractAddress;
  transaction.execution_gas_limit = 20000000;
  GetContract().EncodeFunctionCall(transaction.data, "joinCommittee", validator.GetAddress(),
                                   public_keys.ToEncodedType());
  return transaction;
}

TransactionOwned
StakingContract::CreateSetValidatorDelegatedStakeRateTransaction(Address validator,
                                                                 uint256 delegated_stake_rate) {
  TransactionOwned transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = validator;
  transaction.to = EnshrinedContracts::kStakingContractAddress;
  transaction.execution_gas_limit = 20000000;
  GetContract().EncodeFunctionCall(transaction.data, "setValidatorDelegatedStakeRate",
                                   delegated_stake_rate);
  return transaction;
}

}  // namespace somnia