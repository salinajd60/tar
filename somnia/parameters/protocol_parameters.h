#pragma once

#include "somnia/api/api_parameters.h"
#include "somnia/epoch/epoch_committee_override_parameters.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/parameters/transaction_injection/transaction_injection_parameters.h"
#include "somnia/pbft/pbft_parameters.h"
#include "somnia/state/execution_state_parameters.h"
#include "somnia/storage/storage_parameters.h"
#include "somnia/transport/server_connection_tracker.h"
#include <limits>
#include <string>

namespace somnia {
// These are parameters only used in the Ethereum gas testing mode. We expose them here so they can
// be overridden in Ethereum compatibility tests.
struct EthereumCompatibilityParameters {
  // This is the gas used for BASEFEE.
  uint256 base_fee = NanoSomi(30);
  uint256 blob_base_fee = NanoSomi(30);
  // Although in Ethereum these are set per transaction, this can be used to provide a constant
  // value during Ethereum compatibility testing.
  uint256 gas_price = NanoSomi(30);
  uint256 max_fee_per_gas = NanoSomi(30);
  uint256 max_priority_fee_per_gas = ~uint256{0};

  void SetBlobBaseFee(std::uint64_t excess_blob_gas) {
    // This implements the EIP-4844 fake exponential function. Copied from Geth in
    // eip4844.go:fakeExponential.
    auto fake_exponential = [](uint256 factor, uint256 numerator, uint256 denominator) {
      uint256 output = 0;
      uint256 accum = factor * denominator;
      for (std::size_t i = 1; accum > 0; i++) {
        output += accum;
        accum *= numerator;
        accum /= denominator;
        accum /= i;
      }
      return output / denominator;
    };

    // This is from Geth eip4844.go:CalcBlobFee
    blob_base_fee = fake_exponential(1, excess_blob_gas, 3338477);
  }
};

// Some protocol versions need to be parameterised based on the block of epoch number. This struct
// contains those parameters. The `ProtocolParameters` contains these versions for each different
// version.
//
// If you need to version a parameter from `ProtocolParameters`, you need to move it into this
// struct, and change each user of the parameter to call `GetVersionedParametersForBlock` on the
// block in question.
//
// We keep the defaults here as the defaults used in tests. These parameters should match the latest
// upcoming hard fork values as much as possible, unless they are unsuitable for test environments.
struct VersionedProtocolParameters {
  HELP("Whether to allow non-validators to run data chains.")
  bool allow_non_validator_data_chains = false;

  HELP(
      "If a transaction nonce is >= this nonce, it must exactly match the account's current nonce. "
      "A value of zero matches Ethereum nonce semantics.")
  std::uint64_t min_nonce_to_require_exact_match = 0;

  HELP("The number of elements in the account Ice database cache. This must be a power of two.")
  // The Ice cache size is intentionally smaller than the hard fork value by default, to be suitable
  // in test environments.
  std::uint64_t account_state_cache_size = 8ull * 1024;

  HELP("The number of elements in the contract Ice database cache. This must be a power of two.")
  // The Ice cache size is intentionally smaller than the hard fork value by default, to be suitable
  // in test environments.
  std::uint64_t contract_storage_cache_size = 8ull * 1024;

  HELP("If true, the blocks receipt hash contains the legacy historical transaction bundle result.")
  bool use_legacy_historical_transaction_bundle_result_in_block_receipts = false;

  HELP(
      "If true, the block miner will be set to the null address instead of the consensus block "
      "proposer.")
  bool null_miner_address = true;

  HELP("If true, dynamic gas pricing will be used on this fork.")
  bool enable_dynamic_gas_price = false;

  HELP("The snapshot format for the execution chain state snapshot.")
  ExecutionChainStateSnapshotVersion execution_chain_state_snapshot_version =
      ExecutionChainStateSnapshotVersion::DYNAMIC_GAS;

  HELP("If true, the interpreter will resolve lazy hashes if it is an input to a POP op.")
  bool evm_resolve_lazy_hashes_on_pop = false;

  HELP("A maximum of this much execution gas is guaranteed to be allowed in each data chain block")
  std::uint64_t maximum_guaranteed_execution_gas_per_data_chain_block = 20ull * 1000 * 1000;

  HELP("The execution gas to charge for each ice cache insertion")
  std::uint64_t execution_gas_per_cache_insertion = 2100;

