#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_checkpoint_manager.h"
#include "somnia/pbft/pbft_node_context.h"
#include "somnia/pbft/pbft_request_sender.h"
#include "somnia/pbft/pbft_round_manager.h"
#include "somnia/pbft/pbft_view_manager.h"

namespace somnia {
namespace pbft {

// A templated configuration type that can be used by `PbftManagerFactory` to produce an instance of
// the instantiated PBFT state manager type.

// It is a requirement of this factory pattern that a PBFT node manager is constructible from a
// PbftNodeContext&.
template <typename T>
struct BasePbftManagerConfiguration {
  virtual std::unique_ptr<T> Create(PbftNodeContext& context) {
    return std::make_unique<T>(context);
  }

  virtual ~BasePbftManagerConfiguration() = default;
};

// Instantiate configuration types with the default implementations of PBFT state managers types.
using BasePbftRoundManagerConfiguration = BasePbftManagerConfiguration<PbftRoundManager>;
using BasePbftViewManagerConfiguration = BasePbftManagerConfiguration<PbftViewManager>;
using BasePbftCheckpointManagerConfiguration = BasePbftManagerConfiguration<PbftCheckpointManager>;
using BasePbftRequestSenderConfiguration = BasePbftManagerConfiguration<PbftRequestSender>;

// The PbftManagerFactory is used to produce instances of PBFT node state managers given some
// configuration. The factory must first be initialised with a PbftNodeContext before it can produce
// any state managers.
struct PbftManagerFactory {
  void InitialiseForNode(PbftNodeContext in_node_context) {
    RELEASE_ASSERT(!node_context.has_value());
    node_context.emplace(std::move(in_node_context));
  }

  // Functions to override individual PBFT state manager configurations.
  PbftManagerFactory&
  WithRoundConfig(std::unique_ptr<BasePbftRoundManagerConfiguration> in_round_config) {
    round_config = std::move(in_round_config);
    return *this;
  }

  PbftManagerFactory& WithViewConfig(std::unique_ptr<BasePbftViewManagerConfiguration> new_config) {
    view_config = std::move(new_config);
    return *this;
  }

  PbftManagerFactory&
  WithCheckpointConfig(std::unique_ptr<BasePbftCheckpointManagerConfiguration> new_config) {
    checkpoint_config = std::move(new_config);
    return *this;
  }

  PbftManagerFactory&
  WithRequestSenderConfig(std::unique_ptr<BasePbftRequestSenderConfiguration> new_config) {
    request_sender_config = std::move(new_config);
    return *this;
  }

  // Functions to create instances of individual PBFT state manager types.
  std::unique_ptr<PbftRoundManager> CreateRoundManager() {
    RELEASE_ASSERT(node_context.has_value());
    return round_config->Create(*node_context);
  }
  std::unique_ptr<PbftViewManager> CreateViewManager() {
    RELEASE_ASSERT(node_context.has_value());
    return view_config->Create(*node_context);
  }
  std::unique_ptr<PbftCheckpointManager> CreateCheckpointManager() {
    RELEASE_ASSERT(node_context.has_value());
    return checkpoint_config->Create(*node_context);
  }
  std::unique_ptr<PbftRequestSender> CreateRequestSender() {
    RELEASE_ASSERT(node_context.has_value());
    return request_sender_config->Create(*node_context);
  }

private:
  std::unique_ptr<BasePbftRoundManagerConfiguration> round_config =
      std::make_unique<BasePbftRoundManagerConfiguration>();
  std::unique_ptr<BasePbftViewManagerConfiguration> view_config =
      std::make_unique<BasePbftViewManagerConfiguration>();
  std::unique_ptr<BasePbftCheckpointManagerConfiguration> checkpoint_config =
      std::make_unique<BasePbftCheckpointManagerConfiguration>();
  std::unique_ptr<BasePbftRequestSenderConfiguration> request_sender_config =
      std::make_unique<BasePbftRequestSenderConfiguration>();

  Optional<PbftNodeContext> node_context;
};

}  // namespace pbft
}  // namespace somnia
