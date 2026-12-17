# The supervised network service owns transport. Only the official adapter
# links it. Ordinary Modules keep their existing Bus client and Context.
add_library(vinc_network STATIC transport.cpp service.cpp protocol.cpp exchange.cpp
    export.cpp import.cpp reports.cpp)
add_library(vinc::network ALIAS vinc_network)
target_include_directories(vinc_network PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(vinc_network PUBLIC vinc::message_bus_client PRIVATE vinc::osal)
target_compile_features(vinc_network PUBLIC cxx_std_23)
add_library(vinc_network_errors INTERFACE)
target_include_directories(vinc_network_errors INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(vinc_network_errors INTERFACE vinc::common)
vinc_register_error_catalog(TARGET vinc_network_errors HEADER vinc/network/detail/error_catalog.hpp
    SYMBOL vinc::network::detail::error_catalog)
if(MSVC)
    target_compile_options(vinc_network PRIVATE /W4 /utf-8)
else()
    target_compile_options(vinc_network PRIVATE -Wall -Wextra -Wpedantic)
endif()
if(COMMAND vinc_install_component)
    vinc_install_component(TARGETS vinc_network vinc_network_errors)
endif()
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
