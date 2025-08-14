#pragma once
#include "evm_common.h"
#include "precompile_executor.h"
#include "somnia/execution/evm_execution_environment.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/ops.h"
#include "somnia/parameters/parameters.h"
#include "somnia/prism/prism_compiler.h"
#include "somnia/prism/prism_program_storage.h"
#include "somnia/prism/program_loader.h"

namespace somnia {

// The `LocalContractDatabase` keeps information about recently called contracts in-memory. This is
// used to run an execution fast path, which looks up the contract once, in this class' hash map,
// and then it has all the information needed to directly execute the contract, including
// potentially the compiled programs. This fast path is implemented in
// TransactionExecutor::ExecuteCallFastPath.
//
// Whether this database has a contract in memory or not is a local property of the node, as this is
// just a cache, but the `GetLocalContractData` must return a LocalContractData& iff the contract
// exists in the underlying database. This is so that whether the fast path is taken is guaranteed
// to be the same on all nodes.
struct LocalContractDatabase {
  struct LocalContractData {
    // This is the account ID on the contract.
    AccountId contract_account_id;

    // This is a Cabinet handle to the contract code.
    ExecutionStagedContractHandle contract_code;

    // This is the compiled program, if it exists. Nodes do not need to agree on this, as
    // compilation is currently a local optimisation.
    std::unique_ptr<prism::LoadedProgramInterface> compiled_program;

    LocalContractData(const ExecutionContractHandle& contract_code)
    : contract_code{contract_code} {}
  };

  LocalContractDatabase(const ChainParameters& chain_parameters,
                        const WorldStateModifier& world_state, bool preallocate_memory = true,
                        bool disable_compilation = false)
  : chain_parameters{chain_parameters}
  , world_state{world_state}
  , disable_compilation{disable_compilation}
  , prism_program_storage{chain_parameters} {
    if (preallocate_memory) {
      contracts.reserve(kTargetNumLoadedContracts * 2);
    }

    if (!disable_compilation &&
        chain_parameters.local_parameters.prism_parameters.compiler_run_in_background) {
      // We are compiling contracts in the background. Create the background compiler task.
      compiler_task = std::make_unique<BackgroundTask<CompilerInput, CompilerOutput>>(
          "bg_compiler",
          chain_parameters.local_parameters.local_contract_database_max_inflight_compilation);
      compiler_task->Start([&](CompilerInput&& input) {
        return CompilerOutput{input.contract_address,
                              CompileContract(input.contract_address, input.contract_code)};
      });
    }
  }

  void CollectCompiledContracts() {
    if (!compiler_task) {
      // We are not compiling contracts in the background.
      return;
    }

    compiler_task->CollectOutputs([&](CompilerOutput&& output) {
      // Look up the contract.
      auto contract_it = contracts.find(output.contract_address);
      if (LIKELY(contract_it != contracts.end())) {
        contract_it->value->compiled_program = std::move(output.loaded_program);
      } else {
        // This contract may have been cleared since it requested a compilation.
        // Do nothing.
      }
      inflight_compilation.erase(HashableAddress{output.contract_address});
    });
  }

  void MaybeResetPrismProgramStorage() {
    if (UNLIKELY(should_clear_prism_storage)) {
      // Clear the program storage. This will invalidate existing prism program handlers.
      prism_program_storage.Clear();
      should_clear_prism_storage = false;
    }
  }

  // This is guaranteed to return the LocalContractData iff the contract already exists and has been
  // committed to the world state (not staged in Cabinet). This means it will give the same result
  // on all nodes that have the same underlying world state. This is true no matter when Tick is
  // called.
  FLATTEN FORCE_INLINE Optional<LocalContractData&> GetLocalContractData(const Address& address) {
    // Look up the contract.
    auto contract_it = contracts.find(address);
    if (LIKELY(contract_it != contracts.end())) {
      // We already have this contract loaded. Check if the compiled program handle is still
      // available.
      if (contract_it->value->compiled_program &&
          !contract_it->value->compiled_program->IsAvailable()) {
        contract_it->value->compiled_program.reset();
      }

      // And return the contract data.
      return *contract_it->value;
    } else {
      // We do not have this contract loaded. Load it.
      return LoadContract(address);
    }
  }

  void TransactionFinished() {
    if (contracts.size() >= kTargetNumLoadedContracts) {
      // We have too many contracts loaded. Remove them all, and any hot contracts will get
      // re-loaded. This is a very basic approximation of an LRU.
      //
      // Note that this will currently cause hot contracts to recompile.
      contracts.clear();
    }

    // Collect as many completed contract compilations as we can.
    CollectCompiledContracts();

    // And clear the prism program storage if needed.
    MaybeResetPrismProgramStorage();
  }

  // This is only used for testing purposes, and it will cause all contracts to be re-fetched.
  void ClearContractCache() {
    contracts.clear();
  }

private:
  // We aim to keep only this number of contracts loaded in memory, but we may go slightly over as
  // we only remove contracts after transactions finish.
  static constexpr std::size_t kTargetNumLoadedContracts = 64 * 1024;

  struct CompilerInput {
    Address contract_address;
    std::vector<std::uint8_t> contract_code;
  };

  struct CompilerOutput {
    Address contract_address;
    std::unique_ptr<prism::LoadedProgramInterface> loaded_program;
  };

