#pragma once

#include "consensus_actor.h"
#include "somnia/backend/backend_pipeline.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/data_chains/data_chain_compressor.h"
#include "somnia/execution/execution_task_queue.h"
#include "somnia/lib/actor.h"

namespace somnia {

struct NodeActorManager;

// This can be submitted to send a transaction. The sender must be this node. The transaction is
// sent "unreliably", with no retries.
struct TransactionSenderSendUnreliableTransaction {
  TransactionOwned transaction;
};

using TransactionSenderActorInput = std::variant<TransactionSenderSendUnreliableTransaction>;

// The TransactionSenderActor is able to submit transactions sent from this node, for the purposes
// of submission to the protocol. It is currently setup to do a best-effort submission, with no
// retries.
struct TransactionSenderActor : public Actor<TransactionSenderActorInput> {
  TransactionSenderActor(NodeActorManager& node_actor_manager,
                         const ChainParameters& chain_parameters,
                         ExecutionTaskQueue& execution_task_queue, mempool::Mempool& mempool,
                         const crypto::PrivateKeys& our_private_keys);

private:
  NodeActorManager& node_actor_manager;
  ChainParameters chain_parameters;
  ExecutionTaskQueue& execution_task_queue;
  mempool::Mempool& mempool;
  crypto::PrivateKeys our_private_keys;

  virtual void ProcessInput(TransactionSenderActorInput&& input) override;
};

}  // namespace somnia