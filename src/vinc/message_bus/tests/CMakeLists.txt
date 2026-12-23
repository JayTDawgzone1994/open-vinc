# Use private ring buffer tests for synchronization edges and process tests for BusManager cleanup.

# Link this object directly into the readiness Plugin so its real Context calls
# the observed client. The normal archive still supplies the ring buffer.
add_library(vinc_test_dispatch_client OBJECT ../src/message_bus.cpp)
target_compile_definitions(vinc_test_dispatch_client PRIVATE VINC_DISPATCH_TESTING)
target_include_directories(vinc_test_dispatch_client PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(vinc_test_dispatch_client PUBLIC vinc::message_bus_client)
set_target_properties(vinc_test_dispatch_client PROPERTIES
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

add_executable(message_bus_notification_flag_tests notification_flag_tests.cpp)
target_compile_definitions(message_bus_notification_flag_tests PRIVATE VINC_MESSAGE_BUS_TESTING)
target_include_directories(message_bus_notification_flag_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(message_bus_notification_flag_tests PRIVATE vinc::message_bus_client)
add_test(NAME message_bus.notification_flag COMMAND message_bus_notification_flag_tests)
set_tests_properties(message_bus.notification_flag PROPERTIES TIMEOUT 35)

add_executable(message_bus_error_protocol_tests error_protocol_tests.cpp)
target_link_libraries(message_bus_error_protocol_tests PRIVATE vinc::message_bus)
add_test(NAME message_bus.error_protocol COMMAND message_bus_error_protocol_tests)
set_tests_properties(message_bus.error_protocol PROPERTIES TIMEOUT 15)

add_executable(message_bus_error_process_tests error_process_tests.cpp)
target_link_libraries(message_bus_error_process_tests PRIVATE vinc::message_bus vinc_message_fixture)
add_test(NAME message_bus.error_process
    COMMAND message_bus_error_process_tests "$<TARGET_FILE:message_bus_error_process_tests>")
set_tests_properties(message_bus.error_process PROPERTIES TIMEOUT 45)

add_executable(message_bus_ring_buffer_tests ring_buffer_tests.cpp)
target_link_libraries(message_bus_ring_buffer_tests PRIVATE vinc::message_bus)
add_test(NAME message_bus.ring_buffer COMMAND message_bus_ring_buffer_tests "$<TARGET_FILE:message_bus_ring_buffer_tests>")
set_tests_properties(message_bus.ring_buffer PROPERTIES TIMEOUT 30)
vinc_add_module_plugin(message_bus_module_helper module_helper.cpp)
target_link_libraries(message_bus_module_helper PRIVATE vinc::module vinc_message_fixture)
add_executable(message_bus_module_tests module_tests.cpp)
target_link_libraries(message_bus_module_tests PRIVATE vinc_test_manager)
add_dependencies(message_bus_module_tests message_bus_module_helper)
add_test(NAME message_bus.module COMMAND message_bus_module_tests "$<TARGET_FILE:message_bus_module_helper>")
set_tests_properties(message_bus.module PROPERTIES TIMEOUT 120)

include("${CMAKE_CURRENT_SOURCE_DIR}/../../common/cmake/VincPythonRequirements.cmake")
vinc_find_python(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_executable(message_bus_recovery_app recovery_app.cpp)
    target_link_libraries(message_bus_recovery_app PRIVATE vinc_test_manager)
    add_dependencies(message_bus_recovery_app message_bus_module_helper)
    add_test(NAME message_bus.app_restart_isolation
        COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/app_restart_isolation.py"
            "$<TARGET_FILE:message_bus_recovery_app>" "$<TARGET_FILE:message_bus_module_helper>")
    vinc_add_module_plugin(message_bus_coalescing_helper module_helper.cpp)
    target_link_libraries(message_bus_coalescing_helper PRIVATE vinc_test_coalescing vinc_message_fixture)
    add_dependencies(message_bus_recovery_app message_bus_coalescing_helper)
    add_test(NAME message_bus.coalescing_restart_isolation
        COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/app_restart_isolation.py"
            "$<TARGET_FILE:message_bus_recovery_app>" "$<TARGET_FILE:message_bus_coalescing_helper>" --coalescing)
    set_tests_properties(message_bus.app_restart_isolation message_bus.coalescing_restart_isolation PROPERTIES TIMEOUT 100)
    add_test(NAME message_bus.topic_limit_param
        COMMAND "${Python3_EXECUTABLE}" -E -s -B "${CMAKE_CURRENT_SOURCE_DIR}/topic_limit_param.py"
            "$<TARGET_FILE:message_bus_recovery_app>" "$<TARGET_FILE:message_bus_module_helper>")
    set_tests_properties(message_bus.topic_limit_param PROPERTIES TIMEOUT 100)
    add_test(NAME message_bus.release_routes
        COMMAND "${Python3_EXECUTABLE}" -E -s -B "${CMAKE_CURRENT_SOURCE_DIR}/topic_limit_param.py" --routes
            "$<TARGET_FILE:message_bus_recovery_app>" "$<TARGET_FILE:message_bus_module_helper>")
    set_tests_properties(message_bus.release_routes PROPERTIES TIMEOUT 100)
endif()

if(UNIX)
    add_executable(message_bus_topic_registration_tests topic_registration_tests.cpp)
    target_link_libraries(message_bus_topic_registration_tests PRIVATE vinc_test_manager)
    add_dependencies(message_bus_topic_registration_tests message_bus_module_helper)
    add_test(NAME message_bus.topic_registration_emfile
        COMMAND message_bus_topic_registration_tests "$<TARGET_FILE:message_bus_module_helper>")
    set_tests_properties(message_bus.topic_registration_emfile PROPERTIES TIMEOUT 60)
    foreach(step IN ITEMS control payload)
        add_test(NAME message_bus.control_plane.emfile-${step}
            COMMAND message_bus_topic_registration_tests "$<TARGET_FILE:message_bus_module_helper>" ${step})
        set_tests_properties(message_bus.control_plane.emfile-${step} PROPERTIES TIMEOUT 60)
    endforeach()
endif()

add_executable(message_bus_defaults_process_tests defaults_process_tests.cpp)
target_link_libraries(message_bus_defaults_process_tests PRIVATE vinc_test_manager vinc::param_manager)
add_dependencies(message_bus_defaults_process_tests message_bus_module_helper)
add_test(NAME message_bus.defaults_process
    COMMAND message_bus_defaults_process_tests "$<TARGET_FILE:message_bus_module_helper>")
set_tests_properties(message_bus.defaults_process PROPERTIES TIMEOUT 90)

# Compile the same implementation with local fault seams; never link the
# production Bus library into this target or export its test-only definition.
add_executable(message_bus_cleanup_tests
    cleanup_tests.cpp notification_snapshot_tests.cpp topology_load_tests.cpp
    ../src/message_bus.cpp ../src/runtime.cpp ../src/bus_manager.cpp ../src/ring_buffer.cpp)
target_include_directories(message_bus_cleanup_tests PRIVATE ../include "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(message_bus_cleanup_tests PRIVATE VINC_MESSAGE_BUS_TESTING)
target_link_libraries(message_bus_cleanup_tests PRIVATE
    vinc::common vinc::message_storage vinc::control vinc::osal vinc_message_fixture)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Only the test Bus worker that owns the fixture reservation arms these calls.
    target_link_options(message_bus_cleanup_tests PRIVATE
        "LINKER:--wrap=ftruncate" "LINKER:--wrap=shm_unlink" "LINKER:--wrap=mmap")
endif()
if(MSVC)
    # Debug template instantiations for the gated Reader fixtures exceed the
    # regular COFF section limit. Keep the extended format local to this test.
    target_compile_options(message_bus_cleanup_tests PRIVATE /W4 /utf-8 /bigobj)
else()
    target_compile_options(message_bus_cleanup_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME message_bus.cleanup COMMAND message_bus_cleanup_tests)
add_test(NAME message_bus.network COMMAND message_bus_cleanup_tests network)
set_tests_properties(message_bus.network PROPERTIES TIMEOUT 45)
add_test(NAME message_bus.lazy COMMAND message_bus_cleanup_tests lazy)
set_tests_properties(message_bus.lazy PROPERTIES TIMEOUT 60)
add_test(NAME message_bus.subscriber_statistics COMMAND message_bus_cleanup_tests subscriber-statistics)
set_tests_properties(message_bus.subscriber_statistics PROPERTIES TIMEOUT 30)
add_test(NAME message_bus.dispatch_readiness COMMAND message_bus_cleanup_tests dispatch-readiness)
set_tests_properties(message_bus.dispatch_readiness PROPERTIES TIMEOUT 45)
foreach(path IN ITEMS capture read image latest)
    foreach(owner IN ITEMS closing retired stats reader)
        set(scenario "message_bus.subscriber_race.${path}.${owner}")
        add_test(NAME "${scenario}" COMMAND message_bus_cleanup_tests subscriber-race "${path}" "${owner}")
        set_tests_properties("${scenario}" PROPERTIES TIMEOUT 30)
    endforeach()
endforeach()
add_test(NAME message_bus.shared_budget COMMAND message_bus_cleanup_tests shared-budget)
add_test(NAME message_bus.budget_mapping_failure COMMAND message_bus_cleanup_tests budget-mapping-failure)
set_tests_properties(message_bus.budget_mapping_failure PROPERTIES TIMEOUT 45)
set_tests_properties(message_bus.shared_budget PROPERTIES TIMEOUT 45)
set_tests_properties(message_bus.cleanup PROPERTIES TIMEOUT 90)
foreach(scenario IN ITEMS topology-load topology-control topology-admission topology-snapshot topology-replace topology-attach topology-detach timely-request expired-request retired-source confirmed-source
        reservation-control reservation-ring-control reservation-ring-payload reservation-rollback)
    add_test(NAME message_bus.control_plane.${scenario} COMMAND message_bus_cleanup_tests ${scenario})
    set_tests_properties(message_bus.control_plane.${scenario} PROPERTIES TIMEOUT 45)
endforeach()
add_test(NAME message_bus.counter_registration COMMAND message_bus_cleanup_tests counter-registration)
set_tests_properties(message_bus.counter_registration PROPERTIES TIMEOUT 30)
add_test(NAME message_bus.notification_snapshots COMMAND message_bus_cleanup_tests notification-snapshots)
set_tests_properties(message_bus.notification_snapshots PROPERTIES TIMEOUT 30)

add_test(NAME message_bus.images COMMAND message_bus_cleanup_tests images)
set_tests_properties(message_bus.images PROPERTIES TIMEOUT 45)

add_test(NAME message_bus.subscriber_demand COMMAND message_bus_cleanup_tests subscriber-demand)
set_tests_properties(message_bus.subscriber_demand PROPERTIES TIMEOUT 45)

add_test(NAME message_bus.topic_queries COMMAND message_bus_cleanup_tests topic-queries)
set_tests_properties(message_bus.topic_queries PROPERTIES TIMEOUT 60)

add_executable(message_bus_dedicated_tests dedicated_tests.cpp)
target_link_libraries(message_bus_dedicated_tests PRIVATE vinc::message_bus vinc_message_fixture)
add_test(NAME message_bus.dedicated COMMAND message_bus_dedicated_tests)
set_tests_properties(message_bus.dedicated PROPERTIES TIMEOUT 60)
