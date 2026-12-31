include_guard(GLOBAL)

# Register source directories now; resolve the complete set after the parent
# project has added its own Modules and schemas.
function(add_message_dir directory)
    if(COMMAND vinc_prepare_installed_messages)
        vinc_prepare_installed_messages()
    endif()
    if(NOT ARGC EQUAL 1)
        message(FATAL_ERROR "add_message_dir requires exactly one directory")
    endif()
    get_filename_component(absolute "${directory}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    if(NOT IS_DIRECTORY "${absolute}")
        message(FATAL_ERROR "Message directory does not exist: ${absolute}")
    endif()
    # CMake 3.21 on Windows can terminate in file(REAL_PATH) for a Unicode
    # SDK prefix. Keep canonical directory deduplication on the absolute path.
    get_filename_component(canonical "${absolute}" REALPATH)
    get_property(directories GLOBAL PROPERTY VINC_MESSAGE_DIRECTORIES)
    if(NOT canonical IN_LIST directories)
        set_property(GLOBAL APPEND PROPERTY VINC_MESSAGE_DIRECTORIES "${canonical}")
    endif()
endfunction()

# Ninja reads the previous compiler depfiles before Ribosome runs. Keep headers
# about to be removed on the generator's edge so its restat also invalidates
# direct includes on the first build after a schema is deleted.
function(_vinc_previous_message_headers result output)
    set(paths "${output}")
    if(output MATCHES "[$]<CONFIG>")
        set(paths)
        foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
            string(REPLACE "$<CONFIG>" "${config}" path "${output}")
            list(APPEND paths "${path}")
        endforeach()
    endif()

    set(headers)
    foreach(path IN LISTS paths)
        if(IS_SYMLINK "${path}")
            continue()
        endif()
        file(GLOB previous LIST_DIRECTORIES false RELATIVE "${path}" "${path}/*.hpp")
        foreach(name IN LISTS previous)
            if(name MATCHES "^[A-Za-z][A-Za-z0-9_]*[.]hpp$")
                list(APPEND headers "${output}/${name}")
            endif()
        endforeach()
    endforeach()
    set(${result} "${headers}" PARENT_SCOPE)
endfunction()

function(vinc_finalize_messages)
    get_property(directories GLOBAL PROPERTY VINC_MESSAGE_DIRECTORIES)
    get_property(output GLOBAL PROPERTY VINC_MESSAGE_OUTPUT)
    get_property(template GLOBAL PROPERTY VINC_MESSAGE_TEMPLATE)
    get_property(generator GLOBAL PROPERTY VINC_MESSAGE_GENERATOR)
    if(NOT generator)
        set(generator ribosome)
    endif()
    set(arguments)
    set(outputs "${output}/all_messages.hpp" "${output}/message_types.hpp" "${output}/message_names.hpp")
    set(names all_messages message_types message_names)
    foreach(directory IN LISTS directories)
        list(APPEND arguments --input "${directory}")
        # Track additions/removals as well as contents. Schemas are deliberately
        # non-recursive: each directory is an explicit registration boundary.
        file(GLOB inputs LIST_DIRECTORIES false CONFIGURE_DEPENDS "${directory}/*.msg")
        foreach(input IN LISTS inputs)
            # Windows globbing ignores case; Ribosome accepts the literal .msg suffix.
            if(NOT input MATCHES "[.]msg$")
                continue()
            endif()
            get_filename_component(name "${input}" NAME_WE)
            string(TOLOWER "${name}" key)
            if(key IN_LIST names)
                message(FATAL_ERROR "Duplicate or reserved message name '${name}': ${input}")
            endif()
            list(APPEND names "${key}")
            list(APPEND outputs "${output}/${name}.hpp")
        endforeach()
    endforeach()
    if(CMAKE_GENERATOR MATCHES "^Ninja")
        _vinc_previous_message_headers(previous "${output}")
        list(APPEND outputs ${previous})
        list(REMOVE_DUPLICATES outputs)
    endif()
    # One writer validates the entire set on every build, including missing or
    # damaged outputs. Ribosome preserves mtimes for byte-identical byproducts.
    add_custom_target(generate_messages
        COMMAND $<TARGET_FILE:${generator}> ${arguments}
            --output "${output}" --template "${template}"
        BYPRODUCTS ${outputs}
        DEPENDS ${generator}
        COMMENT "Ribosome: generate all registered message directories"
        VERBATIM)
    add_dependencies(vinc_messages generate_messages)
    if(TARGET vinc_message_headers)
        add_dependencies(vinc_message_headers generate_messages)
    endif()
endfunction()
