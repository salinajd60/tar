// You can use any Somnia headers accessible from the default target //somnia. You
// can change this target with the flags below.
//
// * "-bazel_target=//somnia". This sets the Bazel target whose headers and
//   command line arguments will be injected in. This defaults to //somnia.
//
// * "-bazel_config=release". This is the Bazel config whose CLI args will
//   be used. This defaults to release.

#include "somnia/lib/common.h"
#include "somnia/smash/smash.h"

using namespace somnia;

struct Test {
    Hash hash = ZeroHash();

    auto CollectProperties() const {
        return smash::Properties(hash);
    }
};

ByteSpanConst test(const Test& test) {
    return smash::SerialiseToBuffer(test);
}