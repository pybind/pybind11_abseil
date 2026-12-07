# native_status_api ============================================================

add_library(native_status_api INTERFACE)
add_library(pybind11_abseil::native_status_api ALIAS native_status_api)

target_include_directories(native_status_api
                           INTERFACE $<BUILD_INTERFACE:${TOP_LEVEL_DIR}>)

target_link_libraries(native_status_api INTERFACE absl::status Python3::Module)

# native_status ================================================================

add_library(native_status STATIC module.cc status_object.cc)

target_include_directories(native_status
                           PUBLIC $<BUILD_INTERFACE:${TOP_LEVEL_DIR}>)

target_link_libraries(
  native_status
  PUBLIC native_status_api
         absl::algorithm_container
         absl::inlined_vector
         absl::no_destructor
         absl::status
         absl::strings
         absl::cord)
