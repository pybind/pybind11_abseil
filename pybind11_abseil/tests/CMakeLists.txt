# cpp_capsule_tools_testing ====================================================

pybind11_add_module(cpp_capsule_tools_testing MODULE
                    cpp_capsule_tools_testing.cc)
pybind11_abseil_build_tree_module(cpp_capsule_tools_testing)

target_link_libraries(
  cpp_capsule_tools_testing PUBLIC make_shared_ptr_capsule raw_ptr_from_capsule
                                   shared_ptr_from_capsule absl::statusor)
# cpp_capsule_tools_testing_test ===============================================

if(NOT DEFINED Python_EXECUTABLE)
  if(NOT DEFINED PYBIND11_PYTHON_EXECUTABLE_LAST)
    set(Python_EXECUTABLE ${PYTHON_EXECUTABLE})
  else()
    set(Python_EXECUTABLE ${PYBIND11_PYTHON_EXECUTABLE_LAST})
  endif()
endif()

add_test(
  NAME cpp_capsule_tools_testing_test
  COMMAND
    ${CMAKE_COMMAND} -E env PYTHONPATH=${CMAKE_BINARY_DIR} ${Python_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/cpp_capsule_tools_testing_test.py
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# absl_example =================================================================

pybind11_add_module(absl_example MODULE absl_example.cc)
pybind11_abseil_build_tree_module(absl_example)

target_link_libraries(
  absl_example
  PRIVATE absl_casters
          absl::btree
          absl::flat_hash_set
          absl::strings
          absl::time
          absl::optional
          absl::span)

# absl_test ====================================================================

add_test(
  NAME absl_test
  COMMAND ${CMAKE_COMMAND} -E env PYTHONPATH=${CMAKE_BINARY_DIR}
          ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/absl_test.py
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# ok_status_singleton_test =====================================================

add_test(
  NAME ok_status_singleton_test
  COMMAND
    ${CMAKE_COMMAND} -E env PYTHONPATH=${CMAKE_BINARY_DIR} ${Python_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/ok_status_singleton_test.py
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# missing_import ===============================================================

pybind11_add_module(missing_import MODULE missing_import.cc)
pybind11_abseil_build_tree_module(missing_import)

target_compile_options(missing_import PUBLIC -UNDEBUG)

target_link_libraries(missing_import PRIVATE status_casters absl::status
                                             absl::statusor)

# missing_import_test ==========================================================

add_test(
  NAME missing_import_test
  COMMAND
    ${CMAKE_COMMAND} -E env PYTHONPATH=${CMAKE_BINARY_DIR} ${Python_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/missing_import_test.py
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# status_test ==================================================================

add_test(
  NAME status_test
  COMMAND ${CMAKE_COMMAND} -E env PYTHONPATH=${CMAKE_BINARY_DIR}
          ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/status_test.py
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# status_example ===============================================================

pybind11_add_module(status_example MODULE status_example.cc)
pybind11_abseil_build_tree_module(status_example)

target_link_libraries(status_example PRIVATE status_casters absl::status
                                             absl::statusor)
# status_example_test ==========================================================

add_test(
  NAME status_example_test
  COMMAND
    ${CMAKE_COMMAND} -E env PYTHONPATH=${CMAKE_BINARY_DIR} ${Python_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/status_example_test.py
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# native_status_api_test_ext ===================================================

pybind11_add_module(native_status_api_test_ext MODULE
                    native_status_api_test_ext.cc)
pybind11_abseil_build_tree_module(native_status_api_test_ext)

target_link_libraries(native_status_api_test_ext PRIVATE native_status_api
                                                         absl::status)

# native_status_api_test =======================================================

add_test(
  NAME native_status_api_test
  COMMAND
    ${CMAKE_COMMAND} -E env PYTHONPATH=${CMAKE_BINARY_DIR} ${Python_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/native_status_api_test.py
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# OMITTED (help appreciated): status_testing_no_cpp_eh_test
