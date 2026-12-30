include_guard(GLOBAL)

# One composer serves source and installed SDK consumers.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/VincModule.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/VincModule.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/VincMessages.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/VincApp.cmake")
else()
    include("${CMAKE_CURRENT_LIST_DIR}/../../module_system/cmake/VincModule.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/../../ribosome/cmake/VincMessages.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/../../../../apps/vinc/cmake/VincApp.cmake")
    get_filename_component(source_root "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
    set_property(GLOBAL PROPERTY VINC_APPLICATION_SOURCE_ROOT "${source_root}")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/VincConfiguration.cmake")

function(vinc_prepare_installed_messages)
    if(TARGET vinc::messages)
        return()
    endif()
    get_filename_component(prefix "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../.." ABSOLUTE)
    set(generated "${CMAKE_BINARY_DIR}/vinc_generated/include")
    add_library(vinc_messages INTERFACE)
    add_library(vinc::messages ALIAS vinc_messages)
    add_library(vinc_message_headers INTERFACE)
    target_include_directories(vinc_message_headers INTERFACE "${generated}")
    target_compile_features(vinc_message_headers INTERFACE cxx_std_23)
    target_link_libraries(vinc_messages INTERFACE vinc_message_headers vinc::message_storage)
    set_property(GLOBAL PROPERTY VINC_MESSAGE_OUTPUT "${generated}/vinc_messages")
    set_property(GLOBAL PROPERTY VINC_MESSAGE_TEMPLATE "${prefix}/share/vinc/ribosome/message_sample.txt")
    set_property(GLOBAL PROPERTY VINC_MESSAGE_GENERATOR vinc::ribosome)
    add_message_dir("${prefix}/share/vinc/messages")
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL vinc_finalize_messages)
endfunction()

# Source locations are shared; generated configuration remains App-local.
function(vinc_app_material output)
    get_property(root GLOBAL PROPERTY VINC_APPLICATION_SOURCE_ROOT)
    if(root)
        set(main "${root}/apps/vinc/src/main.cpp")
        set(configuration "${root}/tools/configure")
        set(bag "${root}/src/vinc/bag/module")
        set(network "${root}/src/vinc/network/module")
        set(control "${root}/src/vinc/control_api/module")
        set(ui "${root}/src/vinc/ui/module")
        set(python "${root}/src/vinc/module_system/python")
        set(pybind "${root}/library/pybind11/upstream")
        set(deploy "${root}/src/vinc/sdk/deploy/app_deploy.py")
        set(tcl_source "${root}/library/tcl/upstream")
        set(license_source "${root}")
        get_property(ui_source GLOBAL PROPERTY VINC_UI_DIST)
        set(source TRUE)
    else()
        get_filename_component(prefix "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../.." ABSOLUTE)
        set(data "${prefix}/share/vinc")
        set(main "${data}/application/main.cpp")
        set(configuration "${data}/configuration")
        set(bag "${data}/modules/bag")
        set(network "${data}/modules/network")
        set(control "${data}/modules/control")
        set(ui "${data}/modules/ui")
        set(python "${data}/python")
        set(pybind "${data}/python/pybind11")
        set(deploy "${data}/deploy/app_deploy.py")
        set(tcl_source "${data}/tcl")
        set(license_source "${data}/licenses")
        set(ui_source "${data}/ui")
        set(source FALSE)
    endif()
    foreach(name main configuration bag network control ui python pybind source
            deploy tcl_source license_source ui_source)
        string(TOUPPER "${name}" key)
        set(${output}_${key} "${${name}}" PARENT_SCOPE)
    endforeach()
endfunction()

# These names are also embedded in generated build plans and install scripts.
# Accept literal paths, with only the per-configuration substitution in outputs.
function(vinc_check_app_path path)
    if(NOT IS_ABSOLUTE "${path}" OR path MATCHES "[;\t\r\n]|\\$<|\\]==\\]")
        message(FATAL_ERROR "Invalid application deployment path: ${path}")
    endif()
endfunction()

