include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/VincPythonRequirements.cmake")

# Ninja reports the encoding of the build manifest independently of the
# terminal code page. Match CMake's check once per configure, never guess
# whether arbitrary ANSI bytes in a response file happen to be valid UTF-8.
function(_vinc_msvc_link_tool output)
    get_property(checked GLOBAL PROPERTY VINC_MSVC_LINK_PYTHON SET)
    if(NOT checked)
        execute_process(COMMAND "${CMAKE_MAKE_PROGRAM}" -t wincodepage
            RESULT_VARIABLE status OUTPUT_VARIABLE encoding ERROR_QUIET
            OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 10)
        if(status STREQUAL "0" AND encoding STREQUAL "Build file encoding: UTF-8")
            vinc_find_python(Python3 REQUIRED COMPONENTS Interpreter)
            set_property(GLOBAL PROPERTY VINC_MSVC_LINK_PYTHON "${Python3_EXECUTABLE}")
        else()
            message(STATUS "VINC: Ninja did not confirm UTF-8. Leaving MSVC response files unchanged.")
            set_property(GLOBAL PROPERTY VINC_MSVC_LINK_PYTHON "")
        endif()
    endif()
    get_property(tool GLOBAL PROPERTY VINC_MSVC_LINK_PYTHON)
    set(${output} "${tool}" PARENT_SCOPE)
endfunction()

# Only opt in targets owned by the framework or named by the consumer.
# Plain find_package/linking must not search for Python or change other rules.
function(vinc_enable_msvc_utf8_link target)
    if(NOT CMAKE_HOST_WIN32 OR NOT WIN32 OR NOT CMAKE_GENERATOR MATCHES "^Ninja"
            OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        return()
    endif()
    get_property(enabled TARGET "${target}" PROPERTY VINC_MSVC_UTF8_LINK)
    if(enabled)
        return()
    endif()

    _vinc_msvc_link_tool(python)
    if(NOT python)
        return()
    endif()

    # With Ninja even targets in subdirectories use the top-level CMakeFiles.
    # CMake before 3.27 cannot evaluate generator expressions in launchers.
    set(responses "CMakeFiles/${target}.rsp")
    foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
        list(APPEND responses "CMakeFiles/${target}.${config}.rsp")
    endforeach()

    set(script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/msvc_link.py")
    get_property(previous TARGET "${target}" PROPERTY CXX_LINKER_LAUNCHER)
    set_property(TARGET "${target}" PROPERTY CXX_LINKER_LAUNCHER
        "${python}" -I -B -X utf8 "${script}" ${responses} --)
    if(NOT "${previous}" STREQUAL "")
        set_property(TARGET "${target}" APPEND PROPERTY CXX_LINKER_LAUNCHER "${previous}")
    endif()
    set_property(TARGET "${target}" APPEND PROPERTY LINK_DEPENDS "${script}")
    set_property(TARGET "${target}" PROPERTY VINC_MSVC_UTF8_LINK TRUE)
endfunction()
