include_guard(GLOBAL)

# Shared by source builds and the installed package.
function(vinc_check_toolchain out_error)
    # An installed SDK consumer does not run the source tree's cmake_minimum_required().
    if(CMAKE_VERSION VERSION_LESS "3.21")
        set(${out_error}
            "Open-VINC requires CMake 3.21 or newer. Found ${CMAKE_VERSION} at ${CMAKE_COMMAND}."
            PARENT_SCOPE)
        return()
    endif()

    file(READ "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/msvc_minimum.txt" minimum)
    string(STRIP "${minimum}" minimum)
    if(NOT minimum MATCHES "^[0-9]+\\.[0-9]+$")
        message(FATAL_ERROR "Invalid Open-VINC MSVC minimum version policy")
    endif()

    # clang-cl's emulated _MSC_VER is not a native MSVC version.
    foreach(language IN ITEMS C CXX)
        if(CMAKE_${language}_COMPILER_LOADED AND
           CMAKE_${language}_COMPILER_ID STREQUAL "MSVC")
            set(version "${CMAKE_${language}_COMPILER_VERSION}")
            if(version STREQUAL "" OR version VERSION_LESS minimum)
                set(${out_error}
                    "Open-VINC requires MSVC ${minimum} or newer; ${language} compiler is '${version}'. Select a supported toolset and a compatible build directory."
                    PARENT_SCOPE)
                return()
            endif()
        endif()
    endforeach()

    # CMake's C++23 support depends on the selected compiler, even between
    # patch releases. Check before creating targets or running the SDK ABI probe.
    if(CMAKE_CXX_COMPILER_LOADED)
        list(FIND CMAKE_CXX_COMPILE_FEATURES cxx_std_23 cxx23_index)
        if(cxx23_index EQUAL -1)
            set(${out_error}
                "Open-VINC requires C++23. CMake ${CMAKE_VERSION} cannot enable cxx_std_23 for ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}. Upgrade CMake or select a compatible toolchain."
                PARENT_SCOPE)
            return()
        endif()
    endif()

    set(${out_error} "" PARENT_SCOPE)
endfunction()

function(vinc_require_toolchain)
    vinc_check_toolchain(error)
    if(error)
        message(FATAL_ERROR "${error}")
    endif()
endfunction()