  // If we assume 5 gas per nanosecond this budgets for 200us.
  HELP("The execution gas to charge for each ice disk read")
  std::uint64_t execution_gas_per_disk_read = 1'000'000;

  HELP("The execution gas to charge for each storage slot creation")
  std::uint64_t execution_gas_per_storage_slot_creation = 200'000;

  HELP("The execution gas to charge for each account creation")
  std::uint64_t execution_gas_per_account_creation = 400'000;

  HELP("The additional gas for a SELFBALANCE op beyond the statically applied 5 gas")
  std::uint64_t additional_self_balance_execution_gas = 300;

  HELP("The additional base gas for a KECCAK256 op beyond the statically applied 5 gas")
  std::uint64_t additional_keccak_base_execution_gas = 1220;

  HELP("The extra gas for each KECCAK256 word")
  std::uint64_t keccak_word_execution_gas = 300;

  HELP("The additional gas for each ADDMOD and MULMOD op beyond the statically applied 8 gas")
  std::uint64_t additional_512_bit_modular_execution_gas = 350;

  // If we assume 5 gas per nanosecond this budgets for 30us.
  HELP("The gas for the ecrecover precompile")
  std::uint64_t ecrecover_execution_gas = 150000;

  HELP("The gas multiplier for the SHA256 precompile")
  std::uint64_t sha256_precompile_gas_multiplier = 50;

  HELP("The gas multiplier for the RIPEMD-160 precompile")
  std::uint64_t ripemd160_precompile_gas_multiplier = 10;

  HELP("The gas multiplier for the MODEXP precompile")
  std::uint64_t modexp_precompile_gas_multiplier = 10;

  HELP("The gas multiplier for the ecadd precompile")
  std::uint64_t ecadd_precompile_gas_multiplier = 50;

  HELP("The gas multiplier for the ecmul precompile")
  std::uint64_t ecmul_precompile_gas_multiplier = 10;

  HELP("The gas multiplier for the ecpairing precompile")
  std::uint64_t ecpairing_precompile_gas_multiplier = 250;

  HELP("The gas multiplier for the point evaluation precompile")
  std::uint64_t point_eval_precompile_gas_multiplier = 50;

  HELP("The gas multiplier for the BLAKE2 precompile")
  std::uint64_t blake2_precompile_gas_multiplier = 10;

  HELP(
      "The execution gas charged per byte of transaction call data (zero or non-zero bytes are "
      "charged the same).")
  std::uint64_t execution_gas_per_call_data_byte = 160;

  HELP(
      "The smallest amount of fee paid by a transactor per unit of execution gas consumed."
      " Since the gas price is dynamic, it may be larger than this number but never lower.")
  uint256 base_execution_gas_price = NanoSomi(6);

