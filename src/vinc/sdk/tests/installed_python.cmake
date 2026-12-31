cmake_minimum_required(VERSION 3.21)
# A caller's Python settings must not suppress or redirect writes for the App.
unset(ENV{PYTHONDONTWRITEBYTECODE})
unset(ENV{PYTHONPYCACHEPREFIX})
function(run_checked label)
    string(TIMESTAMP started "%s")
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors
        TIMEOUT 240)
    string(TIMESTAMP finished "%s")
    math(EXPR elapsed "${finished} - ${started}")
    file(APPEND "${work}/commands.log" "${label} ${elapsed}s (${result}) ${ARGN}\n")
    file(WRITE "${work}/${label}.log" "${output}\n${errors}")
    if(NOT result STREQUAL "0")
        message(FATAL_ERROR "${label} failed after ${elapsed}s (${result}): ${output}\n${errors}")
    endif()
endfunction()

function(build_and_check label expected)
    run_checked("${label}" "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
    # The fixture knows the single-config Ninja and Makefile object layouts.
    if(GENERATOR STREQUAL "Ninja" OR GENERATOR STREQUAL "Unix Makefiles")
        run_checked("${label}-native" "${PYTHON}" -B "${work}/source/check_rebuild.py"
            "${work}/consumer" "${expected}")
    endif()
endfunction()

# This fixture owns only a fixed child of the configured SDK build directory.
get_filename_component(work "${SDK_BUILD}/sdk-python-test" ABSOLUTE)
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${work}/unrelated cwd")
run_checked(install_sdk "${CMAKE_COMMAND}" --install "${SDK_BUILD}" --component VincSDK --prefix "${work}/original SDK")
file(RENAME "${work}/original SDK" "${work}/moved SDK")
file(COPY "${FIXTURE}/" DESTINATION "${work}/source")
string(REPLACE "\\" "\\\\" python_config "${PYTHON}")
string(REPLACE "\"" "\\\"" python_config "${python_config}")
file(APPEND "${work}/source/vinc.conf"
    "\nCONFIG_VINC_PYTHON_CUSTOM=y\nCONFIG_VINC_PYTHON_EXECUTABLE=\"${python_config}\"\n")
file(READ "${work}/source/vinc.conf" enabled_configuration)
run_checked(foreign_python "${PYTHON}" -m venv --without-pip "${work}/foreign python")
if(WIN32)
    set(foreign_python "${work}/foreign python/Scripts/python.exe")
else()
    set(foreign_python "${work}/foreign python/bin/python3")
endif()
set(configuration -G "${GENERATOR}" "-DCMAKE_CXX_COMPILER=${COMPILER}"
    "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}" "-DCMAKE_BUILD_TYPE=${CONFIG}"
    "-Dvinc_DIR=${work}/moved SDK/lib/cmake/vinc" "-DPython3_EXECUTABLE=${PYTHON}"
    "-DTEST_FOREIGN_PYTHON=${foreign_python}" -DCMAKE_DISABLE_FIND_PACKAGE_Git=ON)
if(WIN32)
    # Missing archives must fail lookup rather than silently selecting /MD.
    set(archive "${work}/moved SDK/lib/vinc_common_python_runtime.lib")
    if(NOT EXISTS "${archive}")
        message(FATAL_ERROR "SDK producer did not ship its static Python closure")
    endif()
    file(RENAME "${archive}" "${archive}.hidden")
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${work}/source" -B "${work}/missing-archive" ${configuration}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 60)
    file(RENAME "${archive}.hidden" "${archive}")
    file(WRITE "${work}/missing-archive.log" "${output}\n${errors}")
    if(result STREQUAL "0" OR NOT "${output}${errors}" MATCHES "vinc_common_python_runtime.lib")
        message(FATAL_ERROR "Missing Python archive did not reject SDK lookup: ${output}\n${errors}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${work}/source" -B "${work}/mixed-crt"
        ${configuration} -DTEST_MIXED_CRT=ON
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 60)
    file(WRITE "${work}/mixed-crt.log" "${output}\n${errors}")
    if(result STREQUAL "0" OR NOT "${output}${errors}" MATCHES "INTERFACE_VINC_CRT")
        message(FATAL_ERROR "Installed CRT mismatch was not rejected: ${output}\n${errors}")
    endif()
endif()
run_checked(configure "${CMAKE_COMMAND}" -S "${work}/source" -B "${work}/consumer" ${configuration})
build_and_check(build baseline)
set(build_app "${work}/consumer/application output")
if(WIN32)
    set(suffix .exe)
endif()
function(verify_app root revision extra)
    run_checked("import-${revision}-${extra}" "${PYTHON}" -B "${work}/source/check_import.py" "${root}" "${revision}" "${extra}")
    file(READ "${work}/source/startup.tcl" script)
    string(REPLACE "@REVISION@" "${revision}" script "${script}")
    file(WRITE "${work}/run.tcl" "${script}")
    set(bootstrap "${root}/runtime/python/vinc/bootstrap.py")
    file(READ "${bootstrap}" original_bootstrap)
    file(READ "${work}/source/preload_runtime.py" preload)
    file(WRITE "${bootstrap}" "${preload}\n${original_bootstrap}")
    execute_process(COMMAND "${root}/PythonApp${suffix}" --shell-port 0
        -S "${work}/run.tcl" WORKING_DIRECTORY "${work}/unrelated cwd"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 35)
    file(WRITE "${bootstrap}" "${original_bootstrap}")
    file(WRITE "${work}/flow-${revision}.log" "${output}\n${errors}")
    # Inspect the real imports before a rebuild or deselection can change the tree.
    foreach(directory runtime/modules/python/PythonPeer runtime/python/vinc)
        file(GLOB bytecode "${root}/${directory}/__pycache__" "${root}/${directory}/*.pyc")
        if(bytecode)
            message(FATAL_ERROR "Python Module wrote deployment bytecode: ${bytecode}")
        endif()
    endforeach()
    if(NOT result STREQUAL "0" OR output MATCHES "INSTALLED_PYTHON_FAILED|INVALID_PYTHON_PAYLOAD"
            OR NOT output MATCHES "PYTHON_FLOW_REVISION=${revision}"
            OR NOT output MATCHES "health=healthy current=true reason=\"python_peer_ready\""
            OR NOT output MATCHES "PYTHON_DEPLOYED_RESOURCE_OK"
            OR NOT output MATCHES "INSTALLED_PYTHON_BYTECODE_OFF"
            OR NOT output MATCHES "INSTALLED_PYTHON_OK"
            OR NOT output MATCHES "INSTALLED_CPP_RPC_OK"
            OR NOT output MATCHES "INSTALLED_PYTHON_SYNC_RPC_OK"
            OR NOT output MATCHES "INSTALLED_CPP_WAIT_OK"
            OR NOT output MATCHES "INSTALLED_PYTHON_WAIT_OK"
            OR NOT output MATCHES "INSTALLED_CPP_PARALLEL_OK"
            OR NOT output MATCHES "INSTALLED_PYTHON_PARALLEL_OK"
            OR NOT output MATCHES "INSTALLED_CPP_READ_LOAN_OK"
            OR NOT output MATCHES "INSTALLED_PYTHON_READ_LOAN_OK"
            OR NOT output MATCHES "NATIVE_ALIVE"
            OR NOT output MATCHES "NATIVE_SELF_HOST_OK"
            OR NOT output MATCHES "NATIVE_PARAM_CURRENT_OK"
            OR NOT output MATCHES "PYTHON_PARAM_CURRENT_OK"
            OR NOT output MATCHES "INSTALLED_PYTHON_PUBLISHER_DEFAULTS_OK"
            OR NOT output MATCHES "NATIVE_PARAM_RESTART_OK"
            OR NOT output MATCHES "PYTHON_PARAM_RESTART_OK"
            OR NOT output MATCHES "All module processes exited")
        message(FATAL_ERROR "Installed Python flow failed: ${output}\n${errors}")
    endif()
    foreach(expected
            "[restart: Module 'native']"
            "[restart: App]"
            "Restart hint: Module 'native' must be restarted to apply this parameter."
            "Restart hint: App must be restarted to apply this parameter."
            "Use 'param save' before restarting the App to keep this change.")
        string(FIND "${output}" "${expected}" position)
        if(position EQUAL -1)
            message(FATAL_ERROR "Installed Shell omitted '${expected}': ${output}\n${errors}")
        endif()
    endforeach()
    string(REGEX MATCHALL "PID=[0-9]+" pids "${output}")
    list(REMOVE_DUPLICATES pids)
    list(LENGTH pids process_count)
    if(NOT process_count EQUAL 3)
        message(FATAL_ERROR "Expected distinct central/native/Python processes: ${output}")
    endif()
    foreach(file _build.py licenses/open-vinc/NOTICE licenses/pybind11/LICENSE)
        if(NOT EXISTS "${root}/runtime/python/vinc/${file}")
            message(FATAL_ERROR "Incomplete Python package: ${file}")
        endif()
    endforeach()
endfunction()

run_checked(install_app "${CMAKE_COMMAND}" --install "${work}/consumer" --prefix "${work}/original app")
file(RENAME "${work}/original app" "${work}/moved app")
file(RENAME "${work}/moved SDK" "${work}/hidden SDK")
file(RENAME "${work}/consumer" "${work}/hidden consumer")
verify_app("${work}/moved app/PythonApp" 41 no)
file(RENAME "${work}/hidden consumer" "${work}/consumer")
file(RENAME "${work}/hidden SDK" "${work}/moved SDK")

build_and_check(no_change unchanged)
file(APPEND "${work}/source/messages/SdkPacket.msg" "# Unchanged schema.\n")
build_and_check(schema_comment unchanged)
file(APPEND "${work}/source/peer.cpp" "\n// Only this translation unit changed.\n")
build_and_check(peer_edit peer)

set(peer "${build_app}/runtime/modules/python/PythonPeer")
file(APPEND "${work}/source/python/helpers.py" "\n# Python-only edit\n")
build_and_check(python_edit unchanged)
file(SHA256 "${work}/source/python/helpers.py" expected_helper)
file(SHA256 "${peer}/helpers.py" deployed_helper)
if(NOT expected_helper STREQUAL deployed_helper)
    message(FATAL_ERROR "Python-only edit did not reach the App")
endif()

file(WRITE "${work}/source/messages/SdkPacket.msg" "uint32_t revision = 42;\nuint32_t value;\n")
file(WRITE "${work}/source/messages/AddedPacket.msg" "SdkPacket packet;\n")
build_and_check(added_build schema)
verify_app("${build_app}" 42 yes)
file(REMOVE "${work}/source/messages/AddedPacket.msg")
file(WRITE "${work}/source/messages/SdkPacket.msg" "Missing value;\n")
file(APPEND "${work}/source/python/helpers.py" "# Deploy only after recovery\n")
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 90)
if(result STREQUAL "0" OR NOT "${output}${errors}" MATCHES "Unknown type")
    message(FATAL_ERROR "Invalid message did not stop Python build: ${output}\n${errors}")
