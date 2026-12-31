# Append provider-owned Java sources to the native Android package. The
# application owns its manifest and may supply other Java source roots.
function(iiFileProvider_add_android_storage target)
    if(NOT ANDROID)
        return()
    endif()
    if(NOT TARGET iiFileProvider::iiFileProvider)
        find_package(iiFileProvider 0.11.1 CONFIG REQUIRED)
    endif()
    target_link_libraries(${target} PRIVATE iiFileProvider::iiFileProvider)
    set_property(TARGET ${target} APPEND PROPERTY ANDROID_JAVA_SOURCE_DIR
        "${iiFileProvider_ANDROID_SOURCE_DIRECTORY}")
endfunction()