  HELP("The maximum dynamic gas price.")
  uint256 maximum_execution_gas_price = NanoSomi(100'000);

  // These parameters control hard-fork related parameters for world state.
  WorldStateVersionedParameters world_state_versioned_parameters;

  HELP(
      "If true, non-existent storage slots that are read or set to zero are not created and their "
      "gas is not charged.")
  bool dont_create_empty_storage = true;

  HELP(
      "If true, the execution will charge gas to access accounts that are potentially cold during "
      "the call frame logic.")
  bool charge_destination_account_access = true;

  HELP("If true, the execution will charge gas when creating accounts.")
  bool charge_for_account_creation = true;

  HELP("If false, a call frame will not be given a gas stipend when a value of non-zero is used.")
  bool call_frame_value_gas_stipend = false;

  HELP("If true, a CALLCODE op will charge 9000 gas if the value is non-zero.")
  bool call_code_value_transfer_charge = false;

  HELP("If true, a CALL op will charge 9000 gas if the value is non-zero.")
  bool call_value_transfer_charge = true;

  HELP("The extra base gas for an EVM log, above 375")
  std::uint64_t transaction_log_extra_base_gas = 2825;

  HELP("The extra gas per EVM log topic, above 375")
  std::uint64_t transaction_log_extra_gas_per_topic = 4745;

  HELP("The gas per byte of dynamic data in an EVM log")
  std::uint64_t transaction_log_gas_per_data_byte = 160;

  HELP("The execution gas charged per byte of deployed EVM bytecode.")
  std::uint64_t execution_gas_per_byte_of_created_contract_code = 3125;

  // This is actually a "local parameter", as whether Cuthbert runs or not does not impact the
  // protocol at all, but it is here because it is a property which needs to be versioned alongside
  // the hard forks.
  HELP("If Cuthbert is supported in this hard fork.")
  bool cuthbert_is_supported = true;

  // This is intentionally done in milliseconds, so that the gas price is updated at a fixed cadence
  // even when blocks are taking longer to execute.
  HELP("The gas price will be updated every N milliseconds.")
  UnixTimestampMillis gas_price_update_interval_ms = 10'000;

  bool TransactionNonceIsValid(std::uint64_t transaction_nonce, std::uint64_t account_nonce) const {
    // Ethereum requires the transaction nonce to _exactly_ match the account nonce. The account
    // nonce is then incremented after applying the transaction. This essentially means transaction
    // nonces applied to the account must increment by one, making it challenging to apply
    // transactions in a higher throughput, non-synchronous environment (if a single transaction is
    // dropped all future transactions will not apply until the publishing client has "reset"
    // itself, a difficult view synchronisation problem).
    //
    // Somnia instead uses the semantics that a transaction nonce must be _greater than or equal to_
    // the account nonce, and the account nonce is set to the transaction nonce + 1 afterwards. This
    // means that if a constant stream of transactions has one which is dropped, the future
    // transactions will still succeed. A client can, for example, set their transaction nonces to
    // be the current UNIX timestamp, and then not require any synchronisation with the account
    // nonce.
    //
    // Note that an Ethereum client would still remain compatible with this rule, as it is a strict
    // relaxation of Ethereum's requirements.
    //
    // This rule, however, comes with an attack vector. A malicious client program could set the
    // transaction nonce to 2^64 - 1, (the maximum allowed transaction nonce, to avoid overflowing
    // the account nonce), which would go through but then prevent any transaction being applied to
    // that account ever again, locking any funds or value held in that account.
    //
    // To prevent this case, Somnia enforces Ethereum's semantics if the transaction nonce is >=
    // `min_nonce_to_require_exact_match`, which is a large value. This way, even if a malicious
    // client program sets the nonce to `min_nonce_to_require_exact_match - 1`, the account is not
    // locked as any Ethereum client could still run transactions.

    if (transaction_nonce == std::numeric_limits<std::uint64_t>::max()) {
      // We do not allow 2^64 as it would overflow the account nonce when incremented.
      return false;
    }

    if (transaction_nonce < min_nonce_to_require_exact_match) {
      // Use the "Somnia" rule described above.
      return transaction_nonce >= account_nonce;
    } else {
      // Use the Ethereum rule.
      return transaction_nonce == account_nonce;
    }
  }

  bool operator==(const VersionedProtocolParameters& other) const = default;
};

// These parameters control the block numbers that the various versioned hard forks take effect.
// These can be overwritten via the command line or in the presets. These hard forks are only
// applied after `SetupHardForks` is set. These default values are based on the Testnet hard fork
// blocks.
struct HardForkBlockParameters {
  HELP("The table hard fork enabled Ethereum nonce semantics and validator-only data chains.")
  LedgerBlockNumber table_hard_fork_block_number = 0;

  HELP(
      "The napkin hard fork increased Ice cache sizes, updated the block receipt format, set block "
      "miner address to zero, and updated POP execution behaviour.")
  LedgerBlockNumber napkin_hard_fork_block_number = 0;

  HELP(
      "The sink hard fork fixes a divergence bug within IceDB where the key cache was not being "
      "flushed properly.")
  LedgerBlockNumber sink_hard_fork_block_number = 0;

  HELP("The mop hard fork adjusts gas prices and enables dynamic pricing.")
  LedgerBlockNumber mop_hard_fork_block_number = 0;

  HELP("The lid hard fork further adjusts gas pricing.")
  LedgerBlockNumber lid_hard_fork_block_number = 0;

  HELP("The poke hard fork further adjusts gas pricing.")
  LedgerBlockNumber poke_hard_fork_block_number = 0;

  HELP("\"Dam\"")
  LedgerBlockNumber dam_hard_fork_block_number = 0;

  HELP("The box hard fork reintroduces gas stipend on CALL and CALLCODE")
  LedgerBlockNumber box_hard_fork_block_number = 0;

  HELP("The mug hard fork changes the gas fees for EVM logs")
  LedgerBlockNumber mug_hard_fork_block_number = 0;

  HELP("The beige hard fork reduced the cadence we updated the gas price")
  LedgerBlockNumber beige_hard_fork_block_number = 0;

