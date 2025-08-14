#pragma once

#include "somnia/contracts/contract_loader.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/lib/common_basic.h"

namespace somnia {

// This is a wrapper for the contract which itself deploys the Somnia protocol genesis contracts at
// genesis time.
struct GenesisDeployContract {
  static const Contract& GetContract();
  static void DeployAtGenesis(TransactionExecutor& transaction_executor);
  static void AddNodeToGenesisCommittee(TransactionExecutor& transaction_executor,
                                        Address node_address, crypto::PublicKeys public_keys);
  static void AddDelegatedNodeToGenesisCommittee(TransactionExecutor& transaction_executor,
                                                 Address node_address, Address delegator_address,
                                                 crypto::PublicKeys public_keys);

private:
  static Address GetNodeCommitteeAddress(TransactionExecutor& transaction_executor);
  static Address GetStakingContractAddress(TransactionExecutor& transaction_executor);
};

}  // namespace somnia