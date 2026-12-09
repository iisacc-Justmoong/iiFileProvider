# Isolated installation and consumer test; no user installation is modified.
string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef _id)
set(_root "${BINARY_ROOT}/document-workflows-consumer-${_id}")
if(EXISTS "${_root}")
    message(FATAL_ERROR "Refusing to reuse another consumer workspace")
endif()
file(MAKE_DIRECTORY "${_root}")
set(_prefix "${_root}/prefix")
function(run_checked)
    execute_process(COMMAND ${ARGV} RESULT_VARIABLE _status OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
    if(NOT _status EQUAL 0)
        message(FATAL_ERROR "Installed document workflow check failed (${_status}):\n${_out}\n${_err}")
    endif()
endfunction()
run_checked("${CMAKE_COMMAND}" --install "${BINARY_ROOT}" --prefix "${_prefix}")
run_checked("${CMAKE_COMMAND}" -S "${SOURCE_ROOT}/tests/document_workflows_consumer" -B "${_root}/consumer/build"
    "-DCMAKE_PREFIX_PATH=${_prefix}" "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}"
    -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF)
run_checked("${CMAKE_COMMAND}" --build "${_root}/consumer/build" --parallel 2)
if(WIN32)
    set(ENV{PATH} "${_prefix}/bin;$ENV{PATH}")
    set(_library "${_prefix}/bin/${LIBRARY_NAME}")
else()
    unset(ENV{DYLD_LIBRARY_PATH})
    unset(ENV{DYLD_FRAMEWORK_PATH})
    unset(ENV{DYLD_FALLBACK_LIBRARY_PATH})
    unset(ENV{DYLD_VERSIONED_LIBRARY_PATH})
    set(_library "${_prefix}/lib/${LIBRARY_NAME}")
endif()
run_checked("${CTEST_COMMAND}" --test-dir "${_root}/consumer/build" --output-on-failure)
run_checked("${CMAKE_COMMAND}" -E env "IIFILEPROVIDER_NATIVE_LIBRARY=${_library}"
    "${PYTHON}" -B "${SOURCE_ROOT}/tests/resource_runner.py"
    "${_prefix}/share/iiFileProvider/python" "${SOURCE_ROOT}/resources"
    "${PYTHON}" -B "${SOURCE_ROOT}/tests/test_document_workflows.py")
# This random directory is exclusively owned by this successful test.
file(REMOVE_RECURSE "${_root}")