  static void ApplyGenesisHardFork(VersionedProtocolParameters& parameters) {
    parameters.allow_non_validator_data_chains = true;
    parameters.min_nonce_to_require_exact_match = static_cast<std::uint64_t>(1) << 60;
    parameters.account_state_cache_size = 8ull * 1024 * 1024;
    parameters.contract_storage_cache_size = 8ull * 1024 * 1024;
    parameters.use_legacy_historical_transaction_bundle_result_in_block_receipts = true;
    parameters.null_miner_address = false;
    parameters.execution_chain_state_snapshot_version = ExecutionChainStateSnapshotVersion::GENESIS;
    parameters.evm_resolve_lazy_hashes_on_pop = true;
    parameters.maximum_guaranteed_execution_gas_per_data_chain_block = 0;
    parameters.execution_gas_per_cache_insertion = 2100;
    parameters.execution_gas_per_disk_read = 2100;
    parameters.execution_gas_per_storage_slot_creation = 0;
    parameters.execution_gas_per_account_creation = 0;
    parameters.execution_gas_per_call_data_byte = 16;
    parameters.additional_self_balance_execution_gas = 0;
    parameters.base_execution_gas_price = NanoSomi(30);
    parameters.maximum_execution_gas_price = NanoSomi(100'000);
    parameters.additional_keccak_base_execution_gas = 0;
    parameters.keccak_word_execution_gas = 6;
    parameters.additional_512_bit_modular_execution_gas = 0;
    parameters.ecrecover_execution_gas = 3000;
    parameters.sha256_precompile_gas_multiplier = 1;
    parameters.ripemd160_precompile_gas_multiplier = 1;
    parameters.modexp_precompile_gas_multiplier = 1;
    parameters.ecadd_precompile_gas_multiplier = 1;
    parameters.ecmul_precompile_gas_multiplier = 1;
    parameters.ecpairing_precompile_gas_multiplier = 1;
    parameters.point_eval_precompile_gas_multiplier = 1;
    parameters.blake2_precompile_gas_multiplier = 1;
    parameters.dont_create_empty_storage = false;
    parameters.charge_destination_account_access = false;
    parameters.charge_for_account_creation = false;
    parameters.call_frame_value_gas_stipend = true;
    parameters.call_code_value_transfer_charge = true;
    parameters.call_value_transfer_charge = true;
    parameters.transaction_log_extra_base_gas = 0;
    parameters.transaction_log_extra_gas_per_topic = 0;
    parameters.transaction_log_gas_per_data_byte = 8;
    parameters.execution_gas_per_byte_of_created_contract_code = 200;
    parameters.cuthbert_is_supported = false;
    parameters.gas_price_update_interval_ms = 0;

    parameters.world_state_versioned_parameters.ForEachParameters(
        [](ice::IceVersionedParameters& ice_versioned_parameters) {
          ice_versioned_parameters.enable_async_file_reader_fix = false;
          ice_versioned_parameters.dynamic_first_level_size = false;
          ice_versioned_parameters.num_elements_to_merge_per_second = 10ull * 1024 * 1024;
          ice_versioned_parameters.enable_predictable_cache_miss_gas = false;
        });
  }

  static void ApplyTableHardFork(VersionedProtocolParameters& parameters) {
    parameters.allow_non_validator_data_chains = false;
    parameters.min_nonce_to_require_exact_match = 0;
  }

  static void ApplyNapkinHardFork(VersionedProtocolParameters& parameters) {
    // This is ~20GB.
    parameters.account_state_cache_size = 32ull * 1024 * 1024;
    // This is ~40GB.
    parameters.contract_storage_cache_size = 128ull * 1024 * 1024;
    parameters.use_legacy_historical_transaction_bundle_result_in_block_receipts = false;
    parameters.null_miner_address = true;
    parameters.evm_resolve_lazy_hashes_on_pop = false;
  }

  static void ApplySinkHardFork(VersionedProtocolParameters& parameters) {
    parameters.world_state_versioned_parameters.ForEachParameters(
        [](ice::IceVersionedParameters& ice_versioned_parameters) {
          ice_versioned_parameters.enable_async_file_reader_fix = true;
        });
    // Cuthbert is only supported after this bug was fixed.
    parameters.cuthbert_is_supported = true;
  }

  static void ApplyMopHardFork(VersionedProtocolParameters& parameters) {
    parameters.enable_dynamic_gas_price = true;
    parameters.maximum_guaranteed_execution_gas_per_data_chain_block = 20ull * 1000 * 1000;
    // At roughly 7 nanoseconds per gas, and 100us per disk read, this is roughly 15 thousand
    // gas.
    parameters.execution_gas_per_disk_read = 15000;
    parameters.execution_gas_per_storage_slot_creation = 200000;
    parameters.execution_gas_per_call_data_byte = 160;
    parameters.additional_self_balance_execution_gas = 45;
  }

  static void ApplyLidHardFork(VersionedProtocolParameters& parameters) {
    parameters.base_execution_gas_price = NanoSomi(6);
    parameters.execution_gas_per_disk_read = 1'000'000;
    parameters.additional_keccak_base_execution_gas = 1220;
    parameters.keccak_word_execution_gas = 300;
    parameters.additional_512_bit_modular_execution_gas = 350;
    parameters.additional_self_balance_execution_gas = 300;
    parameters.ecrecover_execution_gas = 150000;
    parameters.sha256_precompile_gas_multiplier = 50;
    parameters.ripemd160_precompile_gas_multiplier = 10;
    parameters.modexp_precompile_gas_multiplier = 10;
    parameters.ecadd_precompile_gas_multiplier = 50;
    parameters.ecmul_precompile_gas_multiplier = 10;
    parameters.ecpairing_precompile_gas_multiplier = 250;
    parameters.point_eval_precompile_gas_multiplier = 50;
    parameters.blake2_precompile_gas_multiplier = 10;

    parameters.world_state_versioned_parameters.ForEachParameters(
        [](ice::IceVersionedParameters& ice_versioned_parameters) {
          ice_versioned_parameters.num_elements_to_merge_per_second = 100'000;
        });
  }

  static void ApplyPokeHardFork(VersionedProtocolParameters& parameters) {
    parameters.execution_gas_per_account_creation = 400'000;
    // Each cache insertion requires a state creation or an out-of-cache disk read which are both
    // expensive already so this simplifies the gas model.
    parameters.execution_gas_per_cache_insertion = 0;
    parameters.dont_create_empty_storage = true;
    parameters.charge_destination_account_access = true;
    parameters.charge_for_account_creation = true;
    parameters.call_value_transfer_charge = false;

    parameters.world_state_versioned_parameters.ForEachParameters(
        [](ice::IceVersionedParameters& ice_versioned_parameters) {
          ice_versioned_parameters.enable_predictable_cache_miss_gas = true;
        });
  }

  static void ApplyDamHardFork(VersionedProtocolParameters& parameters) {
    parameters.call_frame_value_gas_stipend = false;
    parameters.call_code_value_transfer_charge = false;
  }

  static void ApplyBoxHardFork(VersionedProtocolParameters& parameters) {
    parameters.call_frame_value_gas_stipend = true;
    parameters.call_code_value_transfer_charge = true;
    parameters.call_value_transfer_charge = true;
  }

  static void ApplyMugHardFork(VersionedProtocolParameters& parameters) {
    parameters.transaction_log_extra_base_gas = 2825;
    parameters.transaction_log_extra_gas_per_topic = 4745;
    parameters.transaction_log_gas_per_data_byte = 160;
    parameters.execution_gas_per_byte_of_created_contract_code = 3125;
  }

  static void ApplyBeigeHardFork(VersionedProtocolParameters& parameters) {
    parameters.gas_price_update_interval_ms = 10'000;
  }

  // This is used during Thinkpol and other tests to apply Ethereum gas parameters.
  static void ApplyEthereumGasParameters(VersionedProtocolParameters& parameters) {
    parameters.additional_self_balance_execution_gas = 0;
    parameters.additional_keccak_base_execution_gas = 0;
    parameters.keccak_word_execution_gas = 6;
    parameters.additional_512_bit_modular_execution_gas = 0;
    parameters.ecrecover_execution_gas = 3000;
    parameters.sha256_precompile_gas_multiplier = 1;
    parameters.ripemd160_precompile_gas_multiplier = 1;
    parameters.modexp_precompile_gas_multiplier = 1;
    parameters.ecadd_precompile_gas_multiplier = 1;
    parameters.ecmul_precompile_gas_multiplier = 1;
    parameters.ecpairing_precompile_gas_multiplier = 1;
    parameters.point_eval_precompile_gas_multiplier = 1;
    parameters.blake2_precompile_gas_multiplier = 1;
    parameters.execution_gas_per_cache_insertion = 0;
    parameters.execution_gas_per_storage_slot_creation = 0;
    parameters.execution_gas_per_account_creation = 0;
    parameters.execution_gas_per_disk_read = 0;
    parameters.charge_destination_account_access = false;
    parameters.call_frame_value_gas_stipend = true;
    parameters.call_code_value_transfer_charge = true;
    parameters.call_value_transfer_charge = true;
    parameters.transaction_log_extra_base_gas = 0;
    parameters.transaction_log_extra_gas_per_topic = 0;
    parameters.transaction_log_gas_per_data_byte = 8;
    parameters.execution_gas_per_byte_of_created_contract_code = 200;
    parameters.execution_gas_per_call_data_byte = 16;
  }
};

// These are the fixed parameters which must match on all nodes for the protocol to succeed. This
// also contains all of the `VersionedProtocolParameters`, which are retrievable via getters.
struct ProtocolParameters {
  HELP(
      "The network ID of the chain. This is used to make sure peers are only connecting to other "
      "peers on the network")
  uint256 network_id = 50312;

