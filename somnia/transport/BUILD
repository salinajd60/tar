package(default_visibility = ["//visibility:public"])

cc_library(
    name = "transport",
    srcs = [
        "http_parser.cc",
        "http_server.cc",
        "metrics_server.cc",
        "peer_network.cc",
        "websocket_client.cc",
        "websocket_serialisation.cc",
        "websocket_server.cc",
    ],
    hdrs = [
        "http_client.h",
        "http_parser.h",
        "http_server.h",
        "metrics_server.h",
        "peer_network.h",
        "peer_network_parameters.h",
        "peer_network_transport_interface.h",
        "server_connection_tracker.h",
        "server_connection_tracker_parameters.h",
        "websocket_client.h",
        "websocket_serialisation.h",
        "websocket_server.h",
    ],
    deps = [
        "//somnia/crypto",
        "//somnia/event_loop",
        "//somnia/lib",
        "@llhttp",
    ],
)

cc_test(
    name = "tcp_test",
    srcs = [
        "tcp_test.cc",
    ],
    linkstatic = True,
    tags = ["exclusive"],
    deps = [
        ":transport",
        "//somnia/test:test_main",
    ],
)

cc_test(
    name = "websocket_test",
    srcs = [
        "websocket_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":transport",
        "//somnia/test:test_main",
    ],
)

cc_test(
    name = "http_test",
    srcs = [
        "http_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":transport",
        "//somnia/test:test_main",
    ],
)
