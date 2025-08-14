#pragma once

#include "local_parameters.h"
#include "protocol_parameters.h"
#include "somnia/api/api_parameters.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/pbft/pbft_parameters.h"
#include "somnia/prism/parameters.h"
#include "somnia/state/execution_state_parameters.h"
#include "somnia/storage/storage_parameters.h"
#include "somnia/transport/server_connection_tracker.h"
#include <limits>
#include <string>

namespace somnia {

struct ChainParameters {
  // These parameters must match on all nodes. They require a hard fork to change.
  ProtocolParameters protocol_parameters;

  // These parameters can be changed locally without all nodes needing to agree.
  LocalParameters local_parameters;

  WorldStateParameters GetWorldStateParameters() const {
    WorldStateParameters parameters{protocol_parameters.world_state_protocol_parameters,
                                    local_parameters.world_state_local_parameters};

    // Tell Ice if it should maintain its slot index indices based on the local parameter.
    parameters.local.singleton_state_parameters.index_cache_slot_positions =
        local_parameters.enable_historical_state_indices;
    parameters.local.account_state_parameters.index_cache_slot_positions =
        local_parameters.enable_historical_state_indices;
    parameters.local.contract_storage_parameters.index_cache_slot_positions =
        local_parameters.enable_historical_state_indices;
    parameters.local.bls_link_state_parameters.index_cache_slot_positions =
        local_parameters.enable_historical_state_indices;
    parameters.local.bls_used_key_state_parameters.index_cache_slot_positions =
        local_parameters.enable_historical_state_indices;
    return parameters;
  }

  void ValidateParameters() const {
    // At least the maximum contract size must fit in the cabinet cache.
    RELEASE_ASSERT(
        local_parameters.world_state_local_parameters.cabinet_parameters.max_in_memory_cache_size >=
        protocol_parameters.maximum_contract_bytecode_size);

    // All transactions must at least fit into the consensus block limit.
    RELEASE_ASSERT(protocol_parameters.maximum_uncompressed_bytes_per_transaction <=
                   protocol_parameters.maximum_uncompressed_bytes_per_consensus_block);
    RELEASE_ASSERT(protocol_parameters.maximum_validation_gas_per_transaction <=
                   protocol_parameters.maximum_validation_gas_per_consensus_block);

    // All target data chain block limits must at least fit into the consensus block limit.
    RELEASE_ASSERT(local_parameters.target_maximum_validation_gas_per_data_chain_block <=
                   protocol_parameters.maximum_validation_gas_per_consensus_block);
    RELEASE_ASSERT(local_parameters.target_maximum_data_chain_block_uncompressed_bytes <=
                   protocol_parameters.maximum_uncompressed_bytes_per_consensus_block);
  }
};

}  // namespace somnia