  HELP(
      "The chain ID of the chain. This is used to make sure transactions are only applied when "
      "signed for this chain.")
  uint256 chain_id = 50312;

  HELP("The number of ledger blocks in the epochs in this protocol version.")
  LedgerBlockNumber ledger_blocks_per_epoch = 128;

  HELP("The amount of validation gas for an ECDSA transaction")
  std::uint64_t ecdsa_validation_gas = 40000;

  HELP("The amount of validation gas for a BLS signature")
  std::uint64_t bls_signature_validation_gas = 1300000;

  HELP("If a transaction batch uses a merkle signature, it must be for >= this many transactions")
  std::uint64_t minimum_transactions_for_merkle_signature = 40;

  HELP("The execution gas used for all standard transactions.")
  std::uint64_t base_transaction_execution_gas = 21000;

  HELP("The execution gas used for transactions which create contracts.")
  std::uint64_t base_contract_creation_transaction_execution_gas = 53000;

  HELP("The validation gas used for account BLS link transactions")
  std::uint64_t account_link_validation_gas = 1000000;

  HELP("The execution gas used for account BLS link transactions")
  std::uint64_t account_link_execution_gas = 22000;

  HELP("If true, Ethereum transactions pre EIP-155 are allowed on the network.")
  bool allow_pre_eip_155_transactions = true;

