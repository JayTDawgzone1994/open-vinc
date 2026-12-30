cmake_minimum_required(VERSION 3.21)
include("${CMAKE_CURRENT_LIST_DIR}/package_inventory.cmake")
function(run_checked)
    string(TIMESTAMP started "%s")
    execute_process(COMMAND ${ARGV} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors
        TIMEOUT 180)
    string(TIMESTAMP finished "%s")
    math(EXPR elapsed "${finished} - ${started}")
    file(APPEND "${work}/commands.log" "${elapsed}s (${result}) ${ARGV}\n")
    if(NOT result STREQUAL "0")
        message(FATAL_ERROR "Command failed after ${elapsed}s (${result}): ${ARGV}\n${output}\n${errors}")
    endif()
endfunction()

# The default test owns one fixed child. A clean SDK-only producer may instead
# supply a fresh external work directory so the producer build can be hidden later.
if(DEFINED APPLICATION_WORK)
    if(NOT IS_ABSOLUTE "${APPLICATION_WORK}" OR EXISTS "${APPLICATION_WORK}")
        message(FATAL_ERROR "APPLICATION_WORK must be a new absolute directory")
    endif()
    set(work "${APPLICATION_WORK}")
else()
    get_filename_component(work "${SDK_BUILD}/sdk-application-test" ABSOLUTE)
    file(REMOVE_RECURSE "${work}")
