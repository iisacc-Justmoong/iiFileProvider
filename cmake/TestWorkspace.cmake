# Catalog can otherwise bind to another package's Native library with the
# same install name. Apply the selected build to both direct tests and CLI
# children of the Python runner, without changing the caller's environment.
function(iifp_fixture_libraries name)
    if(APPLE AND NOT IOS AND TARGET iiFileProviderCatalog AND TARGET iiFileProviderNative)
        set_property(TEST "${name}" APPEND PROPERTY ENVIRONMENT_MODIFICATION
            "DYLD_LIBRARY_PATH=path_list_prepend:$<TARGET_FILE_DIR:iiFileProviderCatalog>"
            "DYLD_LIBRARY_PATH=path_list_prepend:$<TARGET_FILE_DIR:iiFileProviderNative>")
    endif()
endfunction()

# Preserve direct target/emulator handling when tests are cross-compiled.
function(iifp_fixture_test name target)
    if(CMAKE_CROSSCOMPILING)
        set(_args)
        foreach(_arg IN LISTS ARGN)
            string(REPLACE "@WORK@" "${CMAKE_CURRENT_BINARY_DIR}" _arg "${_arg}")
            list(APPEND _args "${_arg}")
        endforeach()
        add_test(NAME "${name}" COMMAND "${target}" ${_args})
    else()
        add_test(NAME "${name}" COMMAND ${_iifp_test_runner} "$<TARGET_FILE:${target}>" ${ARGN})
        iifp_fixture_libraries("${name}")
    endif()
endfunction()

function(iifp_python_fixture_test name)
    if(CMAKE_CROSSCOMPILING)
        set(_args)
        foreach(_arg IN LISTS ARGN)
            string(REPLACE "@WORK@" "${CMAKE_CURRENT_BINARY_DIR}" _arg "${_arg}")
            list(APPEND _args "${_arg}")
        endforeach()
        add_test(NAME "${name}" COMMAND "${Python3_EXECUTABLE}" -B ${_args})
    else()
        add_test(NAME "${name}" COMMAND ${_iifp_test_runner} "${Python3_EXECUTABLE}" -B ${ARGN})
        iifp_fixture_libraries("${name}")
    endif()
endfunction()
