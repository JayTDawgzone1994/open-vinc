# One component, separate child-runtime and central-management link dependencies.
cmake_minimum_required(VERSION 3.21)
project(vinc_module_system LANGUAGES CXX)

function(_vinc_build_module variant)
    vinc_runtime_name(vinc_module vinc_module ${variant})
    vinc_runtime_name(vinc_module_contract vinc_module_contract ${variant})
    vinc_runtime_name(vinc_module_runtime vinc_module_runtime ${variant})

    # Shared private codec/ownership implementation keeps both process endpoints aligned.
    add_library(${vinc_module_contract} STATIC src/contract_report.cpp src/runtime/runtime_services.cpp
        src/command_codec.cpp src/management.cpp src/health_record.cpp)
    vinc_apply_runtime(${vinc_module_contract} ${variant})
    target_include_directories(${vinc_module_contract} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    vinc_runtime_link_libraries(${vinc_module_contract} ${variant} PUBLIC vinc::osal vinc::control)

    add_library(${vinc_module} STATIC src/runtime/base_module.cpp src/runtime/context.cpp
        src/runtime/context_parallel.cpp src/runtime/topic_scheduler.cpp)
    vinc_apply_runtime(${vinc_module} ${variant})

    target_include_directories(${vinc_module} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    vinc_runtime_link_libraries(${vinc_module} ${variant} PUBLIC vinc::message_bus_client vinc::param vinc::log vinc::rpc vinc::osal ${vinc_module_contract})

    add_library(${vinc_module_runtime} STATIC src/runtime/module_runtime.cpp src/runtime/native_source.cpp src/runtime/plugin_loader.cpp src/runtime/module_locks.cpp src/runtime/module_queries.cpp src/runtime/module_params.cpp)
    vinc_apply_runtime(${vinc_module_runtime} ${variant})

    vinc_runtime_link_libraries(${vinc_module_runtime} ${variant} PUBLIC ${vinc_module} vinc::message_bus vinc::control ${vinc_module_contract} vinc::concurrency vinc::param_host vinc::log_host vinc::rpc_host)

    if(variant STREQUAL "NATIVE")
        add_library(vinc_module_manager STATIC
            src/host/module_manager.cpp src/host/message_bus_settings.cpp src/host/log_settings.cpp
            src/host/management_service.cpp src/host/management_views.cpp
            src/host/network_settings.cpp src/host/python_modules.cpp src/host/instance.cpp src/host/lock_registry.cpp)

        target_compile_definitions(vinc_module_manager PRIVATE VINC_FRAMEWORK_VERSION="${VINC_SDK_VERSION}")
        target_include_directories(vinc_module_manager PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
        target_link_libraries(vinc_module_manager PUBLIC vinc::common vinc::log vinc::param vinc::message_bus vinc::control vinc::output_hub PRIVATE ${vinc_module_contract} vinc::concurrency vinc::param_manager vinc::log_manager vinc::rpc_manager)
    endif()

    # Production entry ownership stays in App. Linking Manager must not build a
    # second executable or expose a generated Host path to its consumers.
    set(runtime_targets ${vinc_module} ${vinc_module_contract} ${vinc_module_runtime})
    if(variant STREQUAL "NATIVE")
        list(APPEND runtime_targets vinc_module_manager)
    endif()
    foreach(target IN LISTS runtime_targets)
        target_compile_features(${target} PUBLIC cxx_std_23)
        set_target_properties(${target} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4 /utf-8)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        endif()
    endforeach()
endfunction()
vinc_runtime_variants(_vinc_build_module)
add_library(vinc::module ALIAS vinc_module)
add_library(vinc::module_runtime ALIAS vinc_module_runtime)
add_library(vinc::module_manager ALIAS vinc_module_manager)

include(cmake/VincModule.cmake)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

# Metadata has no dependency on the component runtime or selected catalog.
add_library(vinc_module_system_errors INTERFACE)
target_include_directories(vinc_module_system_errors INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(vinc_module_system_errors INTERFACE vinc::common)
vinc_register_error_catalog(TARGET vinc_module_system_errors
    HEADER vinc/module/detail/error_catalog.hpp SYMBOL vinc::module_system::detail::error_catalog)

# Installation keeps ownership here; standalone component builds remain unchanged.
if(COMMAND vinc_install_component)
    vinc_install_component(TARGETS
        vinc_module vinc_module_contract vinc_module_runtime vinc_module_manager vinc_module_system_errors)
endif()
