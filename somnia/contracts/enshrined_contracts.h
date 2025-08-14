#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"

namespace somnia {

struct EnshrinedContracts {
  // These are the addresses which each contract ends up deployed to, assuming they are deployed
  // with `RunGenesisDeployment`.
  inline static Address kGenesisDeployerContract =
      HexToArray<Address>("0x3cdc65be0737acca4e39e3118fcafae9a1d570f8");
  inline static Address kNodeCommitteeAddress =
      HexToArray<Address>("0x7b8b1bb68c6f0e29f3addcb45a6c0bb8e8e331c7");
  inline static Address kStakingContractAddress =
      HexToArray<Address>("0xbe367d410d96e1caef68c0632251072cdf1b8250");
};

}  // namespace somnia