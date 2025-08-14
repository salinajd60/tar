#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_byzantine_test/pbft_checkpoint_byzantine.h"
#include "somnia/pbft/pbft_byzantine_test/pbft_request_sender_byzantine.h"
#include "somnia/pbft/pbft_byzantine_test/pbft_round_byzantine.h"
#include "somnia/pbft/pbft_byzantine_test/pbft_view_byzantine.h"
#include "somnia/pbft/pbft_node_manager_factory.h"

namespace somnia {
namespace pbft {
namespace byzantine_test {

// This file implements various byzantine configurations of indicidual PBFT node state managers,
// each instantiated with its own template. This allows us to possibly parameterise the behaviour of
// each byzantinte implementation in test harnesses.

// First we define the following test configuration templates for each PBFT state manager class.
// These templates must be instantiated with a type that inherits from its respective base state
// manager class.
template <typename T>
struct TestPbftRoundConfiguration : public BasePbftRoundManagerConfiguration {
  static_assert(std::is_convertible<T*, PbftRoundManager*>::value,
                "T must inherit from PbftRoundManager");

  // T must define an internal struct `TestParameter`, which is passed in its constructor.
  TestPbftRoundConfiguration(T::TestParameters in_test_parameters)
  : test_parameters{in_test_parameters} {}
  virtual std::unique_ptr<PbftRoundManager> Create(PbftNodeContext& parameters) override {
    return std::make_unique<T>(parameters, test_parameters);
  }

  T::TestParameters test_parameters;
};

template <typename T>
struct TestPbftViewConfiguration : public BasePbftViewManagerConfiguration {
  static_assert(std::is_convertible<T*, PbftViewManager*>::value,
                "T must inherit from PbftViewManager");

  // T must define an internal struct `TestParameter`, which is passed in its constructor.
  TestPbftViewConfiguration(T::TestParameters in_test_parameters)
  : test_parameters{in_test_parameters} {}
  virtual std::unique_ptr<PbftViewManager> Create(PbftNodeContext& context) override {
    return std::make_unique<T>(context, test_parameters);
  }

  T::TestParameters test_parameters;
};

template <typename T>
struct TestPbftCheckpointConfiguration : public BasePbftCheckpointManagerConfiguration {
  static_assert(std::is_convertible<T*, PbftCheckpointManager*>::value,
                "T must inherit from PbftCheckpointManager");

  // T must define an internal struct `TestParameter`, which is passed in its constructor.
  TestPbftCheckpointConfiguration(T::TestParameters in_test_parameters)
  : test_parameters{in_test_parameters} {}
  virtual std::unique_ptr<PbftCheckpointManager> Create(PbftNodeContext& context) override {
    return std::make_unique<T>(context, test_parameters);
  }

  T::TestParameters test_parameters;
};

template <typename T>
struct TestPbftRequestSenderConfiguration : public BasePbftRequestSenderConfiguration {
  static_assert(std::is_convertible<T*, PbftRequestSender*>::value,
                "T must inherit from PbftRequestSender");

  // T must define an internal struct `TestParameter`, which is passed in its constructor.
  TestPbftRequestSenderConfiguration(T::TestParameters in_test_parameters)
  : test_parameters{in_test_parameters} {}
  virtual std::unique_ptr<PbftRequestSender> Create(PbftNodeContext& context) override {
    return std::make_unique<T>(context, test_parameters);
  }

  T::TestParameters test_parameters;
};

// Instantiate each byzantine implementation to its respective test configuration template and
// group them into variants.
using RoundByzantineConfig =
    std::variant<BasePbftRoundManagerConfiguration,
                 TestPbftRoundConfiguration<PbftRoundManagerSilent>,
                 TestPbftRoundConfiguration<PbftRoundManagerCustomKey>,
                 TestPbftRoundConfiguration<PbftRoundManagerRandom>,
                 TestPbftRoundConfiguration<PbftRoundManagerConflictingPrePrepare>,
                 TestPbftRoundConfiguration<PbftRoundManagerWithManyKeysSelfAgreeing>>;

using ViewByzantineConfig =
    std::variant<BasePbftViewManagerConfiguration, TestPbftViewConfiguration<PbftViewManagerSilent>,
                 TestPbftViewConfiguration<PbftViewManagerCustomKey>,
                 TestPbftViewConfiguration<PbftViewManagerRandom>>;

using CheckpointByzantineConfig =
    std::variant<BasePbftCheckpointManagerConfiguration,
                 TestPbftCheckpointConfiguration<PbftCheckpointManagerSilent>,
                 TestPbftCheckpointConfiguration<PbftCheckpointManagerCustomKey>>;

using RequestSenderByzantineConfig =
    std::variant<BasePbftRequestSenderConfiguration,
                 TestPbftRequestSenderConfiguration<PbftRequestSenderSilent>,
                 TestPbftRequestSenderConfiguration<PbftRequestSenderCustomKey>>;

// The PbftByzantineConfiguration is used to construct an approriately configured
// `PbftManagerFactory` to be passed into a `PBFTNode` in order to emulate byzantine behaviour.
struct PbftByzantineConfiguration {
  PbftByzantineConfiguration& WithRoundConfig(RoundByzantineConfig config) {
    round_config = config;
    return *this;
  }

  PbftByzantineConfiguration& WithViewConfig(ViewByzantineConfig config) {
    view_config = config;
    return *this;
  }

  PbftByzantineConfiguration& WithCheckpointConfig(CheckpointByzantineConfig config) {
    checkpoint_config = config;
    return *this;
  }

  PbftByzantineConfiguration& WithRequestSenderConfig(RequestSenderByzantineConfig config) {
    request_sender_config = config;
    return *this;
  }

  PbftManagerFactory MakeFactory() const {
    // Create a default PbftManagerFactory.
    PbftManagerFactory factory{};

    // Then configure each state manager type with our settings.

    // Note that `decltype` on variant matches below means we are constructing instances of the
    // child test configuration classes, instead of the base configuration.
    Match(round_config, [&](auto config) {
      factory.WithRoundConfig(std::make_unique<decltype(config)>(config));
    });
    Match(view_config,
          [&](auto config) { factory.WithViewConfig(std::make_unique<decltype(config)>(config)); });
    Match(checkpoint_config, [&](auto config) {
      factory.WithCheckpointConfig(std::make_unique<decltype(config)>(config));
    });
    Match(request_sender_config, [&](auto config) {
      factory.WithRequestSenderConfig(std::make_unique<decltype(config)>(config));
    });
    return factory;
  }

private:
  RoundByzantineConfig round_config = BasePbftRoundManagerConfiguration{};
  ViewByzantineConfig view_config = BasePbftViewManagerConfiguration{};
  CheckpointByzantineConfig checkpoint_config = BasePbftCheckpointManagerConfiguration{};
  RequestSenderByzantineConfig request_sender_config = BasePbftRequestSenderConfiguration{};

  Optional<PbftNodeContext> node_context;
};

}  // namespace byzantine_test
}  // namespace pbft
}  // namespace somnia