  HELP("The maximum size in bytes of a contract bytecode")
  std::uint64_t maximum_contract_bytecode_size = 1ull * 1024 * 1024;

  HELP("The maximum size in bytes of a contract init-code")
  std::uint64_t maximum_contract_initcode_size = 1ull * 1024 * 1024;

  HELP("If true, transaction batches and account links will be supported on the chain.")
  bool allow_transaction_batches = false;

  // The protocol parameters for the PBFT network.
  pbft::PbftProtocolParameters pbft_protocol_parameters;

  // Ethereum parameters required for the EVM. This must be set iff kTestingWithEthereumGasModel is
  // true.
  EthereumCompatibilityParameters ethereum_compatibility_parameters;

  // The maximum number of blocks by which consensus can be in advance of execution.
  HELP(
      "We include the ledger block hash for block number N in the consensus block for block number "
      "N + ledger_block_commit_delay")
  LedgerBlockNumber ledger_block_commit_delay = 16;

  HELP("A data chain can only be advanced by this number of blocks in each consensus block")
  std::uint64_t maximum_advanceable_data_chain_blocks = 4;

  HELP("A maximum of this much validation gas will be included in each ConsensusBlock")
  // A single unit of validation gas is approximately 1ns of CPU time, so this allows
  // approximately 6 cores of validation work assuming a 10Hz block rate.
  std::uint64_t maximum_validation_gas_per_consensus_block = 600ull * 1000 * 1000;

  HELP("A maximum of this much compressed bytes will be included in each ConsensusBlock")
  std::uint64_t maximum_compressed_bytes_per_consensus_block = 32ull * 1024 * 1024;

  HELP("A maximum of this much uncompressed bytes will be included in each ConsensusBlock")
  std::uint64_t maximum_uncompressed_bytes_per_consensus_block = 512ull * 1024 * 1024;

