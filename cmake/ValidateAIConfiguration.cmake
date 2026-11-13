# @file ValidateAIConfiguration.cmake
# @brief Keep personal AI connection settings out of builds and Windows installers.
# @author Codex
# @date 2026-11-13

include_guard(GLOBAL)

# Require blank connection defaults before Qt compiles the metadata into the executable.
function(qgc_validate_ai_defaults metadata_file)
    file(READ "${metadata_file}" AI_METADATA)
    string(JSON FACT_COUNT LENGTH "${AI_METADATA}" "QGC.MetaData.Facts")
    if(FACT_COUNT EQUAL 0)
        message(FATAL_ERROR "AI connection metadata is missing required defaults.")
    endif()
    math(EXPR LAST_FACT "${FACT_COUNT} - 1")
    set(CONNECTION_FIELDS providerPreset endpointUrl modelName apiKey)
    set(REQUIRED_DEFAULTS ${CONNECTION_FIELDS})
    foreach(INDEX RANGE ${LAST_FACT})
        string(JSON FACT_NAME GET "${AI_METADATA}" "QGC.MetaData.Facts" ${INDEX} name)
        if(NOT FACT_NAME IN_LIST CONNECTION_FIELDS)
            continue()
        endif()
        string(JSON DEFAULT_VALUE GET "${AI_METADATA}" "QGC.MetaData.Facts" ${INDEX} default)
        string(JSON DEFAULT_TYPE TYPE "${AI_METADATA}" "QGC.MetaData.Facts" ${INDEX} default)
        if(FACT_NAME STREQUAL "providerPreset")
            # Custom is value 4 in the public provider enum; other presets fill an endpoint.
            if(NOT DEFAULT_TYPE STREQUAL "NUMBER" OR NOT DEFAULT_VALUE STREQUAL "4")
                message(FATAL_ERROR "AI provider default must be Custom (4).")
            endif()
        elseif(NOT DEFAULT_TYPE STREQUAL "STRING" OR NOT DEFAULT_VALUE STREQUAL "")
            # Never echo a rejected default: it might contain a real credential.
            message(FATAL_ERROR "AI ${FACT_NAME} default must be an empty string.")
        endif()
        list(REMOVE_ITEM REQUIRED_DEFAULTS "${FACT_NAME}")
    endforeach()
    if(REQUIRED_DEFAULTS)
        message(FATAL_ERROR "AI connection metadata is missing required defaults.")
    endif()
endfunction()

# Inspect staging only; user profiles on the developer's computer are never changed.
function(qgc_validate_windows_package package_directory)
    if(NOT IS_DIRECTORY "${package_directory}")
        message(FATAL_ERROR "Windows package staging directory does not exist.")
    endif()
    file(GLOB_RECURSE PACKAGE_FILES LIST_DIRECTORIES FALSE "${package_directory}/*")
    foreach(PACKAGE_FILE IN LISTS PACKAGE_FILES)
        get_filename_component(FILE_NAME "${PACKAGE_FILE}" NAME)
        string(TOLOWER "${FILE_NAME}" LOWER_NAME)
        if(LOWER_NAME MATCHES "^qgroundcontrol.*[.]ini([.].*)?$")
            message(FATAL_ERROR "Remove QGC user settings from package staging: ${PACKAGE_FILE}")
        endif()
        if(LOWER_NAME MATCHES "[.]ini([.].*)?$")
            file(STRINGS "${PACKAGE_FILE}" AI_SETTINGS_SECTION
                REGEX "^[ \t]*\\[AIConsole\\][ \t]*$")
            if(AI_SETTINGS_SECTION)
                message(FATAL_ERROR "Remove AI user settings from package staging: ${PACKAGE_FILE}")
            endif()
        endif()
    endforeach()
endfunction()
