# Pybind11-free versioned C API headers for absl::Status.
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