endif()
file(SHA256 "${peer}/helpers.py" after_failure)
if(NOT after_failure STREQUAL deployed_helper)
    message(FATAL_ERROR "Invalid schema allowed a partial Python deployment")
endif()
file(WRITE "${work}/source/messages/SdkPacket.msg" "uint32_t revision = 42;\nuint32_t value;\n")
build_and_check(recovery_build baseline)
file(SHA256 "${work}/source/python/helpers.py" expected_helper)
file(SHA256 "${peer}/helpers.py" after_recovery)
if(NOT after_recovery STREQUAL expected_helper)
    message(FATAL_ERROR "Recovered build skipped the pending Python edit")
endif()
run_checked(removed_import "${PYTHON}" -B "${work}/source/check_import.py" "${build_app}" 42 no)

# Wrong ABI must reject just the Python Module, with the central still able to
# command another Module and complete its normal shutdown sequence.
set(metadata "${build_app}/runtime/python/vinc/_build.py")
file(WRITE "${work}/bad-python.tcl"
    "NativePeer\nif {[catch {PythonPeer --name rejected}]} {puts PYTHON_REJECTED}\nnative status\nexit\n")
execute_process(COMMAND "${build_app}/PythonApp${suffix}" --shell-port 0 --python "${work}/missing-python"
    -S "${work}/bad-python.tcl" RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 35)
