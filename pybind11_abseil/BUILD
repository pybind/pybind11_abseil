# Pybind11 bindings for the Abseil C++ Common Libraries
load("@pybind11_bazel//:build_defs.bzl", "pybind_extension", "pybind_library")
load("@rules_cc//cc:cc_library.bzl", "cc_library")

alias(
    name = "license",
    actual = "//:license",
)

package(
    default_visibility = ["//visibility:public"],
)

pybind_library(
    name = "absl_casters",
    hdrs = ["absl_casters.h"],
    deps = [
        "@abseil-cpp//absl/cleanup",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/container:flat_hash_set",
        "@abseil-cpp//absl/container:node_hash_map",
        "@abseil-cpp//absl/container:node_hash_set",
        "@abseil-cpp//absl/strings",
        "@abseil-cpp//absl/strings:cord",
        "@abseil-cpp//absl/time",
        "@abseil-cpp//absl/types:optional",
        "@abseil-cpp//absl/types:span",
    ],
)

cc_library(
    name = "ok_status_singleton_lib",
    srcs = ["ok_status_singleton_lib.cc"],
    hdrs = ["ok_status_singleton_lib.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pybind11_abseil/native_status:api",
        "//pybind11_abseil/native_status:python_h",
        "@abseil-cpp//absl/base:no_destructor",
        "@abseil-cpp//absl/status",
        "@rules_python//python/cc:current_py_cc_headers",  # buildcleaner: keep
    ],
)

pybind_library(
    name = "ok_status_singleton_pyinit_google3",
    srcs = ["ok_status_singleton_pyinit_google3.cc"],
    visibility = ["//visibility:private"],
    deps = [
        ":ok_status_singleton_lib",
    ],
)

pybind_extension(
    name = "ok_status_singleton",
    srcs = ["ok_status_singleton_py_extension_stub.cc"],
    deps = [":ok_status_singleton_pyinit_google3"],
)

pybind_library(
    name = "no_throw_status",
    hdrs = ["no_throw_status.h"],
)

pybind_library(
    name = "status_not_ok_exception",
    hdrs = ["status_not_ok_exception.h"],
    deps = ["@abseil-cpp//absl/status"],
)

pybind_library(
    name = "check_status_module_imported",
    hdrs = ["check_status_module_imported.h"],
    visibility = ["//visibility:private"],
)

pybind_library(
    name = "status_caster",
    hdrs = ["status_caster.h"],
    deps = [
        ":check_status_module_imported",
        ":no_throw_status",
        ":ok_status_singleton_lib",
        ":status_not_ok_exception",
        "//pybind11_abseil/compat:status_from_py_exc",
        "//pybind11_abseil/native_status:api",
        "@abseil-cpp//absl/status",
    ],
)

pybind_library(
    name = "statusor_caster",
    hdrs = ["statusor_caster.h"],
    deps = [
        ":check_status_module_imported",
        ":no_throw_status",
        ":status_caster",
        "//pybind11_abseil/compat:status_from_py_exc",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/status:statusor",
    ],
)

pybind_library(
    name = "status_pyinit_google3",
    srcs = ["status_pyinit_google3.cc"],
    visibility = ["//visibility:private"],
    deps = [
        ":status_not_ok_exception",
        "//pybind11_abseil/native_status",
        "//pybind11_abseil/native_status:api",
    ],
    alwayslink = True,
)

pybind_extension(
    name = "status",
    srcs = ["status_py_extension_stub.cc"],
    deps = [
        ":status_pyinit_google3",
        "//pybind11_abseil/native_status:python_h",
    ],
)

pybind_library(
    name = "import_status_module",
    srcs = ["import_status_module.cc"],
    hdrs = ["import_status_module.h"],
    data = [":status"],
    deps = ["//pybind11_abseil/native_status:api"],
)

pybind_library(
    name = "status_casters",
    hdrs = ["status_casters.h"],
    deps = [
        ":import_status_module",
        ":status_caster",
        ":statusor_caster",
    ],
)
