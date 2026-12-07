# Pybind11-free native CPython bindings and versioned API for absl::Status.
load("@rules_cc//cc:cc_library.bzl", "cc_library")

package(
    default_visibility = ["//visibility:private"],
)

licenses(["notice"])

cc_library(
    name = "python_h",
    hdrs = ["python_h.h"],
    include_prefix = "pybind11_abseil/native_status",
    visibility = ["//visibility:public"],
    deps = [
        "@rules_python//python/cc:current_py_cc_headers",  # buildcleaner: keep
    ],
)

cc_library(
    name = "api",
    hdrs = ["api.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":python_h",
        "@abseil-cpp//absl/status",
        "@rules_python//python/cc:current_py_cc_headers",  # buildcleaner: keep
    ],
)

cc_library(
    name = "internal",
    hdrs = ["internal.h"],
    visibility = ["//visibility:private"],
    deps = [
        ":python_h",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/strings:string_view",
        "@rules_python//python/cc:current_py_cc_headers",  # buildcleaner: keep
    ],
)

cc_library(
    name = "native_status",
    srcs = [
        "module.cc",
        "status_object.cc",
    ],
    hdrs = ["module.h"],
    visibility = [
        "//pybind11_abseil:__pkg__",
        "//pybind11_abseil/tests:__pkg__",
    ],
    deps = [
        ":api",
        ":internal",
        ":python_h",
        "@abseil-cpp//absl/algorithm:container",
        "@abseil-cpp//absl/base:no_destructor",
        "@abseil-cpp//absl/container:inlined_vector",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/strings",
        "@abseil-cpp//absl/strings:cord",
        "@abseil-cpp//absl/strings:string_view",
        "@rules_python//python/cc:current_py_cc_headers",  # buildcleaner: keep
    ],
)
