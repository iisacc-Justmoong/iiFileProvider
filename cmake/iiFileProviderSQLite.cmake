include_guard(GLOBAL)

set(_iifp_bundle_sqlite_default OFF)
if(ANDROID OR EMSCRIPTEN OR CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(_iifp_bundle_sqlite_default ON)
endif()
option(IIFILEPROVIDER_USE_BUNDLED_SQLITE
    "Build the pinned SQLite source for targets without a system SQLite SDK"
    ${_iifp_bundle_sqlite_default})
option(IIFILEPROVIDER_SQLITE_QT_FEATURES
    "Enable SQLite query features used by the bundled Qt SQLite driver"
    OFF)
if(IIFILEPROVIDER_SQLITE_QT_FEATURES AND NOT IIFILEPROVIDER_USE_BUNDLED_SQLITE)
    message(FATAL_ERROR "Qt-compatible SQLite features require the bundled SQLite source")
endif()
find_package(Threads REQUIRED)
if(NOT IIFILEPROVIDER_USE_BUNDLED_SQLITE)
    block(SCOPE_FOR VARIABLES)
        set(CMAKE_FIND_FRAMEWORK LAST)
        find_package(SQLite3 3.27 REQUIRED)
    endblock()
    if(NOT TARGET SQLite3::SQLite3)
        add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
    endif()
    return()
endif()

set(_iifp_sqlite_source "${CMAKE_CURRENT_LIST_DIR}/../Native/third_party/sqlite")
# SQLite connections and their allocator state belong to the runtime that
# created them. Shared Apple and Windows components use one common runtime so
# that a connection can cross the SDK boundaries that explicitly accept it.
# On POSIX systems this also preserves SQLite's process-local lock registry.
set(_iifp_sqlite_kind STATIC)
if((APPLE OR WIN32) AND BUILD_SHARED_LIBS)
    set(_iifp_sqlite_kind SHARED)
endif()
add_library(iiFileProviderSQLite3 ${_iifp_sqlite_kind} "${_iifp_sqlite_source}/sqlite3.c")
add_library(SQLite3::SQLite3 ALIAS iiFileProviderSQLite3)
add_library(SQLite::SQLite3 ALIAS iiFileProviderSQLite3)
set_target_properties(iiFileProviderSQLite3 PROPERTIES EXPORT_NAME SQLite3
    POSITION_INDEPENDENT_CODE ON)
if(_iifp_sqlite_kind STREQUAL "STATIC")
    set_target_properties(iiFileProviderSQLite3 PROPERTIES C_VISIBILITY_PRESET hidden)
elseif(WIN32)
    # The exported package carries the import definition to target-based
    # consumers. Explicit export/import is required for SQLite's data symbols
    # as well as its functions; an auto-generated function-only export is not
    # sufficient for all documented SQLite C API uses.
    target_compile_definitions(iiFileProviderSQLite3
        PRIVATE "SQLITE_API=__declspec(dllexport)"
        INTERFACE "SQLITE_API=__declspec(dllimport)")
elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set_target_properties(iiFileProviderSQLite3 PROPERTIES FRAMEWORK TRUE FRAMEWORK_VERSION A
        MACOSX_FRAMEWORK_IDENTIFIER "com.iisacc.iiFileProviderSQLite3")
else()
    set_property(TARGET iiFileProviderSQLite3 APPEND PROPERTY INSTALL_RPATH "@loader_path")
endif()
target_compile_definitions(iiFileProviderSQLite3 PRIVATE
    # Qt's static SQLite driver requests column metadata. Supplying it from
    # the same pinned SQLite avoids pulling a second, partly bound amalgamation
    # into a consumer executable with its own uninitialized allocator state.
    SQLITE_ENABLE_COLUMN_METADATA SQLITE_ENABLE_FTS5 SQLITE_THREADSAFE=1 SQLITE_OMIT_LOAD_EXTENSION)
if(IIFILEPROVIDER_SQLITE_QT_FEATURES)
    # Qt's bundled driver enables these query extensions. Keep them opt-in for
    # consumers that select this shared runtime as the driver's replacement;
    # dynamic extension loading remains intentionally disabled by the provider.
    target_compile_definitions(iiFileProviderSQLite3 PRIVATE
        SQLITE_ENABLE_FTS3 SQLITE_ENABLE_FTS3_PARENTHESIS SQLITE_ENABLE_FTS4
        SQLITE_ENABLE_GEOPOLY SQLITE_ENABLE_MATH_FUNCTIONS SQLITE_ENABLE_RTREE)
endif()
target_include_directories(iiFileProviderSQLite3 PUBLIC
    $<BUILD_INTERFACE:${_iifp_sqlite_source}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/iiFileProvider/sqlite>)
target_link_libraries(iiFileProviderSQLite3 PRIVATE Threads::Threads)
if(EMSCRIPTEN)
    target_compile_options(iiFileProviderSQLite3 PUBLIC -pthread)
    target_compile_options(iiFileProviderSQLite3 PUBLIC "$<$<COMPILE_LANGUAGE:CXX>:-fexperimental-library>")
    target_link_options(iiFileProviderSQLite3 PUBLIC -pthread)
endif()
if(UNIX)
    target_link_libraries(iiFileProviderSQLite3 PRIVATE m)
endif()
install(TARGETS iiFileProviderSQLite3 EXPORT iiFileProviderSQLite3Targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} FRAMEWORK DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES "${_iifp_sqlite_source}/sqlite3.h"
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/iiFileProvider/sqlite)
install(EXPORT iiFileProviderSQLite3Targets NAMESPACE SQLite3::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/iiFileProviderSQLite3)
configure_package_config_file("${CMAKE_CURRENT_LIST_DIR}/iiFileProviderSQLite3Config.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/iiFileProviderSQLite3Config.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/iiFileProviderSQLite3)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/iiFileProviderSQLite3Config.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/iiFileProviderSQLite3)
install(FILES "${_iifp_sqlite_source}/LICENSE" "${_iifp_sqlite_source}/provenance.json"
    DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/iiFileProviderNative/sqlite)
