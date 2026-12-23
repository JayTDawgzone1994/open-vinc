foreach(test IN ITEMS protocol reports pressure tcp_diagnostics)
    add_executable(network_${test}_tests ${test}_tests.cpp)
    target_include_directories(network_${test}_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
    target_link_libraries(network_${test}_tests PRIVATE vinc::network vinc::osal vinc::errors)
    add_test(NAME network.${test} COMMAND network_${test}_tests)
    set_tests_properties(network.${test} PROPERTIES TIMEOUT 35)
endforeach()

add_executable(network_transport_tests transport_tests.cpp)
target_include_directories(network_transport_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(network_transport_tests PRIVATE vinc::network vinc::osal vinc::errors)
add_test(NAME network.transport COMMAND network_transport_tests multicast)
add_test(NAME network.transport.tcp COMMAND network_transport_tests tcp)
set_tests_properties(network.transport network.transport.tcp PROPERTIES TIMEOUT 35)

# Use a test-only Transport object. The static archive supplies the real
# service and wire protocol without exposing fault controls to Apps.
add_executable(network_discovery_tests discovery_tests.cpp ../transport.cpp)
target_compile_definitions(network_discovery_tests PRIVATE VINC_NETWORK_DISCOVERY_TESTING)
target_include_directories(network_discovery_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(network_discovery_tests PRIVATE vinc::network vinc::osal vinc::errors)
add_test(NAME network.discovery_failures COMMAND network_discovery_tests)
set_tests_properties(network.discovery_failures PROPERTIES TIMEOUT 35)
set_tests_properties(network.transport network.discovery_failures network.tcp_diagnostics
    PROPERTIES RESOURCE_LOCK network_multicast)

if(WIN32)
    # Only the Windows tests probe Winsock directly after the last OSAL owner exits.
    target_link_libraries(network_transport_tests PRIVATE ws2_32)
    target_link_libraries(network_discovery_tests PRIVATE ws2_32)

    add_executable(network_winsock_tests winsock_tests.cpp)
    target_include_directories(network_winsock_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
    target_link_libraries(network_winsock_tests PRIVATE vinc::network vinc::osal vinc::errors ws2_32)
    add_test(NAME network.winsock_lifetime COMMAND network_winsock_tests)
    set_tests_properties(network.winsock_lifetime PROPERTIES TIMEOUT 35 RESOURCE_LOCK network_multicast)
endif()