  HELP("A maximum of this much execution gas will be included in each ConsensusBlock")
  std::uint64_t maximum_execution_gas_per_consensus_block = 15ull * 1000 * 1000 * 1000;

  HELP("Transactions are limited to this amount of validation gas")
  std::size_t maximum_validation_gas_per_transaction = 300ull * 1000 * 1000;

  HELP("Transactions are limited to this number of uncompressed bytes")
  std::size_t maximum_uncompressed_bytes_per_transaction = 128ull * 1024 * 1024;

  HELP("Transaction bundles are limited to this number of transaction")
  std::size_t max_num_transactions_per_transaction_bundle = 16 * 1024;

  HELP("The execution world state will be ticked at this block interval")
  LedgerBlockNumber world_state_tick_interval = 64;

  HELP("If true, transaction nonces will be checked. This must never be false in production.")
  bool enforce_nonces = true;

  HELP("The number of blocks before a BLS link is usable after execution.")
  std::uint64_t bls_link_usability_delay = 16;

  // These are the parameters for the execution database.
  WorldStateProtocolParameters world_state_protocol_parameters;

  // The parameters that control the storage database.
  StorageDatabaseProtocolParameters storage_database_protocol_parameters;

  // Epoch Committee Overrides.
  EpochCommitteeOverrideParameters epoch_committee_override_parameters;

  // Injected transactions at certain blocks.
  InjectedTransactionsParameters injected_transaction_parameters;

  // The block numbers in which each hard fork should take effect.
  HardForkBlockParameters hard_fork_block_parameters;

  template <typename Func>
  void ForEachDatabaseParameters(Func&& func) {
    world_state_protocol_parameters.ForEachParameters(func);
  }

  EpochNumber GetBlockEpochNumber(LedgerBlockNumber block_number) const {
    return block_number / ledger_blocks_per_epoch;
  }

  bool IsFirstBlockInEpoch(LedgerBlockNumber block_number) const {
    return block_number % ledger_blocks_per_epoch == 0;
  }

  bool IsLastBlockInEpoch(LedgerBlockNumber block_number) const {
    return block_number % ledger_blocks_per_epoch == (ledger_blocks_per_epoch - 1);
  }

  bool CanStartFromBlock(LedgerBlockNumber block_number) const {
    // We can start from any block which contains a snapshot.
    return BlockShouldContainSnapshot(block_number);
  }

  LedgerBlockNumber GetLastBlockInEpoch(EpochNumber epoch_number) const {
    return GetBlockNumberFromIndexInEpoch(epoch_number, ledger_blocks_per_epoch - 1);
  }

  std::uint64_t GetBlockIndexInEpoch(LedgerBlockNumber block_number) const {
    return block_number % ledger_blocks_per_epoch;
  }

  LedgerBlockNumber GetBlockNumberFromIndexInEpoch(EpochNumber epoch_number,
                                                   std::uint64_t block_index_in_epoch) const {
    RELEASE_ASSERT(block_index_in_epoch < ledger_blocks_per_epoch);
    return epoch_number * ledger_blocks_per_epoch + block_index_in_epoch;
  }

  bool IsBLSLinkUsable(LedgerBlockNumber current_block_number,
                       LedgerBlockNumber bls_link_block_number) const {
    return bls_link_block_number + bls_link_usability_delay <= current_block_number;
  }

  bool BlockShouldContainSnapshot(LedgerBlockNumber block_number) const {
    // The last block in each epoch contains a snapshot, as well as the genesis block.
    return IsLastBlockInEpoch(block_number) || block_number == 0;
  }

  // This returns the block number which contains the most recent snapshot since the passed in block
  // number.
  LedgerBlockNumber GetMostRecentSnapshotBlockNumberForBlock(LedgerBlockNumber block_number) const {
    if (BlockShouldContainSnapshot(block_number)) {
      // This block contains a snapshot itself.
      return block_number;
    } else {
      // Otherwise load the epoch of this block number.
      EpochNumber epoch_number = GetBlockEpochNumber(block_number);
      if (epoch_number == 0) {
        // This is in the genesis epoch, so the genesis block is the most recent snapshot.
        return 0;
      } else {
        // Otherwise it is the last block in the previous epoch.
        return GetLastBlockInEpoch(epoch_number - 1);
      }
    }
  }

