# The bundled App uses the same composition and deployment as SDK consumers.
vinc_add_app(Vinc INSTANCE_NAME open-vinc VINC_BUILD_CONFIG vinc.conf)
vinc_get_app_path(Vinc vinc_executable)
vinc_get_app_target(Vinc vinc_entry)
get_target_property(config_output Vinc VINC_APP_CONFIG_OUTPUT)
include("${config_output}/preflight/features.cmake")

if(MSVC)
    target_compile_options(${vinc_entry} PRIVATE /W4)
else()
    target_compile_options(${vinc_entry} PRIVATE -Wall -Wextra -Wpedantic)
endif()
if(BUILD_TESTING)
    if(TARGET shell_console_tests)
        add_dependencies(shell_console_tests Vinc)
        add_test(NAME shell.console COMMAND shell_console_tests "${vinc_executable}")
        # Validate input modes/keys/shutdown independently of central App instance ownership.
        add_test(NAME shell.console_input COMMAND shell_console_tests "${vinc_executable}" --input-only)
        add_test(NAME shell.console_output COMMAND shell_console_tests "${vinc_executable}" --startup-only)
        set_tests_properties(shell.console shell.console_input shell.console_output PROPERTIES TIMEOUT 20)
        # The relocated headless App still owns the same open-vinc instance
        # as the Shell smoke tests. The two terminal-only cases never start it.
        set_tests_properties(shell.console PROPERTIES RESOURCE_LOCK vinc_shell_app)
    endif()
    add_test(NAME app.embedding COMMAND "${CMAKE_COMMAND}"
        "-DTEST_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/embedding-test"
        "-DEMBED_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedScript.cmake"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/embedding.cmake")
    set_tests_properties(app.embedding PROPERTIES TIMEOUT 30)
    add_subdirectory(tests)
    add_subdirectory("${VINC_REPOSITORY_ROOT}/src/vinc/ui/tests" ui-tests)
    add_subdirectory("${VINC_REPOSITORY_ROOT}/src/vinc/bag/tests" bag-tests)
    if(VINC_MODULE_userExampleModule)
        include("${VINC_REPOSITORY_ROOT}/src/vinc/common/cmake/VincPythonRequirements.cmake")
        vinc_find_python(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            set(transport_args)
            if(TARGET vinc_control_socket)
                list(APPEND transport_args --transport "$<TARGET_FILE:vinc_control_socket>")
            endif()
            add_test(NAME app.control_api COMMAND "${Python3_EXECUTABLE}" -B
                "${VINC_REPOSITORY_ROOT}/src/vinc/control_api/tests/app_control.py"
                --app "${vinc_executable}" --name open-vinc ${transport_args})
            set_tests_properties(app.control_api PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)

            add_library(control_api_fixture MODULE
                "${VINC_REPOSITORY_ROOT}/src/vinc/control_api/tests/command_fixture.cpp")
            target_link_libraries(control_api_fixture PRIVATE vinc::sdk vinc_messages)
            add_test(NAME app.control_replies COMMAND "${Python3_EXECUTABLE}" -B
                "${VINC_REPOSITORY_ROOT}/src/vinc/control_api/tests/app_replies.py"
                --app "${vinc_executable}" --fixture "$<TARGET_FILE:control_api_fixture>" ${transport_args})
            add_test(NAME app.control_lifecycle COMMAND "${Python3_EXECUTABLE}" -B
                "${VINC_REPOSITORY_ROOT}/src/vinc/control_api/tests/app_lifecycle.py"
                --app "${vinc_executable}" --name open-vinc ${transport_args})
            set_tests_properties(app.control_replies app.control_lifecycle PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
        endif()
    endif()
endif()

if(BUILD_TESTING)
    if(VINC_MODULE_exampleModule)
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/module-smoke.tcl"
            "exampleModule\nexampleNode hello\nexampleModule --name secondaryNode\nsecondaryNode status\nexit\n")
        add_test(NAME module.shell COMMAND "${vinc_executable}" --shell-port 0 -S "${CMAKE_CURRENT_BINARY_DIR}/module-smoke.tcl")
        # These scripts share the deployed App's instance lock and data root.
        # An ephemeral Shell port alone cannot isolate concurrent invocations.
        set_tests_properties(module.shell PROPERTIES RESOURCE_LOCK vinc_shell_app
            TIMEOUT 20 PASS_REGULAR_EXPRESSION "secondaryNode status")
    endif()
    if(VINC_MODULE_messageBusExample)
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/message_bus-smoke.tcl"
            "messageBusExample --name messageBusSubscriber sub demo\nmessageBusExample --name messageBusPublisher pub demo\nmessageBusPublisher push 10\nmessageBusSubscriber last\nmessageBusSubscriber last\nmessageBusSubscriber last\nmessageBusPublisher loan 20\nmessageBusSubscriber last\nmessageBusPublisher commit\nmessageBusSubscriber last\nmessageBusPublisher stats\nexit\n")
        add_test(NAME message_bus.shell COMMAND "${vinc_executable}" --shell-port 0 -S "${CMAKE_CURRENT_BINARY_DIR}/message_bus-smoke.tcl")
        set_tests_properties(message_bus.shell PROPERTIES RESOURCE_LOCK vinc_shell_app
            TIMEOUT 30 PASS_REGULAR_EXPRESSION "value=20")
    endif()
endif()

if(BUILD_TESTING)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/bag-smoke.tcl"
        "recorder status\nexit\n")
    add_test(NAME bag.shell COMMAND "${vinc_executable}" --shell-port 0 -S "${CMAKE_CURRENT_BINARY_DIR}/bag-smoke.tcl")
    set_tests_properties(bag.shell PROPERTIES RESOURCE_LOCK vinc_shell_app
        TIMEOUT 30 PASS_REGULAR_EXPRESSION "bag: idle")
endif()

if(VINC_APP_PYTHON)
    if(VINC_MODULE_userExampleModule AND VINC_MODULE_userManualModule)
        if(BUILD_TESTING)
            get_property(python_example_executable GLOBAL PROPERTY VINC_PYTHON_TEST_EXECUTABLE)
            add_test(NAME examples.user_module COMMAND "${python_example_executable}"
                "${VINC_REPOSITORY_ROOT}/examples/userExampleModule/tests/smoke.py"
                "${vinc_executable}" "${VINC_REPOSITORY_ROOT}/examples/userExampleModule")
            # The fixture restarts the central to verify saved/live Param separation.
            set_tests_properties(examples.user_module PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
        endif()
    endif()
    if(BUILD_TESTING)
        get_property(python_test_executable GLOBAL PROPERTY VINC_PYTHON_TEST_EXECUTABLE)
        add_test(NAME module.python_shell COMMAND "${python_test_executable}"
            "${VINC_REPOSITORY_ROOT}/src/vinc/module_system/python/tests/shell_test.py"
            "${vinc_executable}"
            "${VINC_REPOSITORY_ROOT}/src/vinc/module_system/python/tests/fixtures")
        set_tests_properties(module.python_shell PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
    endif()
endif()
