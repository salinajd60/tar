load("@rules_cc//cc:defs.bzl", "cc_library")

package(default_visibility = ["//visibility:public"])

cc_library(
    name = "libuv",
    srcs = glob(
        [
            "src/*.c",
        ],
        exclude = [
            "src/unix/aix-common.c",
            "src/unix/aix.c",
            "src/unix/darwin*",
            "src/unix/bsd*",
            "src/unix/freebsd*",
            "src/unix/bsd-ifaddrs.c",
            "src/unix/darwin.c",
            "src/unix/fsevents.c",
            "src/unix/kqueue.c",
            "src/unix/darwin-proctitle.c",
            "src/unix/proctitle.c",
            "src/unix/hurd.c",
            "src/unix/haiku.c",
        ],
    ) + [
        "src/unix/async.c",
        # "src/unix/atomic-ops.h",
        "src/unix/core.c",
        "src/unix/dl.c",
        "src/unix/fs.c",
        "src/unix/getaddrinfo.c",
        "src/unix/getnameinfo.c",
        "src/unix/internal.h",
        "src/unix/loop.c",
        "src/unix/loop-watcher.c",
        "src/unix/pipe.c",
        "src/unix/poll.c",
        "src/unix/process.c",
        "src/unix/signal.c",
        # "src/unix/spinlock.h",
        "src/unix/stream.c",
        "src/unix/tcp.c",
        "src/unix/thread.c",
        "src/unix/tty.c",
        "src/unix/linux.c",
        # "src/unix/linux-core.c",
        #"src/unix/linux-inotify.c",
        #"src/unix/linux-syscalls.c",
        # "src/unix/linux-syscalls.h",
        "src/unix/procfs-exepath.c",
        "src/unix/proctitle.c",
        "src/unix/sysinfo-loadavg.c",
        "src/unix/sysinfo-memory.c",
        "src/unix/udp.c",
    ],
    hdrs = glob(
        [
            "include/**/*.h",
            "src/unix/**/*.h",
            "src/*.h",
        ],
    ),
    defines = ["_GNU_SOURCE"],
    includes = [
        "include",
        "src",
        "src/unix",
    ],
    visibility = [
        "//visibility:public",
    ],
)