endif()
file(MAKE_DIRECTORY "${work}/unrelated cwd")
run_checked("${CMAKE_COMMAND}" --install "${SDK_BUILD}" --component VincSDK --prefix "${work}/sdk original")
set(sdk "${work}/sdk moved")
if(GENERATOR STREQUAL "Ninja" AND (WIN32 OR CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux"))
    set(sdk "${work}/測試 SDK")
    if(WIN32)
        # Lengthen the archive arguments so Ninja uses a link response.
        # Forcing *all* responses also moves /I into a cl.exe response,
        # testing the compiler's unrelated code-page handling before LINK.
        string(LENGTH "${sdk}" prefix_size)
        set(minimum_prefix_size 108)
        if(prefix_size LESS minimum_prefix_size)
            math(EXPR padding "${minimum_prefix_size} - ${prefix_size}")
            string(REPEAT "x" ${padding} component)
            set(sdk "${work}/${component}-測試 SDK")
        endif()
    else()
        set(response_option -DCMAKE_NINJA_FORCE_RESPONSE_FILE=ON)
    endif()
    set(keep_response -- -d keeprsp)
endif()
file(RENAME "${work}/sdk original" "${sdk}")
file(COPY "${FIXTURE}/" DESTINATION "${work}/source")
set(configuration -G "${GENERATOR}" "-DCMAKE_CXX_COMPILER=${COMPILER}"
    "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}" "-DCMAKE_BUILD_TYPE=${CONFIG}"
    "-Dvinc_DIR=${sdk}/lib/cmake/vinc" "-DWITH_UI=${WITH_UI}" ${response_option})

# Block both the generated plan's parent and the late output override before
# configuring. Regular files exercise the real package even without link privileges.
set(blocked "${work}/preflight")
file(MAKE_DIRECTORY "${blocked}")
file(WRITE "${blocked}/PackageApp_generated" "keep plan parent")
file(WRITE "${blocked}/application output" "keep output")
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${work}/source" -B "${blocked}" ${configuration}
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 60)
if(result STREQUAL "0" OR NOT errors MATCHES "PackageApp deployment preflight failed"
        OR NOT errors MATCHES "Build plan:" OR NOT errors MATCHES "App output:")
    message(FATAL_ERROR "Expected both deployment conflicts during configure: ${output}\n${errors}")
endif()
file(READ "${blocked}/PackageApp_generated" parent_contents)
file(READ "${blocked}/application output" output_contents)
if(NOT parent_contents STREQUAL "keep plan parent" OR NOT output_contents STREQUAL "keep output")
    message(FATAL_ERROR "Deployment preflight changed an existing path")
endif()

run_checked("${CMAKE_COMMAND}" -S "${work}/source" -B "${work}/consumer" ${configuration} -DEMBED_STARTUP=ON)
run_checked("${CMAKE_COMMAND}" --build "${work}/consumer" --target PackageApp --parallel 2 ${keep_response})
if(keep_response)
    set(response_targets PackageApp_vinc_entry)
    if(NOT WIN32 OR EXISTS "${work}/consumer/CMakeFiles/app_sender.rsp")
        list(APPEND response_targets app_sender)
    endif()
    foreach(target IN LISTS response_targets)
        set(response "${work}/consumer/CMakeFiles/${target}.rsp")
        file(READ "${response}" content)
        string(REPLACE "\\" "/" content "${content}")
        if(NOT content MATCHES "測試 SDK/lib/(lib)?vinc_[^ ]+[.](lib|a)")
            message(FATAL_ERROR "${response} did not exercise a Unicode SDK archive")
        endif()
        file(READ "${response}" first_bytes LIMIT 3 HEX)
        if(first_bytes STREQUAL "efbbbf")
            message(FATAL_ERROR "Unexpected BOM in Ninja's original ${response}")
        endif()
    endforeach()
endif()
if(WIN32)
    set(suffix .exe)
endif()
verify_package_inventory("${sdk}" sdk "bin/ribosome${suffix}" "${work}/sdk-inventory.txt")
verify_package_inventory("${work}/consumer/application output" app "PackageApp${suffix}"
    "${work}/build-app-inventory.txt")

function(verify_run root revision embedded)
    verify_package_inventory("${root}" app "PackageApp${suffix}" "${root}-inventory.txt")
    file(READ "${root}/.vinc-owned-files" manifest)
    string(JSON expected GET "${manifest}" files "PackageApp${suffix}" sha256)
    file(SHA256 "${root}/PackageApp${suffix}" actual)
    if(NOT expected STREQUAL actual)
        message(FATAL_ERROR "Installed entry differs from the sealed build at ${root}")
    endif()
    set(arguments --shell-port 0)
    if(NOT embedded)
        list(APPEND arguments -S "${work}/source/startup.tcl")
    endif()
    if(WITH_UI)
        # Query this App's preview, not a developer's App on the default port.
        # Pick the port after the build and inventory checks, just before launch.
        set(test_ui_port 31411)
        if(CONTROL_PYTHON)
            execute_process(COMMAND "${CONTROL_PYTHON}" -I -B -c
                "import socket; s=socket.socket(); s.bind(('127.0.0.1', 0)); print(s.getsockname()[1])"
                OUTPUT_VARIABLE test_ui_port OUTPUT_STRIP_TRAILING_WHITESPACE
                TIMEOUT 10 COMMAND_ERROR_IS_FATAL ANY)
        endif()
        set(ENV{VINC_TEST_UI_PORT} "${test_ui_port}")
        set(params "${root}/vinc_data/sdk-package-app/params.toml")
        if(EXISTS "${params}")
            message(FATAL_ERROR "Unexpected user settings in clean App: ${params}")
        endif()
        file(WRITE "${params}" "format = 1\n[params.'ui.port']\ndefault = 31411\ntype = 'uint16'\nvalue = ${test_ui_port}\n")
    endif()
    execute_process(COMMAND "${root}/PackageApp${suffix}" ${arguments}
        WORKING_DIRECTORY "${work}/unrelated cwd" RESULT_VARIABLE result
        OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 35)
    file(WRITE "${root}/test-output.txt" "${output}\n${errors}")
    if(WITH_UI AND (NOT output MATCHES "vinc.shell_port \\[uint16\\] = 0"
            OR NOT output MATCHES "ui.port \\[uint16\\] = ${test_ui_port} \\(default 31411,"))
        message(FATAL_ERROR "Installed App did not register service parameters: ${output}\n${errors}")
    endif()
    if(NOT result STREQUAL "0" OR output MATCHES "APPLICATION_FLOW_FAILED"
            OR NOT output MATCHES "APPLICATION_FLOW_OK"
            OR NOT output MATCHES "INSTALLED_PUBLISHER_DEFAULTS_OK"
            OR NOT output MATCHES "RECEIVED=${revision} publisher=sender"
            OR NOT output MATCHES "CALLBACK=${revision}"
            OR NOT output MATCHES "written=[1-9][0-9]*"
            OR NOT output MATCHES "All module processes exited")
        message(FATAL_ERROR "Installed application failed: ${result}\n${output}\n${errors}")
    endif()
    if(WITH_UI AND (NOT output MATCHES "UI running=1 port=${test_ui_port} configured_port=${test_ui_port} "
            OR NOT output MATCHES "CUSTOM_UI_PREVIEW_OK"))
        message(FATAL_ERROR "Missing App UI listener or custom preview on port ${test_ui_port}: ${output}")
    endif()
    string(REGEX MATCHALL "PACKAGE_HOST_PID=[0-9]+" hosts "${output}")
    list(REMOVE_DUPLICATES hosts)
    list(LENGTH hosts host_count)
    if(NOT host_count EQUAL 2)
        message(FATAL_ERROR "Expected two distinct self-host Module processes: ${output}")
    endif()
    # The fixture creates params.toml. Only the running App creates these logs.
    file(GLOB_RECURSE logs LIST_DIRECTORIES FALSE "${root}/vinc_data/sdk-package-app/logs/*.log")
    if(NOT logs)
        message(FATAL_ERROR "Consumer identity was not used for application data")
    endif()
endfunction()

# Packaging copies framework resources, not live params/logs or user data.
run_checked("${CMAKE_COMMAND}" --install "${work}/consumer" --prefix "${work}/original app")
file(RENAME "${work}/original app" "${work}/moved app")
# Hide producer-consumer build outputs and the SDK itself while executing.
file(RENAME "${work}/consumer" "${work}/consumer hidden")
file(RENAME "${sdk}" "${work}/sdk hidden")
verify_run("${work}/moved app/PackageApp" 41 TRUE)
file(RENAME "${work}/sdk hidden" "${sdk}")
file(RENAME "${work}/consumer hidden" "${work}/consumer")
set(build_app "${work}/consumer/application output")
file(MAKE_DIRECTORY "${build_app}/extensions/ui/user.example")
file(WRITE "${build_app}/extensions/ui/user.example/keep.txt" "user-owned")
file(MAKE_DIRECTORY "${build_app}/vinc_data/sdk-package-app")
file(WRITE "${build_app}/vinc_data/sdk-package-app/params.toml" "user-owned")
file(REMOVE "${build_app}/runtime/licenses/open-vinc/NOTICE")
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${work}/consumer" --prefix "${work}/damaged"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 30)
if(result STREQUAL "0" OR EXISTS "${work}/damaged/PackageApp/PackageApp${suffix}"
        OR NOT errors MATCHES "NOTICE")
    message(FATAL_ERROR "A damaged build was not rejected: ${output}\n${errors}")
endif()
execute_process(COMMAND "${work}/moved app/PackageApp/PackageApp${suffix}" -S forbidden.tcl
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 10)
if(NOT result STREQUAL "2" OR NOT errors MATCHES "fixed embedded startup")
    message(FATAL_ERROR "Embedded application accepted a script override")
endif()

# Editing a cross-directory leaf must rebuild both Module consumers and official
# typed integrations. Recover from invalid schema without accepting stale output.
file(WRITE "${work}/source/late_messages/AppLeaf.msg" "uint32_t revision = 42;\nuint32_t value;\n")
file(READ "${work}/source/startup.tcl" startup)
string(REPLACE "puts \"APPLICATION_FLOW_OK\"" "puts \"EMBEDDED_EDIT_OK\"\n    puts \"APPLICATION_FLOW_OK\"" startup "${startup}")
file(WRITE "${work}/source/startup.tcl" "${startup}")
file(WRITE "${work}/source/late_messages/Extra.msg" "uint64_t value;\n")
run_checked("${CMAKE_COMMAND}" --build "${work}/consumer" --target PackageApp --parallel 2)
if(NOT EXISTS "${build_app}/runtime/licenses/open-vinc/NOTICE")
    message(FATAL_ERROR "Rebuild did not repair missing deployed resources")
endif()
file(READ "${build_app}/extensions/ui/user.example/keep.txt" preserved)
if(NOT preserved STREQUAL "user-owned")
    message(FATAL_ERROR "Rebuild modified a user UI plugin")
endif()
run_checked("${CMAKE_COMMAND}" --install "${work}/consumer" --prefix "${work}/updated app")
if(EXISTS "${work}/updated app/PackageApp/vinc_data/sdk-package-app/params.toml"
        OR EXISTS "${work}/updated app/PackageApp/extensions/ui/user.example")
    message(FATAL_ERROR "Installation copied live user data from the build directory")
endif()
verify_run("${work}/updated app/PackageApp" 42 TRUE)
file(READ "${work}/updated app/PackageApp/test-output.txt" output)
if(NOT output MATCHES "EMBEDDED_EDIT_OK")
    message(FATAL_ERROR "Embedded script edit did not rebuild the application")
endif()
file(REMOVE "${work}/source/late_messages/Extra.msg")
file(WRITE "${work}/source/late_messages/AppLeaf.msg" "NotDefined value;\n")
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/consumer" --target PackageApp --parallel 2
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 90)
if(result STREQUAL "0" OR EXISTS "${work}/consumer/vinc_generated/include/vinc_messages/AppFrame.hpp")
    message(FATAL_ERROR "Invalid schema accepted stale generated headers: ${output}\n${errors}")
