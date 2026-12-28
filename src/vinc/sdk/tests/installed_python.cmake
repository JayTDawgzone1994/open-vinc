cmake_minimum_required(VERSION 3.20)
# A caller's Python settings must not suppress or redirect writes for the App.
unset(ENV{PYTHONDONTWRITEBYTECODE})
unset(ENV{PYTHONPYCACHEPREFIX})
function(run_checked label)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors
        TIMEOUT 240)
    file(WRITE "${work}/${label}.log" "${output}\n${errors}")
    if(NOT result STREQUAL "0")
        message(FATAL_ERROR "${label} failed (${result}): ${output}\n${errors}")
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
run_checked(build "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
set(build_app "${work}/consumer/application output")
if(WIN32)
    set(suffix .exe)
endif()
function(verify_app root revision extra)
    run_checked("import-${revision}-${extra}" "${PYTHON}" -B "${work}/source/check_import.py" "${root}" "${revision}" "${extra}")
    file(READ "${work}/source/startup.tcl" script)
    string(REPLACE "@REVISION@" "${revision}" script "${script}")
    file(WRITE "${work}/run.tcl" "${script}")
    set(bootstrap "${root}/python/vinc/bootstrap.py")
    file(READ "${bootstrap}" original_bootstrap)
    file(READ "${work}/source/preload_runtime.py" preload)
    file(WRITE "${bootstrap}" "${preload}\n${original_bootstrap}")
    execute_process(COMMAND "${root}/PythonApp${suffix}" --shell-port 0
        -S "${work}/run.tcl" WORKING_DIRECTORY "${work}/unrelated cwd"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 35)
    file(WRITE "${bootstrap}" "${original_bootstrap}")
    file(WRITE "${work}/flow-${revision}.log" "${output}\n${errors}")
    # Inspect the real imports before a rebuild or deselection can change the tree.
    foreach(directory modules/python/PythonPeer python/vinc)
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
        if(NOT EXISTS "${root}/python/vinc/${file}")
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

file(WRITE "${work}/source/messages/SdkPacket.msg" "uint32_t revision = 42;\nuint32_t value;\n")
file(WRITE "${work}/source/messages/AddedPacket.msg" "SdkPacket packet;\n")
run_checked(added_build "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
verify_app("${build_app}" 42 yes)
file(REMOVE "${work}/source/messages/AddedPacket.msg")
file(WRITE "${work}/source/messages/SdkPacket.msg" "Missing value;\n")
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 90)
if(result STREQUAL "0" OR NOT "${output}${errors}" MATCHES "Unknown type")
    message(FATAL_ERROR "Invalid message did not stop Python build: ${output}\n${errors}")
endif()
file(WRITE "${work}/source/messages/SdkPacket.msg" "uint32_t revision = 42;\nuint32_t value;\n")
run_checked(recovery_build "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
run_checked(removed_import "${PYTHON}" -B "${work}/source/check_import.py" "${build_app}" 42 no)

# Wrong ABI must reject just the Python Module, with the central still able to
# command another Module and complete its normal shutdown sequence.
set(metadata "${build_app}/python/vinc/_build.py")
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
    set(runtime_metadata "${build_app}/python/vinc/_msvc_runtime.json")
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
run_checked(repair "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
if(NOT EXISTS "${metadata}")
    message(FATAL_ERROR "Missing Python deployment was not repaired")
endif()
run_checked(repaired_import "${PYTHON}" -B "${work}/source/check_import.py" "${build_app}" 42 no)

# Deployment follows declared sources even if the native extension is up to date.
file(WRITE "${work}/source/python/resources/greeting.txt" "PYTHON_DEPLOYED_RESOURCE_UPDATED\n")
file(WRITE "${work}/source/python/unlisted.txt" "must not ship")
run_checked(source_update "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
file(READ "${build_app}/modules/python/PythonPeer/resources/greeting.txt" greeting)
if(NOT greeting MATCHES "PYTHON_DEPLOYED_RESOURCE_UPDATED" OR
        EXISTS "${build_app}/modules/python/PythonPeer/unlisted.txt")
    message(FATAL_ERROR "Python explicit-file deployment did not update correctly")
endif()
file(WRITE "${work}/source/python/extra.txt" "temporary declared resource")
file(READ "${work}/source/python/CMakeLists.txt" declaration)
string(REPLACE "resources/greeting.txt)" "resources/greeting.txt extra.txt)" added "${declaration}")
file(WRITE "${work}/source/python/CMakeLists.txt" "${added}")
run_checked(source_add "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
if(NOT EXISTS "${build_app}/modules/python/PythonPeer/extra.txt")
    message(FATAL_ERROR "Newly declared Python resource was not deployed")
endif()
file(WRITE "${work}/source/python/CMakeLists.txt" "${declaration}")
run_checked(source_remove "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
if(EXISTS "${build_app}/modules/python/PythonPeer/extra.txt")
    message(FATAL_ERROR "Removed Python resource was not cleaned")
endif()
file(WRITE "${build_app}/python/vinc/user-owned.txt" "keep")
file(WRITE "${build_app}/modules/python/ManualPeer/ManualPeer.py" "# user-owned source\n")
foreach(root "${build_app}" "${work}/moved app/PythonApp")
    file(STRINGS "${root}/.vinc-owned-files" directories REGEX "^D[|]modules/python/PythonPeer(/|$)")
    foreach(relative modules/python/PythonPeer modules/python/PythonPeer/resources)
        if(NOT "D|${relative}" IN_LIST directories)
            message(FATAL_ERROR "Missing directory ownership for ${root}/${relative}")
        endif()
    endforeach()
endforeach()
file(WRITE "${work}/source/vinc.conf" "CONFIG_VINC_MODULE_NativePeer=y\nCONFIG_VINC_APP_PYTHON=n\n")
run_checked(disabled_build "${CMAKE_COMMAND}" --build "${work}/consumer" --target PythonApp --parallel 2)
run_checked(disabled_install "${CMAKE_COMMAND}" --install "${work}/consumer" --prefix "${work}/moved app")
foreach(root "${build_app}" "${work}/moved app/PythonApp")
    file(GLOB native_files "${root}/python/vinc/_native*")
    if(native_files OR EXISTS "${root}/python/vinc/__init__.py")
        message(FATAL_ERROR "Disabled Python left managed package files")
    endif()
    file(STRINGS "${root}/.vinc-owned-files" retired REGEX "[|]modules/python/PythonPeer(/|$)")
    if(EXISTS "${root}/modules/python/PythonPeer" OR retired)
        message(FATAL_ERROR "Disabled Python left managed Module directories or records in ${root}: ${retired}")
    endif()
endforeach()
if(NOT EXISTS "${build_app}/python/vinc/user-owned.txt")
    message(FATAL_ERROR "Cleanup removed untracked file")
endif()
if(NOT EXISTS "${build_app}/modules/python/ManualPeer/ManualPeer.py")
    message(FATAL_ERROR "Cleanup removed manually deployed Module")
endif()
if(EXISTS "${work}/moved app/PythonApp/modules/python/ManualPeer")
    message(FATAL_ERROR "Install copied a manually added Module from the build output")
endif()

# The packaging switch cannot hide valid manual entries from discovery. Inspect
# the actual catalog without starting a Python process after the binding retires.
file(WRITE "${work}/types.tcl" "help\nexit\n")
execute_process(COMMAND "${build_app}/PythonApp${suffix}" --shell-port 0 -S "${work}/types.tcl"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 35)
file(WRITE "${work}/disabled-types.log" "${output}\n${errors}")
string(REGEX MATCH "\\[ModuleTypes\\][ \r\nA-Za-z0-9_-]+" registered "${output}")
if(NOT result STREQUAL "0" OR NOT registered MATCHES "ManualPeer" OR registered MATCHES "PythonPeer"
        OR "${output}${errors}" MATCHES "Python Module failed|Python discovery failed"
        OR NOT output MATCHES "All module processes exited")
    message(FATAL_ERROR "Disabled Python discovery failed: ${output}\n${errors}")
endif()
message(STATUS "Installed Python: relocation, custom Bus/RPC/Param, schema incremental changes, ABI isolation, repair and cleanup passed")
