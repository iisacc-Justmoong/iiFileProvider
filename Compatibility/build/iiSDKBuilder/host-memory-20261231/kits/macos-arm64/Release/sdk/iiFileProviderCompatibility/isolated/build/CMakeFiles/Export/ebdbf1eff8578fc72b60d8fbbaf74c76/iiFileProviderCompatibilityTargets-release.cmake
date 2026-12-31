#----------------------------------------------------------------
# Generated CMake target import file for configuration "Release".
#----------------------------------------------------------------

# Commands may need to know the format version.
set(CMAKE_IMPORT_FILE_VERSION 1)

# Import target "iiFileProvider::Compatibility" for configuration "Release"
set_property(TARGET iiFileProvider::Compatibility APPEND PROPERTY IMPORTED_CONFIGURATIONS RELEASE)
set_target_properties(iiFileProvider::Compatibility PROPERTIES
  IMPORTED_LOCATION_RELEASE "${_IMPORT_PREFIX}/lib/libiiFileProviderCompatibility.dylib"
  IMPORTED_SONAME_RELEASE "@rpath/libiiFileProviderCompatibility.dylib"
  )

list(APPEND _cmake_import_check_targets iiFileProvider::Compatibility )
list(APPEND _cmake_import_check_files_for_iiFileProvider::Compatibility "${_IMPORT_PREFIX}/lib/libiiFileProviderCompatibility.dylib" )

# Commands beyond this point should not need to know the version.
set(CMAKE_IMPORT_FILE_VERSION)
