# Check the inventory guard itself with accepted and deliberately rejected packages.
add_test(NAME sdk.package_inventory COMMAND "${CMAKE_COMMAND}"
    "-DTEST_BUILD=${CMAKE_CURRENT_BINARY_DIR}" "-DTOOL=$<TARGET_FILE:ribosome>"
    "-DSUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/package_inventory_test.cmake")
set_tests_properties(sdk.package_inventory PROPERTIES TIMEOUT 20)

# The consumer manually supplies no component include directories.
vinc_add_module_plugin(sdk_module_helper module_helper.cpp)
target_link_libraries(sdk_module_helper PRIVATE vinc::sdk)
add_executable(sdk_consumer_tests consumer.cpp)
target_link_libraries(sdk_consumer_tests PRIVATE vinc::sdk)
add_dependencies(sdk_consumer_tests sdk_module_helper vinc_test_host)
add_test(NAME sdk.consumer COMMAND sdk_consumer_tests "$<TARGET_FILE:sdk_module_helper>"
    "$<TARGET_FILE:vinc_test_host>")
# This public consumer uses the default central name, like the real Vinc app.
# Do not overlap it with Shell integration tests that own that instance lock.
set_tests_properties(sdk.consumer PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)

# Each supported public header must also compile as a translation unit's first include.
set(public_headers
    vinc/error.hpp
    vinc/common_error.hpp
    vinc/contract.hpp
    vinc/error_catalog.hpp
    vinc/result.hpp
    vinc/time.hpp
    vinc/config.hpp
    vinc/module/base_module.hpp
    vinc/module/command_reply.hpp
    vinc/module/pump_options.hpp
    vinc/log/log.hpp
    vinc/log/types.hpp
    vinc/log/error.hpp
    vinc/param/params.hpp
    vinc/param/types.hpp
    vinc/param/error.hpp
    vinc/rpc/client.hpp
    vinc/rpc/messages.hpp
    vinc/rpc/rpc_client.hpp
    vinc/rpc/types.hpp
    vinc/rpc/error.hpp
    vinc/module/context.hpp
    vinc/module/error.hpp
    vinc/module/mid.hpp
    vinc/module/health.hpp
    vinc/module/module_info.hpp
    vinc/module/contract_report.hpp
    vinc/module/host/module_manager.hpp
    vinc/message/base_message.hpp
    vinc/message/error.hpp
    vinc/message/storage.hpp
    vinc/message/generated.hpp
    vinc/message_bus/message_bus.hpp
    vinc/message_bus/error.hpp
    vinc/control/channel.hpp
    vinc/control/error.hpp
    vinc/control/protocol.hpp
    vinc/output_hub/output_hub.hpp
    vinc/output_hub/error.hpp
    vinc/output_hub/text_renderer.hpp
    vinc/shell/error.hpp
    vinc/shell/socket_shell_options.hpp
    vinc/concurrency/interprocess_mutex.hpp
    vinc/concurrency/error.hpp
    vinc/osal/path.hpp
    vinc/osal/dynamic_library.hpp
    vinc/osal/file_lock.hpp
    vinc/osal/error.hpp
    vinc/osal/pipe.hpp
    vinc/osal/process.hpp
    vinc/osal/process_pipe.hpp
    vinc/osal/random.hpp
    vinc/osal/shared_atomic.hpp
    vinc/osal/shared_memory.hpp
    vinc/osal/multicast_socket.hpp
    vinc/osal/socket.hpp
    vinc/osal/socket_address.hpp
    vinc/osal/socket_poller.hpp
    vinc/osal/terminal.hpp
    vinc/vinc.hpp
)
set(header_sources)
foreach(header IN LISTS public_headers)
    string(REPLACE "/" "_" name "${header}")
    set(source "${CMAKE_CURRENT_BINARY_DIR}/headers/${name}.cpp")
    file(GENERATE OUTPUT "${source}" CONTENT "#include <${header}>\n")
    list(APPEND header_sources "${source}")
endforeach()
add_library(sdk_header_smoke OBJECT ${header_sources} public_boundary.cpp)
target_link_libraries(sdk_header_smoke PRIVATE vinc::sdk)

# Exercise add_subdirectory from a real parent, rather than inheriting this
# directory's include paths, compiler options or resource deployment location.
add_test(NAME sdk.external_consumer COMMAND "${CMAKE_COMMAND}"
    "-DVINC_SOURCE_DIR=${VINC_REPOSITORY_ROOT}"
    "-DTEST_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/external_consumer"
    "-DGENERATOR=${CMAKE_GENERATOR}"
    "-DCOMPILER=${CMAKE_CXX_COMPILER}"
    "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
    "-DCONFIG=$<CONFIG>"
    -P "${VINC_REPOSITORY_ROOT}/tests/sdk_consumer/verify.cmake")
# Full UI composition and repeated schema/script rebuilds are part of this suite.
set_tests_properties(sdk.external_consumer PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE)

add_test(NAME sdk.license_inventory COMMAND "${CMAKE_COMMAND}"
    "-DVINC_SOURCE_DIR=${VINC_REPOSITORY_ROOT}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/license_inventory.cmake")
set_tests_properties(sdk.license_inventory PROPERTIES TIMEOUT 15)

include("${VINC_REPOSITORY_ROOT}/src/vinc/common/cmake/VincPythonRequirements.cmake")
vinc_find_python(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME sdk.msvc_link COMMAND "${Python3_EXECUTABLE}" -B
        "${VINC_REPOSITORY_ROOT}/src/vinc/common/tests/test_msvc_link.py" -v)
    set_tests_properties(sdk.msvc_link PROPERTIES TIMEOUT 30)
    add_test(NAME sdk.owned_files COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_app_deploy.py" -v)
    set_tests_properties(sdk.owned_files PROPERTIES TIMEOUT 90)
    add_test(NAME sdk.python_module_registration COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/python_module_registration.py")
    set_tests_properties(sdk.python_module_registration PROPERTIES TIMEOUT 180)
    add_test(NAME sdk.configuration COMMAND "${Python3_EXECUTABLE}" -B
        "${VINC_REPOSITORY_ROOT}/tools/configure/tests/test_configuration.py")
    set_tests_properties(sdk.configuration PROPERTIES TIMEOUT 60)
    add_test(NAME sdk.python_selection COMMAND "${Python3_EXECUTABLE}" -B
        "${VINC_REPOSITORY_ROOT}/tools/configure/tests/test_python_selection.py")
    set_tests_properties(sdk.python_selection PROPERTIES TIMEOUT 120)
    add_test(NAME sdk.app_selection COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/app_selection.py"
        --cmake "${CMAKE_COMMAND}" --compiler "${CMAKE_CXX_COMPILER}"
        --generator "${CMAKE_GENERATOR}" --make-program "${CMAKE_MAKE_PROGRAM}"
        --config "$<CONFIG>" --work "${CMAKE_CURRENT_BINARY_DIR}/app-selection-test")
    set_tests_properties(sdk.app_selection PROPERTIES TIMEOUT 300)
endif()
add_test(NAME sdk.license_deployment COMMAND "${CMAKE_COMMAND}"
    "-DVINC_SOURCE_DIR=${VINC_REPOSITORY_ROOT}"
    "-DTEST_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/license-deployment"
    "-DGENERATOR=${CMAKE_GENERATOR}"
    "-DCOMPILER=${CMAKE_CXX_COMPILER}"
    "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
    "-DCONFIG=$<CONFIG>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/license_deployment.cmake")
set_tests_properties(sdk.license_deployment PROPERTIES TIMEOUT 180)
