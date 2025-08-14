load("@aspect_rules_sol//sol:defs.bzl", "sol_sources")

package(default_visibility = ["//visibility:public"])

sol_sources(
    name = "somnia_protocol_contracts",
    srcs = glob(["**/*.sol"]),
    remappings = {"@somnia_protocol_contracts/": "./external/somnia_protocol_contracts/"},
)
