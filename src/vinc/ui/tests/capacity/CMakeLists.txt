cmake_minimum_required(VERSION 3.20)
project(vinc_capacity_regressions LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
enable_testing()

# Standalone regression (baseline was red before fixes). Never link the real
# Module runtime with the test Context facade in this executable.
get_filename_component(VINC_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
set(VINC_CAPACITY_JSON_INCLUDE "${VINC_ROOT}/library/json/upstream/include" CACHE PATH
    "Existing nlohmann JSON include directory")
if(NOT EXISTS "${VINC_CAPACITY_JSON_INCLUDE}/nlohmann/json.hpp")
    message(FATAL_ERROR "Initialize library/json/upstream or supply VINC_CAPACITY_JSON_INCLUDE")
endif()
set(BUILD_TESTING OFF)
add_subdirectory("${VINC_ROOT}/src/vinc/common" common)
add_subdirectory("${VINC_ROOT}/src/vinc/osal" osal)
add_subdirectory("${VINC_ROOT}/src/vinc/components/message_storage" storage)
add_subdirectory("${VINC_ROOT}/src/vinc/control_channel" control)
add_subdirectory("${VINC_ROOT}/src/vinc/message_bus" bus)
add_library(capacity_ui_errors INTERFACE)
target_include_directories(capacity_ui_errors INTERFACE "${VINC_ROOT}/src/vinc/ui/include")
target_link_libraries(capacity_ui_errors INTERFACE vinc::common)
vinc_register_error_catalog(TARGET capacity_ui_errors
    HEADER vinc/ui/detail/error_catalog.hpp SYMBOL vinc::ui::detail::error_catalog)
vinc_finalize_error_catalog()

add_executable(capacity_regressions cases.cpp
    "${VINC_ROOT}/src/vinc/ui/module/topic_monitor.cpp"
    "${VINC_ROOT}/src/vinc/ui/module/graph.cpp"
    "${VINC_ROOT}/src/vinc/ui/src/graph_requests.cpp")
target_include_directories(capacity_regressions BEFORE PRIVATE support)
target_include_directories(capacity_regressions PRIVATE
    "${VINC_ROOT}/src/vinc/module_system/include"
    "${VINC_ROOT}/src/vinc/ui/include" "${VINC_CAPACITY_JSON_INCLUDE}")
target_link_libraries(capacity_regressions PRIVATE vinc::message_bus vinc::errors)
if(MSVC)
    target_compile_options(capacity_regressions PRIVATE /utf-8 /W4)
endif()
foreach(case monitor_control monitor_count monitor_bytes preview_control preview_unlisted
    graph_control graph_topics graph_modules graph_connections graph_bytes budget_zero budget_default
    budget_independent arithmetic cleanup native_failure)
    add_test(NAME "capacity.${case}" COMMAND capacity_regressions "${case}")
    set_tests_properties("capacity.${case}" PROPERTIES TIMEOUT 30)
endforeach()