# Build the public target to publish the App. Use this separate target only for
# native compile/link settings; its intermediate executable is not runnable.
function(vinc_get_app_target app output)
    get_property(entry TARGET ${app} PROPERTY VINC_APP_ENTRY)
    if(NOT entry)
        message(FATAL_ERROR "Expected an App registered with vinc_add_app: ${app}")
    endif()
    set(${output} "${entry}" PARENT_SCOPE)
endfunction()

function(vinc_set_app_output_directory app directory)
    vinc_get_app_target(${app} entry)
    string(REPLACE "$<CONFIG>" "configuration" literal "${directory}")
    vinc_check_app_path("${literal}")
    set_property(TARGET ${app} PROPERTY VINC_APP_OUTPUT_DIRECTORY "${directory}")
endfunction()

# Resolve late so launchers and tests see an output override even if it follows
# their declaration. The return values are for generator-aware CMake commands.
function(vinc_get_app_directory app output)
    vinc_get_app_target(${app} entry)
    set(${output} "$<TARGET_GENEX_EVAL:${app},$<TARGET_PROPERTY:${app},VINC_APP_OUTPUT_DIRECTORY>>" PARENT_SCOPE)
endfunction()

function(vinc_get_app_path app output)
    vinc_get_app_directory(${app} directory)
    set(${output} "${directory}/${app}${CMAKE_EXECUTABLE_SUFFIX}" PARENT_SCOPE)
endfunction()

function(vinc_add_app target)
    cmake_parse_arguments(PARSE_ARGV 1 APP "" "INSTANCE_NAME;VINC_BUILD_CONFIG;STARTUP_SCRIPT" "")
    if(APP_UNPARSED_ARGUMENTS OR APP_KEYWORDS_MISSING_VALUES OR
            NOT APP_INSTANCE_NAME OR NOT APP_VINC_BUILD_CONFIG)
        message(FATAL_ERROR "vinc_add_app requires INSTANCE_NAME and VINC_BUILD_CONFIG; optional STARTUP_SCRIPT")
    endif()
    if(NOT target MATCHES "^[A-Za-z_][A-Za-z0-9_-]*$")
        message(FATAL_ERROR "Application target must be an ASCII identifier (hyphens allowed)")
    endif()
    string(LENGTH "${APP_INSTANCE_NAME}" name_length)
    if(NOT APP_INSTANCE_NAME MATCHES "^[a-z0-9_-]+$" OR name_length GREATER 48)
        message(FATAL_ERROR "INSTANCE_NAME requires 1..48 lowercase ASCII letters, digits, _ or -")
    endif()
    foreach(component ui bag network control_api)
        if(NOT TARGET vinc::${component})
            message(FATAL_ERROR "App ${target} requires the official ${component} SDK capability")
        endif()
    endforeach()
    vinc_app_material(material)
    vinc_prepare_installed_messages()
    vinc_check_app_path("${CMAKE_CURRENT_BINARY_DIR}")
    set(generated "${CMAKE_CURRENT_BINARY_DIR}/${target}_generated/$<CONFIG>")
    set(entry "${target}_vinc_entry")
    add_executable(${entry} EXCLUDE_FROM_ALL "${material_MAIN}")
    vinc_enable_msvc_utf8_link(${entry})
    target_link_libraries(${entry} PRIVATE vinc::shell vinc::module_runtime vinc::control_api)
    # Both source and installed Apps use UI error metadata without linking HTTP.
    if(TARGET vinc_ui_errors)
        target_link_libraries(${entry} PRIVATE vinc_ui_errors)
    else()
        target_link_libraries(${entry} PRIVATE vinc::ui_errors)
    endif()
    target_compile_definitions(${entry} PRIVATE VINC_STARTUP_UI_ERRORS VINC_COMPOSED_APP VINC_DEPLOYED_APP)
    target_include_directories(${entry} PRIVATE "${generated}")
    set_target_properties(${entry} PROPERTIES
        CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"
        RUNTIME_OUTPUT_DIRECTORY "${generated}/entry")
    if(MSVC)
        target_compile_options(${entry} PRIVATE /utf-8)
    endif()
    if(APP_STARTUP_SCRIPT)
        get_filename_component(script "${APP_STARTUP_SCRIPT}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        if(NOT EXISTS "${script}" OR IS_DIRECTORY "${script}")
            message(FATAL_ERROR "Startup script is not a file: ${script}")
        endif()
        vinc_embed_startup(${entry} "${script}")
    endif()

    # A custom target runs after linking on every build, including resource-only
    # edits and repairs. Configuration adds the selected Module dependencies.
    set(directory "$<TARGET_GENEX_EVAL:${target},$<TARGET_PROPERTY:${target},VINC_APP_OUTPUT_DIRECTORY>>")
    add_custom_target(${target} ALL
        COMMAND "$<TARGET_PROPERTY:${target},VINC_APP_CONFIG_INTERPRETER>" -B "${material_DEPLOY}"
            --plan "${generated}/deployment.plan" --output "${directory}"
        VERBATIM)
    add_dependencies(${target} ${entry})
    set_target_properties(${target} PROPERTIES
        VINC_APP_ENTRY "${entry}" VINC_APP_GENERATED "${generated}" VINC_APP_IDENTITY "${APP_INSTANCE_NAME}")
    vinc_set_app_output_directory(${target} "${CMAKE_BINARY_DIR}/output/${target}/$<CONFIG>")

    string(CONCAT config
        "#pragma once\n#include <string_view>\nnamespace vinc::app {\n"
        "inline constexpr std::string_view target_name = \"${target}\";\n"
        "inline constexpr std::string_view instance_name = \"${APP_INSTANCE_NAME}\";\n"
        "inline constexpr bool python_enabled = $<IF:$<BOOL:$<TARGET_PROPERTY:${target},VINC_APP_PYTHON>>,true,false>;\n"
        "}\n")
    file(GENERATE OUTPUT "${generated}/vinc_app_config.hpp" CONTENT "${config}")
    vinc_prepare_official_modules(${target})
    set(python_available FALSE)
    if(EXISTS "${material_PYTHON}/cmake/VincPython.cmake" AND EXISTS "${material_PYBIND}/CMakeLists.txt")
        set(python_available TRUE)
    endif()
    vinc_register_app_configuration(${target}
        CONFIG "${APP_VINC_BUILD_CONFIG}" TOOL_DIRECTORY "${material_CONFIGURATION}"
        UI_AVAILABLE TRUE BAG_AVAILABLE TRUE PYTHON_AVAILABLE "${python_available}")
    vinc_prepare_app_features(${target} "${python_available}")
    set_property(GLOBAL APPEND PROPERTY VINC_APPLICATION_TARGETS "${target}")
    get_property(scheduled GLOBAL PROPERTY VINC_APPLICATIONS_SCHEDULED)
    if(NOT scheduled)
        set_property(GLOBAL PROPERTY VINC_APPLICATIONS_SCHEDULED TRUE)
        # Configuration was scheduled first; both passes see all registered Apps.
        cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL vinc_finalize_applications)
    endif()
