# native_status_api ============================================================

add_library(native_status_api INTERFACE)
add_library(pybind11_abseil::native_status_api ALIAS native_status_api)

target_include_directories(native_status_api
                           INTERFACE $<BUILD_INTERFACE:${TOP_LEVEL_DIR}>)

target_link_libraries(native_status_api INTERFACE absl::status Python3::Module)