endif()
file(WRITE "${work}/source/late_messages/AppLeaf.msg" "uint32_t revision = 42;\nuint32_t value;\n")
run_checked("${CMAKE_COMMAND}" -S "${work}/source" -B "${work}/consumer" ${configuration} -DEMBED_STARTUP=OFF)
run_checked("${CMAKE_COMMAND}" --build "${work}/consumer" --target PackageApp --parallel 2)
if(EXISTS "${work}/consumer/vinc_generated/include/vinc_messages/Extra.hpp")
    message(FATAL_ERROR "Deleted schema left a stale header")
endif()
run_checked("${CMAKE_COMMAND}" --install "${work}/consumer" --prefix "${work}/plain app")
verify_run("${work}/plain app/PackageApp" 42 FALSE)
include("${CMAKE_CURRENT_LIST_DIR}/../../log/tests/app_settings.cmake")
verify_log_settings("${work}/plain app/PackageApp/PackageApp${suffix}"
    "${work}/plain app/PackageApp/vinc_data/sdk-package-app" "${work}/log-settings" 35)
if(CONTROL_PYTHON)
    # Run only the installed client, not imports or DLLs from the source
    # checkout. Neither the moved App nor tooling can see the SDK prefix.
    file(COPY "${sdk}/share/vinc/tools/vinc-pytools/" DESTINATION "${work}/standalone client")
    file(RENAME "${work}/plain app" "${work}/relocated app")
    file(RENAME "${sdk}" "${work}/sdk hidden")
    file(RENAME "${work}/consumer" "${work}/consumer hidden")
    run_checked("${CONTROL_PYTHON}" -I -S -B "${CMAKE_CURRENT_LIST_DIR}/installed_control.py"
        "${work}/standalone client" "${work}/relocated app/PackageApp/PackageApp${suffix}")
    file(RENAME "${work}/sdk hidden" "${sdk}")
    file(RENAME "${work}/consumer hidden" "${work}/consumer")
endif()
foreach(case IN ITEMS DUPLICATE_MODULE MISSING_MESSAGES)
    if(case STREQUAL "DUPLICATE_MODULE")
        set(expected "Duplicate ModuleType")
    else()
        set(expected "Message directory does not exist")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${work}/source" -B "${work}/reject-${case}"
        ${configuration} "-DTEST_${case}=ON" RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors
        TIMEOUT 45)
    if(result STREQUAL "0" OR NOT errors MATCHES "${expected}")
        message(FATAL_ERROR "Invalid composition not rejected as expected: ${case}\n${output}\n${errors}")
    endif()
endforeach()

# Official Modules are no longer removable App features. Selection cleanup and
# per-App ownership are exercised by sdk.multi_app.
message(STATUS "Installed application: relocation, custom Bus/Bag/UI, incremental messages and rejection checks passed")