endfunction()

# Dependency subdirectories cannot be created during CMake deferred execution.
# Read only feature choices here; final resolution validates registered Modules.
function(vinc_prepare_app_features app python_available)
    foreach(name FILE TOOL OUTPUT INTERPRETER)
        get_target_property(${name} ${app} VINC_APP_CONFIG_${name})
    endforeach()
    set(available n)
    if(python_available)
        set(available y)
    endif()
    execute_process(COMMAND "${INTERPRETER}" -B "${TOOL}/configure.py"
        --config "${FILE}" --require-file --preflight --output "${OUTPUT}/preflight"
        --python-available "${available}"
        RESULT_VARIABLE result OUTPUT_VARIABLE summary ERROR_VARIABLE errors ENCODING UTF-8)
    if(NOT result STREQUAL "0")
        message(FATAL_ERROR "App ${app}: ${summary}${errors}")
    endif()
    include("${OUTPUT}/preflight/features.cmake")
    vinc_get_app_target(${app} entry)
    target_include_directories(${entry} PRIVATE "${OUTPUT}/preflight")
    if(VINC_APP_PYTHON)
        vinc_select_module_python(${app})
        vinc_prepare_app_python(${app})
    endif()
endfunction()

# Official adapters are not selectable project-wide Modules. UI is App-local.
function(vinc_prepare_official_modules app)
    vinc_app_material(material)
    get_target_property(generated ${app} VINC_APP_GENERATED)
    get_property(bag GLOBAL PROPERTY VINC_APP_BAG_TARGET)
    if(NOT bag)
        set(bag vinc_app_bag_recorder)
        vinc_add_module_plugin(${bag} "${material_BAG}/recorder_module.cpp")
        if(MSVC)
            target_compile_options(${bag} PRIVATE /utf-8)
        endif()
        # Generation supplies only the lightweight hash/name header to Recorder;
        # the adapter includes no concrete message classes or typed visitor.
        target_link_libraries(${bag} PRIVATE vinc::sdk vinc::bag vinc::messages)
        set_target_properties(${bag} PROPERTIES EXCLUDE_FROM_ALL TRUE
            VINC_MODULE_TYPE bagRecorder VINC_STOP_TIMEOUT_CONFIG bag_stop_timeout
            VINC_SYSTEM_MODULE_NAME recorder)
        set_property(GLOBAL PROPERTY VINC_APP_BAG_TARGET "${bag}")
    endif()
    # One adapter binary can be deployed to every App. Its identity, VID and
    # listener settings arrive from that App's Manager at process startup.
    get_property(network GLOBAL PROPERTY VINC_APP_NETWORK_TARGET)
    if(NOT network)
        set(network vinc_app_network)
        vinc_add_module_plugin(${network} "${material_NETWORK}/network_module.cpp")
        if(MSVC)
            target_compile_options(${network} PRIVATE /utf-8)
        elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # The Host injects services through the entry table. No undefined
            # Host symbol should survive until dlopen (e.g. a stale SDK archive).
            target_link_options(${network} PRIVATE "LINKER:-z,defs")
        endif()
        target_link_libraries(${network} PRIVATE vinc::sdk vinc::network vinc::messages)
        set_target_properties(${network} PROPERTIES EXCLUDE_FROM_ALL TRUE
            VINC_MODULE_TYPE vincNetwork VINC_SYSTEM_MODULE_NAME network)
        set_property(GLOBAL PROPERTY VINC_APP_NETWORK_TARGET "${network}")
    endif()
    # Like Network, the shared adapter receives identity from its own App.
    get_property(control GLOBAL PROPERTY VINC_APP_CONTROL_TARGET)
    if(NOT control)
        set(control vinc_app_control)
        vinc_add_module_plugin(${control} "${material_CONTROL}/control_module.cpp")
        if(MSVC)
            target_compile_options(${control} PRIVATE /utf-8)
        elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_link_options(${control} PRIVATE "LINKER:-z,defs")
        endif()
        target_link_libraries(${control} PRIVATE vinc::sdk vinc::control_api)
        set_target_properties(${control} PROPERTIES EXCLUDE_FROM_ALL TRUE
            VINC_MODULE_TYPE vincControl VINC_SYSTEM_MODULE_NAME control)
        set_property(GLOBAL PROPERTY VINC_APP_CONTROL_TARGET "${control}")
    endif()
    set(ui "${app}_vinc_ui")
    vinc_add_module_plugin(${ui} "${material_UI}/ui_module.cpp"
        "${material_UI}/topic_monitor.cpp" "${material_UI}/graph.cpp")
    if(MSVC)
        target_compile_options(${ui} PRIVATE /utf-8)
    endif()
    target_link_libraries(${ui} PRIVATE vinc::sdk vinc::ui vinc::messages)
    if(material_SOURCE)
        target_link_libraries(${ui} PRIVATE vinc_ui_json)
    else()
        target_link_libraries(${ui} PRIVATE vinc::detail_ui_json)
    endif()
    target_compile_definitions(${ui} PRIVATE VINC_COMPOSED_APP)
    target_include_directories(${ui} PRIVATE "${generated}")
    set_target_properties(${ui} PROPERTIES EXCLUDE_FROM_ALL TRUE
        VINC_MODULE_TYPE webUi VINC_STOP_TIMEOUT_CONFIG ui_stop_timeout
        VINC_SYSTEM_MODULE_NAME ui VINC_SYSTEM_MODULE_TOGGLE TRUE)
    file(GENERATE OUTPUT "${generated}/vinc_ui_paths.hpp" CONTENT [=[
#pragma once
inline constexpr auto vinc_ui_default_root = "runtime/ui";
inline constexpr auto vinc_ui_extension_root = "extensions/ui";
]=])
    set_property(TARGET ${app} PROPERTY VINC_APP_OFFICIAL_MODULE_TARGETS "${bag};${ui};${network};${control}")
