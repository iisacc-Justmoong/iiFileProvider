# Install script for directory: /Volumes/Workspace/SDK/iiFileProvider/example/CoreIO

# Set the install prefix
if(NOT DEFINED CMAKE_INSTALL_PREFIX)
  set(CMAKE_INSTALL_PREFIX "/Volumes/Workspace/SDK/iiFileProvider/example/CoreIO/build/iiSDKBuilder/host-refresh-20261227/kits/macos-arm64/Release/prefix/iiFileProviderCoreIO")
endif()
string(REGEX REPLACE "/$" "" CMAKE_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}")

# Set the install configuration name.
if(NOT DEFINED CMAKE_INSTALL_CONFIG_NAME)
  if(BUILD_TYPE)
    string(REGEX REPLACE "^[^A-Za-z0-9_]+" ""
           CMAKE_INSTALL_CONFIG_NAME "${BUILD_TYPE}")
  else()
    set(CMAKE_INSTALL_CONFIG_NAME "Release")
  endif()
  message(STATUS "Install configuration: \"${CMAKE_INSTALL_CONFIG_NAME}\"")
endif()

# Set the component getting installed.
if(NOT CMAKE_INSTALL_COMPONENT)
  if(COMPONENT)
    message(STATUS "Install component: \"${COMPONENT}\"")
    set(CMAKE_INSTALL_COMPONENT "${COMPONENT}")
  else()
    set(CMAKE_INSTALL_COMPONENT)
  endif()
endif()

# Is this installation the result of a crosscompile?
if(NOT DEFINED CMAKE_CROSSCOMPILING)
  set(CMAKE_CROSSCOMPILING "FALSE")
endif()

# Set path to fallback-tool for dependency-resolution.
if(NOT DEFINED CMAKE_OBJDUMP)
  set(CMAKE_OBJDUMP "/usr/bin/objdump")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE SHARED_LIBRARY FILES "/Volumes/Workspace/SDK/iiFileProvider/example/CoreIO/build/iiSDKBuilder/host-refresh-20261227/kits/macos-arm64/Release/sdk/iiFileProviderCoreIO/isolated/build/libiiFileProviderCoreIO.dylib")
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libiiFileProviderCoreIO.dylib" AND
     NOT IS_SYMLINK "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libiiFileProviderCoreIO.dylib")
    execute_process(COMMAND /usr/bin/install_name_tool
      -delete_rpath "/Volumes/Workspace/SDK/iiSDKCore/build/iiSDKBuilder/host-refresh-20261227/kits/macos-arm64/Release/prefix/iiSDKCore/lib"
      -delete_rpath "/Volumes/Workspace/SDK/iiFileProvider/build/iiSDKBuilder/host-refresh-20261227/kits/macos-arm64/Release/prefix/iiFileProvider/lib"
      -add_rpath "@loader_path"
      "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libiiFileProviderCoreIO.dylib")
    if(CMAKE_INSTALL_DO_STRIP)
      execute_process(COMMAND "/usr/bin/strip" -x "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libiiFileProviderCoreIO.dylib")
    endif()
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include" TYPE FILE FILES "/Volumes/Workspace/SDK/iiFileProvider/example/CoreIO/App/iiFileProviderCoreIO.h")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/cmake/iiFileProviderCoreIO/iiFileProviderCoreIOTargets.cmake")
    file(DIFFERENT _cmake_export_file_changed FILES
         "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/cmake/iiFileProviderCoreIO/iiFileProviderCoreIOTargets.cmake"
         "/Volumes/Workspace/SDK/iiFileProvider/example/CoreIO/build/iiSDKBuilder/host-refresh-20261227/kits/macos-arm64/Release/sdk/iiFileProviderCoreIO/isolated/build/CMakeFiles/Export/13c00be5c763f4f258e9769dfdd4ac09/iiFileProviderCoreIOTargets.cmake")
    if(_cmake_export_file_changed)
      file(GLOB _cmake_old_config_files "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/cmake/iiFileProviderCoreIO/iiFileProviderCoreIOTargets-*.cmake")
      if(_cmake_old_config_files)
        string(REPLACE ";" ", " _cmake_old_config_files_text "${_cmake_old_config_files}")
        message(STATUS "Old export file \"$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/cmake/iiFileProviderCoreIO/iiFileProviderCoreIOTargets.cmake\" will be replaced.  Removing files [${_cmake_old_config_files_text}].")
        unset(_cmake_old_config_files_text)
        file(REMOVE ${_cmake_old_config_files})
      endif()
      unset(_cmake_old_config_files)
    endif()
    unset(_cmake_export_file_changed)
  endif()
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib/cmake/iiFileProviderCoreIO" TYPE FILE FILES "/Volumes/Workspace/SDK/iiFileProvider/example/CoreIO/build/iiSDKBuilder/host-refresh-20261227/kits/macos-arm64/Release/sdk/iiFileProviderCoreIO/isolated/build/CMakeFiles/Export/13c00be5c763f4f258e9769dfdd4ac09/iiFileProviderCoreIOTargets.cmake")
  if(CMAKE_INSTALL_CONFIG_NAME MATCHES "^([Rr][Ee][Ll][Ee][Aa][Ss][Ee])$")
    file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib/cmake/iiFileProviderCoreIO" TYPE FILE FILES "/Volumes/Workspace/SDK/iiFileProvider/example/CoreIO/build/iiSDKBuilder/host-refresh-20261227/kits/macos-arm64/Release/sdk/iiFileProviderCoreIO/isolated/build/CMakeFiles/Export/13c00be5c763f4f258e9769dfdd4ac09/iiFileProviderCoreIOTargets-release.cmake")
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib/cmake/iiFileProviderCoreIO" TYPE FILE FILES
    "/Volumes/Workspace/SDK/iiFileProvider/example/CoreIO/build/iiSDKBuilder/host-refresh-20261227/kits/macos-arm64/Release/sdk/iiFileProviderCoreIO/isolated/build/iiFileProviderCoreIOConfig.cmake"
    "/Volumes/Workspace/SDK/iiFileProvider/example/CoreIO/build/iiSDKBuilder/host-refresh-20261227/kits/macos-arm64/Release/sdk/iiFileProviderCoreIO/isolated/build/iiFileProviderCoreIOConfigVersion.cmake"
    )
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/share/iiFileProviderCoreIO" TYPE FILE FILES "/Volumes/Workspace/SDK/iiFileProvider/example/CoreIO/README.md")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/iisdk" TYPE FILE FILES "/Volumes/Workspace/SDK/iiFileProvider/cmake/../src/ModuleImports/iiFileProvider")
endif()