  const VersionedProtocolParameters&
  GetVersionedParametersForBlock(LedgerBlockNumber ledger_block_number) const {
    // The first version must start from zero.
    DEBUG_ASSERT(private_versioned_parameters.front().first_block_number == 0);

    // We search from back to front as we are most likely in more recent versions.
    for (auto it = private_versioned_parameters.rbegin(); it != private_versioned_parameters.rend();
         ++it) {
      if (ledger_block_number >= it->first_block_number) {
        return it->parameters;
      }
    }

    UNREACHABLE
  }

  const VersionedProtocolParameters& GetGenesisVersionedParameters() const {
    return private_versioned_parameters.front().parameters;
  }

  const VersionedProtocolParameters& GetLatestVersionedParameters() const {
    return private_versioned_parameters.back().parameters;
  }

  template <typename Func>
  void AddVersionedParameters(LedgerBlockNumber first_block_number, Func&& modify_parameters) {
    if (first_block_number == 0) {
      // We allow modifying the genesis version.
      RELEASE_ASSERT(private_versioned_parameters.size() == 1);
      modify_parameters(private_versioned_parameters[0].parameters);
      return;
    }

    // Then the versions must increment.
    RELEASE_ASSERT(first_block_number >= private_versioned_parameters.back().first_block_number);

    // Modify the most recent version parameters.
    VersionedProtocolParameters new_parameters;
    if (!private_versioned_parameters.empty()) {
      new_parameters = private_versioned_parameters.back().parameters;
    }
    modify_parameters(new_parameters);

    // And add this as a new version.
    private_versioned_parameters.emplace_back(Version{first_block_number, new_parameters});
  }

  template <typename Func>
  void ForEachVersionedParameters(Func&& func) {
    for (auto& parameters : private_versioned_parameters) {
      func(parameters.parameters);
    }
  }

  // This adds all hard forks from `HardForkBlockParameters`.
  void SetupHardForks() {
    // Reset the hard forks.
    private_versioned_parameters = {Version{0, VersionedProtocolParameters{}}};

    // And add the hard forks.
    AddVersionedParameters(
        0, [](auto& parameters) { HardForkBlockParameters::ApplyGenesisHardFork(parameters); });
    AddVersionedParameters(
        hard_fork_block_parameters.table_hard_fork_block_number,
        [](auto& parameters) { HardForkBlockParameters::ApplyTableHardFork(parameters); });
    AddVersionedParameters(
        hard_fork_block_parameters.napkin_hard_fork_block_number,
        [](auto& parameters) { HardForkBlockParameters::ApplyNapkinHardFork(parameters); });
    AddVersionedParameters(
        hard_fork_block_parameters.sink_hard_fork_block_number,
        [](auto& parameters) { HardForkBlockParameters::ApplySinkHardFork(parameters); });
    AddVersionedParameters(
        hard_fork_block_parameters.mop_hard_fork_block_number,
        [](auto& parameters) { HardForkBlockParameters::ApplyMopHardFork(parameters); });
    AddVersionedParameters(
        hard_fork_block_parameters.lid_hard_fork_block_number,
        [](auto& parameters) { HardForkBlockParameters::ApplyLidHardFork(parameters); });
    AddVersionedParameters(
        hard_fork_block_parameters.poke_hard_fork_block_number,
        [](auto& parameters) { HardForkBlockParameters::ApplyPokeHardFork(parameters); });
    AddVersionedParameters(
        hard_fork_block_parameters.dam_hard_fork_block_number,
        [](auto& parameters) { HardForkBlockParameters::ApplyDamHardFork(parameters); });
    AddVersionedParameters(
        hard_fork_block_parameters.box_hard_fork_block_number,
        [](auto& parameters) { HardForkBlockParameters::ApplyBoxHardFork(parameters); });
    AddVersionedParameters(
        hard_fork_block_parameters.mug_hard_fork_block_number,
        [](auto& parameters) { HardForkBlockParameters::ApplyMugHardFork(parameters); });
    AddVersionedParameters(
        hard_fork_block_parameters.beige_hard_fork_block_number,
        [](auto& parameters) { HardForkBlockParameters::ApplyBeigeHardFork(parameters); });
  }

  // Start with the default versioned parameters. This unfortunately has to remain public in order
  // for reflection on this struct to still work.
  struct Version {
    LedgerBlockNumber first_block_number;
    VersionedProtocolParameters parameters;
  };

  std::vector<Version> private_versioned_parameters = {Version{0, VersionedProtocolParameters{}}};
};
}  // namespace somnia