endfunction()

function(vinc_prepare_app_python app)
    vinc_app_material(material)
    if(NOT TARGET vinc_python_native)
        include("${material_PYTHON}/cmake/VincPython.cmake")
        set(options)
        if(material_SOURCE)
            list(APPEND options SOURCE_CHECKOUT)
        endif()
        vinc_build_python_bindings(vinc_python_native "${material_PYTHON}" "${material_PYBIND}"
            "${CMAKE_BINARY_DIR}/vinc-python/$<CONFIG>/vinc" ${options})
        set_property(TARGET vinc_python_native PROPERTY EXCLUDE_FROM_ALL TRUE)
    endif()
    get_target_property(source vinc_python_native VINC_PYTHON_SOURCE_ROOT)
    get_target_property(interpreter vinc_python_native VINC_PYTHON_ABI_EXECUTABLE)
    if(NOT source STREQUAL material_PYTHON)
        message(FATAL_ERROR "App ${app}: cannot reuse foreign Python binding target")
    endif()
    set(selected_identity "${VINC_SELECTED_PYTHON}")
    if(WIN32)
        string(TOLOWER "${selected_identity}" selected_identity)
        string(TOLOWER "${interpreter}" interpreter)
    endif()
    if(NOT selected_identity STREQUAL interpreter)
        message(FATAL_ERROR "Apps in one build must use the same Python ABI interpreter")
    endif()
    # Source-only tests attach once, after an App has requested the binding.
    if(material_SOURCE AND BUILD_TESTING AND NOT TARGET module_python_tests)
        set(Python_EXECUTABLE "${interpreter}")
        get_target_property(python_package vinc_python_native VINC_PYTHON_DIRECTORY)
        add_subdirectory("${material_PYTHON}/tests" "${CMAKE_BINARY_DIR}/python-tests")
    endif()
    set_property(TARGET ${app} PROPERTY VINC_APP_PYTHON_TARGET vinc_python_native)
    add_dependencies(${app} vinc_python_native)
