add_executable(control_api_tests endpoint_tests.cpp)
target_link_libraries(control_api_tests PRIVATE vinc::control_api vinc::errors)
add_test(NAME control_api.endpoint COMMAND control_api_tests)
set_tests_properties(control_api.endpoint PROPERTIES TIMEOUT 45)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../common/cmake/VincPythonRequirements.cmake")
vinc_find_python(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME control_api.ownership COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/ownership.py" "$<TARGET_FILE:control_api_tests>")
    set_tests_properties(control_api.ownership PROPERTIES TIMEOUT 45)
    add_test(NAME control_api.client COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_client.py")
    set_tests_properties(control_api.client PROPERTIES TIMEOUT 60)
    add_test(NAME control_api.pages COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_client_pages.py")
    set_tests_properties(control_api.pages PROPERTIES TIMEOUT 60)
endif()
