add_executable(bag_storage_tests storage_tests.cpp ../src/recorder.cpp)
target_compile_definitions(bag_storage_tests PRIVATE VINC_BAG_TESTING)
target_link_libraries(bag_storage_tests PRIVATE vinc::bag vinc::sqlite vinc::osal vinc_message_fixture)
add_test(NAME bag.storage COMMAND bag_storage_tests "$<TARGET_FILE:bag_storage_tests>")
set_tests_properties(bag.storage PROPERTIES TIMEOUT 180)
vinc_add_module_plugin(bag_test_recorder ../module/recorder_module.cpp)
target_link_libraries(bag_test_recorder PRIVATE vinc::bag vinc_message_fixture)
target_compile_definitions(bag_test_recorder PRIVATE VINC_BAG_PUMP_GATE)
target_include_directories(bag_test_recorder PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
vinc_add_module_plugin(bag_catalog_publisher catalog_publisher.cpp)
target_link_libraries(bag_catalog_publisher PRIVATE vinc_message_fixture)
add_executable(bag_module_tests module_tests.cpp)
target_link_libraries(bag_module_tests PRIVATE vinc::bag vinc_test_manager vinc::sqlite vinc_message_fixture)
add_dependencies(bag_module_tests bag_test_recorder bag_catalog_publisher vinc_app_bag_recorder message_bus_module_helper)
add_test(NAME bag.module COMMAND bag_module_tests "$<TARGET_FILE:bag_test_recorder>" "$<TARGET_FILE:message_bus_module_helper>" "$<TARGET_FILE:vinc_app_bag_recorder>")
set_tests_properties(bag.module PROPERTIES TIMEOUT 180)
# Cross two discovery pages in CI. Use the same executable with 1,025 Topics
# for scale acceptance on machines with sufficient descriptors.
add_test(NAME bag.catalog COMMAND bag_module_tests "$<TARGET_FILE:bag_test_recorder>"
    "$<TARGET_FILE:message_bus_module_helper>" "$<TARGET_FILE:bag_catalog_publisher>" 65)
set_tests_properties(bag.catalog PROPERTIES TIMEOUT 180)

# Isolate the real Recorder loop and attach it through the real Host wiring.
add_executable(bag_loop_tests loop_tests.cpp loop_host.cpp)
target_compile_definitions(bag_loop_tests PRIVATE VINC_BAG_TESTING)
target_link_libraries(bag_loop_tests PRIVATE vinc::bag vinc::module_runtime vinc_message_fixture)
add_test(NAME bag.loop COMMAND bag_loop_tests)
set_tests_properties(bag.loop PROPERTIES TIMEOUT 20)