file(WRITE "${work}/missing-python-override.log" "${output}\n${errors}")
if(NOT result STREQUAL "0" OR NOT output MATCHES "PYTHON_REJECTED"
        OR NOT output MATCHES "NATIVE_ALIVE" OR NOT output MATCHES "All module processes exited")
    message(FATAL_ERROR "Runtime override was ignored or escaped isolation: ${output}\n${errors}")
endif()
file(READ "${metadata}" original_metadata)
file(APPEND "${metadata}" "\nVERSION = (0, 0)\n")
execute_process(COMMAND "${build_app}/PythonApp${suffix}" --shell-port 0 --python "${PYTHON}"
    -S "${work}/bad-python.tcl" RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 35)
file(WRITE "${work}/wrong-abi.log" "${output}\n${errors}")
file(WRITE "${metadata}" "${original_metadata}")
if(NOT result STREQUAL "0" OR NOT output MATCHES "PYTHON_REJECTED"
        OR NOT output MATCHES "NATIVE_ALIVE" OR NOT output MATCHES "All module processes exited")
    message(FATAL_ERROR "Python startup failure escaped isolation: ${output}\n${errors}")
endif()

if(WIN32)
    # A mixed package must fail only the Python Module, not central/native peers.
    set(runtime_metadata "${build_app}/runtime/python/vinc/_msvc_runtime.json")
    file(READ "${runtime_metadata}" original_runtime_metadata)
    file(WRITE "${runtime_metadata}" "{\"format\":99}")
    execute_process(COMMAND "${build_app}/PythonApp${suffix}" --shell-port 0 --python "${PYTHON}"
        -S "${work}/bad-python.tcl" RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 35)
    file(WRITE "${runtime_metadata}" "${original_runtime_metadata}")
    file(WRITE "${work}/bad-runtime-metadata.log" "${output}\n${errors}")
    if(NOT result STREQUAL "0" OR NOT output MATCHES "PYTHON_REJECTED"
            OR NOT output MATCHES "NATIVE_ALIVE" OR NOT output MATCHES "All module processes exited"
            OR NOT "${output}${errors}" MATCHES "preflight")
        message(FATAL_ERROR "Invalid Runtime metadata escaped isolation: ${output}\n${errors}")
    endif()
    file(REMOVE "${runtime_metadata}")
