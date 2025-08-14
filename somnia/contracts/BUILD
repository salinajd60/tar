load("@aspect_rules_sol//sol:defs.bzl", "sol_binary")
load("//tools/build_rules:embed_binary.bzl", "embed_binary")

package(default_visibility = ["//visibility:public"])

sol_binary(
    name = "contracts_sol",
    srcs = [
        "SimpleToken.sol",
        "SomniaProtocolContracts.sol",
        "TestContract.sol",
        "TestERC721.sol",
        "TestToken.sol",
    ],
    combined_json = [
        "abi",
        "bin",
        "hashes",
        "bin-runtime",
    ],
    optimize = True,
    deps = [
        "@openzeppelin-contracts",
        "@somnia_protocol_contracts",
    ],
)

# This will embed the compiled contracts JSON into an object file, which is then included in
# the output binary and consumed in `contract_loader.cc`.
embed_binary(
    name = "contracts_json_embedded",
    src = ":contracts_sol",
    symbol_name = "contracts_json_embedded",
)

cc_library(
    name = "contracts",
    srcs = [
        "contract_loader.cc",
        ":contracts_json_embedded",
    ],
    hdrs = [
        "contract_loader.h",
    ],
    deps = [
        "//somnia/lib",
        "@glaze",
    ],
)

cc_library(
    name = "enshrined_contracts",
    hdrs = [
        "enshrined_contracts.h",
    ],
    deps = [
        "//somnia/lib",
    ],
)

cc_library(
    name = "wrappers",
    srcs = [
        "genesis_deploy_contract.cc",
        "node_committee.cc",
        "staking_contract.cc",
    ],
    hdrs = [
        "genesis_deploy_contract.h",
        "node_committee.h",
        "staking_contract.h",
    ],
    deps = [
        ":contracts",
        ":enshrined_contracts",
        "//somnia/execution",
        "//somnia/history",
        "//somnia/lib",
    ],
)

cc_test(
    name = "contracts_test",
    srcs = [
        "contract_loader_test.cc",
        "node_committee_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":contracts",
        ":wrappers",
        "//somnia/test",
        "//somnia/test:test_main",
    ],
)
