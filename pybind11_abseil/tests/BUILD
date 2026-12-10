# Tests and examples for pybind11_abseil.
load("@pybind11_bazel//:build_defs.bzl", "pybind_extension", "pybind_library")
load("@pypi//:requirements.bzl", "requirement")
load("@rules_python//python:py_library.bzl", "py_library")
load("@rules_python//python:py_test.bzl", "py_test")

package(default_applicable_licenses = ["//pybind11_abseil:license"])

licenses(["notice"])

pybind_extension(
    name = "native_status_api_test_ext",
    testonly = True,
    srcs = ["native_status_api_test_ext.cc"],
    deps = [
        "//pybind11_abseil/native_status:api",
        "//pybind11_abseil/native_status:python_h",
        "@abseil-cpp//absl/status",
    ],
)

py_test(
    name = "native_status_api_test",
    srcs = ["native_status_api_test.py"],
    data = [
        ":native_status_api_test_ext",
        "//pybind11_abseil:status",
    ],
    python_version = "PY3",
    deps = [requirement("absl_py")],
)

pybind_extension(
    name = "cpp_capsule_tools_testing",
    srcs = ["cpp_capsule_tools_testing.cc"],
    deps = [
        "//pybind11_abseil/cpp_capsule_tools:make_shared_ptr_capsule",
        "//pybind11_abseil/cpp_capsule_tools:raw_ptr_from_capsule",
        "//pybind11_abseil/cpp_capsule_tools:shared_ptr_from_capsule",
        "@abseil-cpp//absl/status:statusor",
    ],
)

py_test(
    name = "cpp_capsule_tools_testing_test",
    srcs = ["cpp_capsule_tools_testing_test.py"],
    data = [":cpp_capsule_tools_testing"],
    python_version = "PY3",
    deps = [requirement("absl_py")],
)

pybind_library(
    name = "status_testing_no_cpp_eh_lib",
    hdrs = ["status_testing_no_cpp_eh_lib.h"],
    deps = [
        "@abseil-cpp//absl/log:absl_check",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/status:statusor",
    ],
)

pybind_extension(
    name = "status_testing_no_cpp_eh_pybind",
    srcs = ["status_testing_no_cpp_eh_pybind.cc"],
    deps = [
        ":status_testing_no_cpp_eh_lib",
        "//pybind11_abseil:import_status_module",
        "//pybind11_abseil:status_caster",
        "//pybind11_abseil:statusor_caster",
    ],
)

py_library(
    name = "status_testing_no_cpp_eh_test_lib",
    srcs = ["status_testing_no_cpp_eh_test_lib.py"],
    data = ["//pybind11_abseil:status"],
    deps = [requirement("absl_py")],
)

py_test(
    name = "status_testing_no_cpp_eh_test",
    srcs = ["status_testing_no_cpp_eh_test.py"],
    data = [":status_testing_no_cpp_eh_pybind"],
    python_version = "PY3",
    deps = [":status_testing_no_cpp_eh_test_lib"],
)

pybind_extension(
    name = "absl_example",
    srcs = ["absl_example.cc"],
    deps = [
        "//pybind11_abseil:absl_casters",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/container:flat_hash_set",
        "@abseil-cpp//absl/strings",
        "@abseil-cpp//absl/time",
        "@abseil-cpp//absl/types:optional",
        "@abseil-cpp//absl/types:span",
    ],
)

py_test(
    name = "absl_test",
    srcs = ["absl_test.py"],
    data = [":absl_example"],
    python_version = "PY3",
    deps = [
        requirement("absl_py"),
        requirement("numpy"),
    ],
)

py_test(
    name = "ok_status_singleton_test",
    srcs = ["ok_status_singleton_test.py"],
    data = ["//pybind11_abseil:ok_status_singleton"],
    python_version = "PY3",
    deps = [requirement("absl_py")],
)

pybind_extension(
    name = "missing_import",
    srcs = ["missing_import.cc"],
    copts = ["-UNDEBUG"],
    deps = [
        "//pybind11_abseil:status_casters",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/status:statusor",
    ],
)

py_test(
    name = "missing_import_test",
    srcs = ["missing_import_test.py"],
    data = [":missing_import"],
    python_version = "PY3",
)

py_test(
    name = "status_test",
    srcs = ["status_test.py"],
    data = ["//pybind11_abseil:status"],
    python_version = "PY3",
    deps = [requirement("absl_py")],
)

pybind_extension(
    name = "status_example",
    testonly = True,
    srcs = ["status_example.cc"],
    deps = [
        "//pybind11_abseil:status_casters",
        "@abseil-cpp//absl/memory",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/status:statusor",
    ],
)

py_test(
    name = "status_example_test",
    srcs = ["status_example_test.py"],
    data = [
        ":status_example",
        "//pybind11_abseil:status",
    ],
    python_version = "PY3",
    deps = [requirement("absl_py")],
)