endif()

# Rebuilding an up-to-date extension repairs deleted deployment resources.
file(REMOVE "${metadata}")
build_and_check(repair unchanged)
if(NOT EXISTS "${metadata}")
    message(FATAL_ERROR "Missing Python deployment was not repaired")
endif()
run_checked(repaired_import "${PYTHON}" -B "${work}/source/check_import.py" "${build_app}" 42 no)

# Deployment follows declared sources even if the native extension is up to date.
file(WRITE "${work}/source/python/resources/greeting.txt" "PYTHON_DEPLOYED_RESOURCE_UPDATED\n")
file(WRITE "${work}/source/python/unlisted.txt" "must not ship")
build_and_check(source_update unchanged)
file(READ "${peer}/resources/greeting.txt" greeting)
if(NOT greeting MATCHES "PYTHON_DEPLOYED_RESOURCE_UPDATED" OR
        EXISTS "${peer}/unlisted.txt")
    message(FATAL_ERROR "Python explicit-file deployment did not update correctly")
endif()
file(WRITE "${work}/source/python/extra.txt" "temporary declared resource")
file(READ "${work}/source/python/CMakeLists.txt" declaration)
string(REPLACE "resources/greeting.txt)" "resources/greeting.txt extra.txt)" added "${declaration}")
file(WRITE "${work}/source/python/CMakeLists.txt" "${added}")
run_checked(source_add "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
if(NOT EXISTS "${peer}/extra.txt")
    message(FATAL_ERROR "Newly declared Python resource was not deployed")
endif()
file(WRITE "${work}/source/python/CMakeLists.txt" "${declaration}")
run_checked(source_remove "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
if(EXISTS "${peer}/extra.txt")
    message(FATAL_ERROR "Removed Python resource was not cleaned")
endif()

# Each destination owns a different manual entry. Neither can be silently
# replaced by the other, even when both entries have the same ModuleType.
set(installed_app "${work}/moved app/PythonApp")
set(manual "extensions/python/ManualPeer/ManualPeer.py")
function(seed_extensions root label)
    file(WRITE "${root}/${manual}"
        "import vinc\nclass Module(vinc.BaseModule, mode=vinc.RunMode.FrameworkLoop):\n"
        "    def on_start(self, args):\n"
        "        print('MANUAL_READY_${label}', flush=True)\n")
    file(WRITE "${root}/vinc_data/sdk-python/user.txt" "${label}")
    file(WRITE "${root}/other.txt" "${label}")
endfunction()

function(verify_selection root label phase enabled)
    file(READ "${root}/.vinc-owned-files" manifest)
    string(JSON files GET "${manifest}" files)
    if(files MATCHES "\"(extensions|vinc_data)/" OR files MATCHES "\"other[.]txt\"")
        message(FATAL_ERROR "Unmanaged path in ${root} inventory")
    endif()
    foreach(relative vinc_data/sdk-python/user.txt other.txt)
        file(READ "${root}/${relative}" sentinel)
        if(NOT sentinel STREQUAL label)
            message(FATAL_ERROR "Deployment changed ${root}/${relative}")
        endif()
    endforeach()
    file(READ "${root}/${manual}" manual_source)
    if(NOT manual_source MATCHES "MANUAL_READY_${label}" OR
            (label STREQUAL "INSTALL" AND EXISTS "${root}/extensions/python/BuildOnly"))
        message(FATAL_ERROR "Manual Python sources crossed deployment boundaries at ${root}")
    endif()

    if(enabled)
        foreach(relative runtime/modules/python/PythonPeer/PythonPeer.py
                runtime/modules/python/PythonPeer/resources/greeting.txt runtime/python/vinc/bootstrap.py)
            string(JSON record GET "${files}" "${relative}")
            if(NOT EXISTS "${root}/${relative}")
                message(FATAL_ERROR "Missing managed file: ${root}/${relative}")
            endif()
        endforeach()
        file(WRITE "${work}/types.tcl" "help\nManualPeer --name manual\nexit\n")
    else()
        if(EXISTS "${root}/runtime/python" OR EXISTS "${root}/runtime/modules/python"
                OR files MATCHES "\"runtime/(modules/)?python/")
            message(FATAL_ERROR "Disabled Python left managed files or records at ${root}")
        endif()
        file(WRITE "${work}/types.tcl" "help\nexit\n")
    endif()

    execute_process(COMMAND "${root}/PythonApp${suffix}" --shell-port 0 -S "${work}/types.tcl"
        WORKING_DIRECTORY "${work}/unrelated cwd"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 35)
    file(WRITE "${work}/${phase}-${label}-types.log" "${output}\n${errors}")
    string(REGEX MATCH "\\[ModuleTypes\\][ \r\nA-Za-z0-9_-]+" registered "${output}")
    if(NOT result STREQUAL "0" OR NOT registered MATCHES "NativePeer"
            OR "${output}${errors}" MATCHES "Python Module failed|Python discovery failed"
            OR NOT output MATCHES "All module processes exited")
        message(FATAL_ERROR "App catalog unavailable: ${output}\n${errors}")
    endif()
    if(enabled)
        if(NOT registered MATCHES "ManualPeer" OR NOT registered MATCHES "PythonPeer"
                OR NOT output MATCHES "MANUAL_READY_${label}")
            message(FATAL_ERROR "Manual Python startup or selection failed: ${output}\n${errors}")
        endif()
    elseif(registered MATCHES "ManualPeer|PythonPeer")
        message(FATAL_ERROR "Disabled App discovered Python Modules: ${output}\n${errors}")
    endif()
endfunction()

seed_extensions("${build_app}" BUILD)
seed_extensions("${installed_app}" INSTALL)
file(WRITE "${build_app}/extensions/python/BuildOnly/BuildOnly.py" "# local to the build\n")
verify_selection("${build_app}" BUILD enabled ON)
verify_selection("${installed_app}" INSTALL enabled ON)
foreach(root "${build_app}" "${installed_app}")
    file(WRITE "${root}/runtime/python/vinc/stale.txt" "retire")
    file(WRITE "${root}/runtime/modules/python/PythonPeer/PythonPeer.py" "# local edit inside runtime\n")
    file(WRITE "${root}/runtime/extra/stale.txt" "retire")
endforeach()
file(WRITE "${work}/source/vinc.conf" "CONFIG_VINC_MODULE_NativePeer=y\nCONFIG_VINC_APP_PYTHON=n\n")
run_checked(disabled_build "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
run_checked(disabled_install "${CMAKE_COMMAND}" --install "${work}/consumer" --prefix "${work}/moved app")
verify_selection("${build_app}" BUILD disabled OFF)
verify_selection("${installed_app}" INSTALL disabled OFF)
foreach(root "${build_app}" "${installed_app}")
    if(EXISTS "${root}/runtime/extra")
        message(FATAL_ERROR "Unlisted runtime tree survived deployment: ${root}")
    endif()
endforeach()

file(WRITE "${work}/source/vinc.conf" "${enabled_configuration}")
run_checked(reenabled_build "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
run_checked(reenabled_install "${CMAKE_COMMAND}" --install "${work}/consumer" --prefix "${work}/moved app")
verify_selection("${build_app}" BUILD reenabled ON)
verify_selection("${installed_app}" INSTALL reenabled ON)
if(NOT EXISTS "${build_app}/extensions/python/BuildOnly/BuildOnly.py")
    message(FATAL_ERROR "Rebuilding removed a locally installed Python Module")
endif()
message(STATUS "Installed Python: relocation, Bus/RPC/Param, schema edits, ABI isolation, repair, off/on and manual extensions passed")