endfunction()

function(vinc_finalize_applications)
    get_property(apps GLOBAL PROPERTY VINC_APPLICATION_TARGETS)
    foreach(app IN LISTS apps)
        get_target_property(modules ${app} VINC_APP_MODULE_TARGETS)
        get_target_property(generated ${app} VINC_APP_GENERATED)
        vinc_render_module_catalog(body DEPLOYED ${modules})
        set(catalog "#pragma once\n#include <vinc/module/detail/manager_access.hpp>\n#include <vinc/config.hpp>\nnamespace vinc {\ninline Result<void> register_built_modules(ModuleManager& manager, const std::filesystem::path& directory) {\n${body}    return {};\n}\n}\n")
        file(GENERATE OUTPUT "${generated}/module_catalog.hpp" CONTENT "${catalog}")
        vinc_deploy_application(${app})
    endforeach()
endfunction()

# Each plan is plain UTF-8 data. Build consumes the inputs once and records the
# result. Install validates and publishes that snapshot without revisiting them.
function(vinc_deploy_application app)
    vinc_app_material(material)
    vinc_get_app_target(${app} entry)
    vinc_get_app_directory(${app} output)
    get_target_property(generated ${app} VINC_APP_GENERATED)
    get_target_property(identity ${app} VINC_APP_IDENTITY)
    get_target_property(modules ${app} VINC_APP_MODULE_TARGETS)
    get_target_property(with_python ${app} VINC_APP_PYTHON)
    get_target_property(deploy_python ${app} VINC_APP_CONFIG_INTERPRETER)
    foreach(name material_DEPLOY material_UI_SOURCE material_TCL_SOURCE material_LICENSE_SOURCE deploy_python)
        vinc_check_app_path("${${name}}")
    endforeach()

    # Finalization sees late output overrides. Pass the literal property to
    # Python, leaving configuration-dependent components for deployment.
    set(plan "${generated}/deployment.plan")
    get_target_property(output_template ${app} VINC_APP_OUTPUT_DIRECTORY)
    set(preflight_timeout_seconds 30)
    execute_process(COMMAND "${deploy_python}" -I -B -X utf8 "${material_DEPLOY}"
        --preflight "${app}" --plan "${plan}" --output "${output_template}"
        RESULT_VARIABLE status ERROR_VARIABLE errors ENCODING UTF-8 TIMEOUT ${preflight_timeout_seconds})
    if(NOT status STREQUAL "0")
        message(FATAL_ERROR "App ${app} deployment preflight failed (${status}):\n${errors}")
    endif()

    set(executable "${app}${CMAKE_EXECUTABLE_SUFFIX}")
    set(config "$<IF:$<STREQUAL:$<CONFIG>,>,NoConfig,$<CONFIG>>")
    set(tcl "${material_TCL_SOURCE}")
    string(CONCAT contents
        "VINC-PLAN-2\t${app}\t${identity}\t${config}\t${executable}\n"
        "file\t$<TARGET_FILE:${entry}>\t${executable}\n"
        "tree\t${tcl}/library\truntime/lib/tcl9.1\n"
        "file\t${tcl}/license.terms\truntime/lib/tcl9.1/license.terms\n"
        "file\t${tcl}/utf8proc/LICENSE.md\truntime/lib/tcl9.1/licenses/utf8proc.txt\n"
        "file\t${tcl}/libtommath/LICENSE\truntime/lib/tcl9.1/licenses/libtommath.txt\n"
        "file\t${tcl}/compat/zlib/LICENSE\truntime/lib/tcl9.1/licenses/zlib.txt\n"
        "ui\t${material_UI_SOURCE}\truntime/ui\n")
    foreach(name LICENSE NOTICE THIRD_PARTY_NOTICES.txt)
        string(APPEND contents "file\t${material_LICENSE_SOURCE}/${name}\truntime/licenses/open-vinc/${name}\n")
    endforeach()
    foreach(module IN LISTS modules)
        get_target_property(type ${module} VINC_MODULE_TYPE)
        get_target_property(kind ${module} VINC_MODULE_KIND)
        if(kind STREQUAL "python")
            get_target_property(sources ${module} VINC_PYTHON_MODULE_SOURCES)
            get_target_property(paths ${module} VINC_PYTHON_MODULE_PATHS)
            foreach(source path IN ZIP_LISTS sources paths)
                string(APPEND contents "file\t${source}\truntime/modules/python/${type}/${path}\n")
            endforeach()
        else()
            set(destination "runtime/modules/native/${type}/$<TARGET_FILE_NAME:${module}>")
            string(APPEND contents "file\t$<TARGET_FILE:${module}>\t${destination}\n")
        endif()
    endforeach()
    if(with_python)
        get_target_property(binding ${app} VINC_APP_PYTHON_TARGET)
        get_target_property(python_source ${binding} VINC_PYTHON_DIRECTORY)
        get_target_property(resources ${binding} VINC_PYTHON_RESOURCES)
        foreach(relative IN LISTS resources)
            string(APPEND contents "file\t${python_source}/${relative}\truntime/python/vinc/${relative}\n")
        endforeach()
    endif()
    file(GENERATE OUTPUT "${plan}" CONTENT "${contents}")

    # DESTDIR and --prefix take effect at install time. The build output is
    # fixed at generation time, including late App-specific overrides.
    string(CONCAT install_code
        "execute_process(COMMAND [==[${deploy_python}]==] -B [==[${material_DEPLOY}]==]\n"
        "    --plan [==[${plan}]==] --output [==[${output}]==]\n"
        "    --install \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${app}\"\n"
        "    COMMAND_ERROR_IS_FATAL ANY)\n")
    file(GENERATE OUTPUT "${generated}/install.cmake" CONTENT "${install_code}")
    install(SCRIPT "${generated}/install.cmake" COMPONENT "VincApp_${app}")
endfunction()