string(REPLACE ";" "\n" CMAKE_INSTALL_MANIFEST_CONTENT
       "${CMAKE_INSTALL_MANIFEST_FILES}")
if(CMAKE_INSTALL_LOCAL_ONLY)
  file(WRITE "/Volumes/Workspace/SDK/iiFileProvider/example/CoreIO/build/iiSDKBuilder/host-refresh-20261227/kits/macos-arm64/Release/sdk/iiFileProviderCoreIO/isolated/build/install_local_manifest.txt"
     "${CMAKE_INSTALL_MANIFEST_CONTENT}")
endif()
if(CMAKE_INSTALL_COMPONENT)
  if(CMAKE_INSTALL_COMPONENT MATCHES "^[a-zA-Z0-9_.+-]+$")
    set(CMAKE_INSTALL_MANIFEST "install_manifest_${CMAKE_INSTALL_COMPONENT}.txt")
  else()
    string(MD5 CMAKE_INST_COMP_HASH "${CMAKE_INSTALL_COMPONENT}")
    set(CMAKE_INSTALL_MANIFEST "install_manifest_${CMAKE_INST_COMP_HASH}.txt")
    unset(CMAKE_INST_COMP_HASH)
  endif()
else()
  set(CMAKE_INSTALL_MANIFEST "install_manifest.txt")
endif()

if(NOT CMAKE_INSTALL_LOCAL_ONLY)
  file(WRITE "/Volumes/Workspace/SDK/iiFileProvider/example/CoreIO/build/iiSDKBuilder/host-refresh-20261227/kits/macos-arm64/Release/sdk/iiFileProviderCoreIO/isolated/build/${CMAKE_INSTALL_MANIFEST}"
     "${CMAKE_INSTALL_MANIFEST_CONTENT}")
endif()
