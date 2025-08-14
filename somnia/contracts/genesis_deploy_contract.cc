#include "somnia/contracts/genesis_deploy_contract.h"
#include "enshrined_contracts.h"

namespace somnia {

const Contract& GenesisDeployContract::GetContract() {
  static Contract kContract = ContractLoader::LoadContract("DeployEnshrined");
  return kContract;
}

void GenesisDeployContract::DeployAtGenesis(TransactionExecutor& transaction_executor) {
  // Deploy the genesis deployment contract at the fixed address.
  transaction_executor.DeployEnshrinedContract(ZeroAddress(),
                                               EnshrinedContracts::kGenesisDeployerContract,
                                               GetContract().GetDeploymentCode());

  // This must have created the contracts at the fixed addresses included. If they don't match,
  // check if the deployment contract has changed. These are steady addresses as they are deployed
  // from a fresh contract with a known address, `kGenesisDeployerContract`.
  RELEASE_ASSERT(GetNodeCommitteeAddress(transaction_executor) ==
                 EnshrinedContracts::kNodeCommitteeAddress);
  RELEASE_ASSERT(GetStakingContractAddress(transaction_executor) ==
                 EnshrinedContracts::kStakingContractAddress);
}

void GenesisDeployContract::AddNodeToGenesisCommittee(TransactionExecutor& transaction_executor,
                                                      Address node_address,
                                                      crypto::PublicKeys public_keys) {
  // Convert to this contracts public keys type.
  NodeCommitteeContract::PublicKeys node_public_keys;
  node_public_keys.ecdsa_public_key = public_keys.GetECDSAPublicKey();
  node_public_keys.bls_public_key = public_keys.GetBLSPublicKey();
  node_public_keys.proof_of_possession = public_keys.GetAccountBLSLink().proof_of_possession;
  node_public_keys.proof_of_address = public_keys.GetAccountBLSLink().proof_of_address;

  // Encode the function signature.
  static thread_local std::vector<std::uint8_t> storage;
  GetContract().EncodeFunctionCall(storage, "addNodeToCommittee", node_address,
                                   node_public_keys.ToEncodedType());

  // Create the transaction.
  TransactionView transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  // Stake the node with 5 million ETH.
  transaction.value = Somi(5000000);
  // We always send the deployment transactions from the zero address.
  transaction.from = ZeroAddress();
  transaction.to = EnshrinedContracts::kGenesisDeployerContract;
  transaction.execution_gas_limit = kMaxPossibleGas;
  transaction.data = storage;

  // Execute the privileged transaction using the transaction executor.
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.privileged_execution = true;
  TransactionReceipt receipt;
  transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

  // This must succeed.
  RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);
}

void GenesisDeployContract::AddDelegatedNodeToGenesisCommittee(
    TransactionExecutor& transaction_executor, Address node_address, Address delegator_address,
    crypto::PublicKeys public_keys) {
  // Convert to this contracts public keys type.
  NodeCommitteeContract::PublicKeys node_public_keys;
  node_public_keys.ecdsa_public_key = public_keys.GetECDSAPublicKey();
  node_public_keys.bls_public_key = public_keys.GetBLSPublicKey();
  node_public_keys.proof_of_possession = public_keys.GetAccountBLSLink().proof_of_possession;
  node_public_keys.proof_of_address = public_keys.GetAccountBLSLink().proof_of_address;

  // Encode the function signature.
  static thread_local std::vector<std::uint8_t> storage;
  GetContract().EncodeFunctionCall(storage, "createFullyDelegatedNode", node_address,
                                   node_public_keys.ToEncodedType());

  // Create the transaction.
  TransactionView transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  // Stake the node with 5 million ETH.
  transaction.value = Somi(5000000);
  transaction.from = delegator_address;
  transaction.to = EnshrinedContracts::kGenesisDeployerContract;
  transaction.execution_gas_limit = kMaxPossibleGas;
  transaction.data = storage;

  // Execute the privileged transaction using the transaction executor.
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.privileged_execution = true;
  TransactionReceipt receipt;
  transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

  // This must succeed.
  RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);
}

Address GenesisDeployContract::GetNodeCommitteeAddress(TransactionExecutor& transaction_executor) {
  // Encode the function signature.
  static thread_local std::vector<std::uint8_t> storage;
  GetContract().EncodeFunctionCall(storage, "get_node_committee_address");

  // Create the transaction.
  TransactionView transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = EnshrinedContracts::kGenesisDeployerContract;
  transaction.to = EnshrinedContracts::kGenesisDeployerContract;
  transaction.execution_gas_limit = kMaxPossibleGas;
  transaction.data = storage;

  // Simulate the transaction.
  std::vector<std::uint8_t> output;
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.return_data = output;
  execution_parameters.should_simulate = true;
  execution_parameters.privileged_execution = true;
  TransactionReceipt receipt;
  transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

  // This must succeed.
  RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);

  // Decode the Address.
  Address node_committee_address;
  std::size_t cursor = 0;
  bool result = SolidityABIDecoding::DecodeValue(output, cursor, node_committee_address);
  RELEASE_ASSERT(result);
  RELEASE_ASSERT(cursor == output.size());
  return node_committee_address;
}

Address
GenesisDeployContract::GetStakingContractAddress(TransactionExecutor& transaction_executor) {
  // Encode the function signature.
  static thread_local std::vector<std::uint8_t> storage;
  GetContract().EncodeFunctionCall(storage, "get_staking_address");

  // Create the transaction.
  TransactionView transaction;
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  transaction.nonce = 0;
  transaction.value = 0;
  transaction.from = EnshrinedContracts::kGenesisDeployerContract;
  transaction.to = EnshrinedContracts::kGenesisDeployerContract;
  transaction.execution_gas_limit = kMaxPossibleGas;
  transaction.data = storage;

  // Simulate the transaction.
  std::vector<std::uint8_t> output;
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.return_data = output;
  execution_parameters.should_simulate = true;
  execution_parameters.privileged_execution = true;
  TransactionReceipt receipt;
  transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);

  // This must succeed.
  RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);

  // Decode the Address.
  Address staking_address;
  std::size_t cursor = 0;
  bool result = SolidityABIDecoding::DecodeValue(output, cursor, staking_address);
  RELEASE_ASSERT(result);
  RELEASE_ASSERT(cursor == output.size());
  return staking_address;
}

}  // namespace somnia