  ChainParameters chain_parameters;
  const WorldStateModifier& world_state;
  bool disable_compilation = false;
  MassiveHashMap<HashableAddress, std::unique_ptr<LocalContractData>> contracts;
  UnorderedSet<HashableAddress> inflight_compilation;
  std::unique_ptr<BackgroundTask<CompilerInput, CompilerOutput>> compiler_task;
  prism::PrismProgramStorage prism_program_storage;
  bool should_clear_prism_storage = false;

  NO_INLINE Optional<LocalContractData&> LoadContract(const Address& address) {
    DEBUG_ASSERT(!contracts.count(address));

    if (UNLIKELY(PrecompileExecutor::IsPrecompile(address))) {
      // We cannot load pre-compiles into the local contract database.
      return std::nullopt;
    }

    // Load the contract account without modifying the cache.
    auto account = world_state.account_state.GetWithoutModifyingDatabase(address);
    if (UNLIKELY(!account)) {
      // The contract account does not exist.
      return std::nullopt;
    }

    if (UNLIKELY(!account->IsContract())) {
      // This account is not a contract.
      return std::nullopt;
    }

    if (UNLIKELY(account->contract_key == cabinet::Cabinet::ContractKey::Zero())) {
      // This contract has not been committed yet.
      return std::nullopt;
    }

    // Load the cabinet handle.
    auto contract_code_handle = world_state.GetContractHandle(account->contract_key);

    // Try to compile the contract.
    auto compiled_contract = TryCompileContract(address, *contract_code_handle);

    // Create the contract data.
    LocalContractData& contract_data =
        *contracts.insert(address, std::make_unique<LocalContractData>(contract_code_handle))
             ->value;
    contract_data.contract_account_id = account->account_id;
    contract_data.compiled_program = std::move(compiled_contract);
    return contract_data;
  }

  std::unique_ptr<prism::LoadedProgramInterface> TryCompileContract(const Address& contract_address,
                                                                    ByteSpanConst contract_code) {
    if (disable_compilation) {
      // We have been instructed to not use the compiler in this local contract database.
      return nullptr;
    }

    if (!chain_parameters.local_parameters.prism_parameters.compiler_run_in_background) {
      // Compile contract synchronously.
      return CompileContract(contract_address, contract_code);
    }

    // Try to enqueue contract compilation to the background task.
    if (inflight_compilation.contains(HashableAddress(contract_address))) {
      // This contract is currently being compiled. Skip.
      return nullptr;
    }

    // Try to enqueue contract compilation on a background thread.
    // TODO we should rework this task queue and prioritize compiling hot contracts instead.
    DEBUG_ASSERT(compiler_task);
    if (compiler_task->IsSpaceForInput()) {
      compiler_task->AddInput(
          CompilerInput{contract_address, {contract_code.begin(), contract_code.end()}});
      inflight_compilation.insert(HashableAddress(contract_address));
    }

    return nullptr;
  }

  std::unique_ptr<prism::LoadedProgramInterface> CompileContract(const Address& contract_address,
                                                                 ByteSpanConst contract_code) {
    if (!chain_parameters.local_parameters.prism_parameters.enable_compiler) {
      // We have been instructed not to compile any contracts.
      return nullptr;
    }

    if (chain_parameters.local_parameters.prism_parameters.compiler_use_clang) {
      return ClangCompileContract(contract_address, contract_code);
    } else {
      return PrismCompileContract(contract_address, contract_code);
    }
  }

  std::unique_ptr<prism::LoadedProgramInterface>
  ClangCompileContract(const Address& contract_address, ByteSpanConst contract_code) {
    // Create a location for the compiled file.
    std::string temp_file = std::filesystem::temp_directory_path() /
        (std::string{"clang_"} + std::to_string(RandomInteger<std::size_t>()) + "_program.so");
    spdlog::info("Compiling contract {} to {} with clang.", AddressToHexString(contract_address),
                 temp_file);

    prism::PrismCompiler compiler;
    bool result = compiler.ClangCompile(contract_code, temp_file);
    if (!result) {
      spdlog::warn("Failed to compile the contract at address {}",
                   AddressToHexString(contract_address));
      return nullptr;
    }
    spdlog::info("Successfully compiled contract at {}", AddressToHexString(contract_address));

    // Load the program.
    return std::make_unique<prism::DynamicLoadedProgram>(temp_file);
  }

  std::unique_ptr<prism::LoadedProgramInterface>
  PrismCompileContract(const Address& contract_address, ByteSpanConst contract_code) {
    spdlog::info("Compiling contract {} with Prism.", AddressToHexString(contract_address));

    prism::PrismCompiler compiler;
    auto result = compiler.NativeCompile(contract_code, prism_program_storage,
                                         chain_parameters.local_parameters.prism_parameters);
    if (!result) {
      spdlog::warn("Failed to compile the contract at address {}. Clearing Prism program storage.",
                   AddressToHexString(contract_address));
      // Compilation failed, meaning the program could not be written to the prism storage. Enqueue
      // a prism storage clearance.
      should_clear_prism_storage = true;
      return nullptr;
    }

    spdlog::info("Successfully compiled contract at {}", AddressToHexString(contract_address));

    return std::make_unique<prism::NativeLoadedProgram>(prism_program_storage, *result);
  }
};

}  // namespace somnia