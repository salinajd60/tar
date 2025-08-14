#pragma once

#include "somnia/cabinet/parameters.h"
#include "somnia/ice/parameters.h"

namespace somnia {

// This enum defines all "versions" of the execution chain state snapshot serialised format over all
// hard forks. This is used to keep the Smash serialised format bytewise compatible with old
// versions when replaying the chain.
enum class ExecutionChainStateSnapshotVersion { GENESIS, DYNAMIC_GAS };

struct WorldStateVersionedParameters {
  ice::IceVersionedParameters singleton_state_parameters;
  ice::IceVersionedParameters account_state_parameters;
  ice::IceVersionedParameters contract_storage_parameters;
  ice::IceVersionedParameters bls_link_state_parameters;
  ice::IceVersionedParameters bls_used_key_state_parameters;

  template <typename Func>
  void ForEachParameters(Func&& func) {
    func(singleton_state_parameters);
    func(account_state_parameters);
    func(contract_storage_parameters);
    func(bls_link_state_parameters);
    func(bls_used_key_state_parameters);
  }

  bool operator==(const WorldStateVersionedParameters&) const = default;
};

struct WorldStateProtocolParameters {
  ice::IceProtocolParameters singleton_state_parameters =
      ice::IceProtocolParameters::IceProtocolParametersWithNumInMemoryElements(1);
  ice::IceProtocolParameters account_state_parameters;
  ice::IceProtocolParameters contract_storage_parameters;
  ice::IceProtocolParameters bls_link_state_parameters;
  ice::IceProtocolParameters bls_used_key_state_parameters;

  template <typename Func>
  void ForEachParameters(Func&& func) {
    func(singleton_state_parameters);
    func(account_state_parameters);
    func(contract_storage_parameters);
    func(bls_link_state_parameters);
    func(bls_used_key_state_parameters);
  }
};

struct WorldStateLocalParameters {
  ice::IceLocalParameters singleton_state_parameters =
      ice::IceLocalParameters::IceLocalParametersWithName("execution_singleton_state");
  ice::IceLocalParameters account_state_parameters =
      ice::IceLocalParameters::IceLocalParametersWithName("execution_account_state");
  ice::IceLocalParameters contract_storage_parameters =
      ice::IceLocalParameters::IceLocalParametersWithName("contract_storage");
  ice::IceLocalParameters bls_link_state_parameters =
      ice::IceLocalParameters::IceLocalParametersWithName("bls_link_state");
  ice::IceLocalParameters bls_used_key_state_parameters =
      ice::IceLocalParameters::IceLocalParametersWithName("bls_used_key_state");

  cabinet::CabinetParameters cabinet_parameters;

  template <typename Func>
  void ForEachParameters(Func&& func) {
    func(singleton_state_parameters);
    func(account_state_parameters);
    func(contract_storage_parameters);
    func(bls_link_state_parameters);
    func(bls_used_key_state_parameters);
  }
};

struct WorldStateParameters {
  WorldStateProtocolParameters protocol;
  WorldStateLocalParameters local;

  ice::IceParameters GetSingletonStateParameters() {
    return {protocol.singleton_state_parameters, local.singleton_state_parameters};
  }
  ice::IceParameters GetAccountStateParameters() {
    return {protocol.account_state_parameters, local.account_state_parameters};
  }
  ice::IceParameters GetContractStorageParameters() {
    return {protocol.contract_storage_parameters, local.contract_storage_parameters};
  }
  ice::IceParameters GetBlsLinkStateParameters() {
    return {protocol.bls_link_state_parameters, local.bls_link_state_parameters};
  }
  ice::IceParameters GetBlsUsedKeyStateParameters() {
    return {protocol.bls_used_key_state_parameters, local.bls_used_key_state_parameters};
  }
};

}  // namespace somnia