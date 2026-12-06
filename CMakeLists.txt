cmake_minimum_required(VERSION 3.25)

project(MimIR VERSION 0.6)
set(MIM_VER_SUFFIX "-dev" CACHE STRING "Suffix for version string (e.g., '-dev', '' for release)")

include(CMakeDependentOption)
include(CMakePackageConfigHelpers)
include(GNUInstallDirs)

# Without the check, a tarball unpacked inside another repository (e.g. an AUR package) would report that one's HEAD.
if(EXISTS "${CMAKE_SOURCE_DIR}/.git")
    execute_process(
        COMMAND git rev-parse --short HEAD
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE MIM_GIT_HASH
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
elseif(EXISTS "${CMAKE_SOURCE_DIR}/git-hash")
    file(STRINGS "${CMAKE_SOURCE_DIR}/git-hash" MIM_GIT_HASH LIMIT_COUNT 1) # written by the release workflow
endif()

if(NOT MIM_GIT_HASH)
    set(MIM_GIT_HASH "unknown")
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/cmake")
set(MIM_PLUGIN_LIST "" CACHE INTERNAL "MIM_PLUGIN_LIST" FORCE)
set(MIM_PLUGIN_LAYOUT "" CACHE INTERNAL "MIM_PLUGIN_LAYOUT" FORCE)
include(Mim)

# Names of the third-party plugins under extra/ that provide <entry> (a file or a directory).
function(mim_extra_plugins entry out)
    file(GLOB entries CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/extra/*/${entry}")
    set(plugins "")
    foreach(path IN LISTS entries)
        cmake_path(GET path PARENT_PATH dir)
        cmake_path(GET dir FILENAME plugin)
        list(APPEND plugins ${plugin})
    endforeach()
    set(${out} "${plugins}" PARENT_SCOPE)
endfunction()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Choose the type of build." FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS "Debug" "Release" "MinSizeRel" "RelWithDebInfo")
endif()

set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR}")

option(BUILD_SHARED_LIBS    "Build shared libraries." ON)
option(MIM_DEBUG_OPTIMIZE   "If ON, compile Debug builds with -Og instead of -O0." ON)
option(MIM_BUILD_DOCS       "If ON, build the documentation (requires Doxygen)." OFF)
option(MIM_BUILD_EXAMPLES   "If ON, build examples." OFF)
option(MIM_BUILD_PYTHON     "If ON, build the mim Python package from py/ into ${CMAKE_BINARY_DIR}/python." ON)
cmake_dependent_option(MIM_BUILD_LSP "If ON, build the Mim language server." OFF "NOT EMSCRIPTEN" OFF)
cmake_dependent_option(MIM_BUILD_LSP_BENCH "If ON, build the mim-lsp benchmark (requires MIM_BUILD_LSP and BUILD_TESTING)." OFF "MIM_BUILD_LSP;BUILD_TESTING" OFF)

message(STATUS "Build type: ${CMAKE_BUILD_TYPE}; shared libs: ${BUILD_SHARED_LIBS}")

cmake_dependent_option(
    MIM_ENABLE_CHECKS
    "Enable expensive checks (only applicable in Debug mode)" ON
    "CMAKE_BUILD_TYPE STREQUAL Debug" OFF
)

# Debug builds see what MSVC rejects about fe::u128, which GCC and Clang accept for a native unsigned __int128.
cmake_dependent_option(
    FE_NO_INT128
    "Use the portable fe::UInt128 for fe::u128 as MSVC does (only applicable in Debug mode)" ON
    "CMAKE_BUILD_TYPE STREQUAL Debug" OFF
)

if(WIN32)
    add_compile_definitions(NOMINMAX) # prevents windows.h defining min/max macros
    # deep Def recursion overflows the default 1MB stack; match Linux's 8MB plus headroom
    if(MSVC)
        add_link_options(/STACK:16777216)
    else()
        add_link_options(-Wl,--stack,16777216)
    endif()
else()
    add_compile_options(-Wall -Wextra)
endif()

if(EMSCRIPTEN)
    # Emscripten's default JS exceptions cannot unwind the frontend's throws.
    add_compile_options(-fwasm-exceptions)
    add_link_options(-fwasm-exceptions)
endif()

# -O0 makes Debug roughly 6x slower than it needs to be while adding little over -Og for most debugging.
# Assertions and MIM_ENABLE_CHECKS are unaffected - only the optimizer changes.
# Switch this OFF when stepping through code, as -Og optimizes away some locals.
if(MIM_DEBUG_OPTIMIZE AND NOT MSVC)
    add_compile_options($<$<CONFIG:Debug>:-Og>)
endif()

# MSVC's Debug STL checks std::optional, operator[], front(), ... and blocks CI on a failure; libstdc++ checks them only with this.
if(NOT MSVC)
    add_compile_definitions($<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
endif()

add_custom_target(mim_all)

if(CMAKE_PROJECT_NAME STREQUAL PROJECT_NAME)
    find_program(MEMORYCHECK_COMMAND valgrind)
    set(VALGRIND_COMMAND_OPTIONS "--leak-check=full --error-exitcode=1")
    option(BUILD_TESTING "Build lit and unit tests." OFF) # needs to be BEFORE "include(CTest)"
    include(CTest)
    cmake_dependent_option(MIM_LIT_WITH_VALGRIND "If ON, the Mim CLI in the lit tests will be run under valgrind." OFF "BUILD_TESTING" OFF)
    set(MIM_LIT_TIMEOUT 120 CACHE STRING "Timeout for lit tests.")
    cmake_dependent_option(MIM_TEST_ROUNDTRIP "If ON, test-all also checks that `-o` and `--output-ast` round-trip." ON "BUILD_TESTING" OFF)
    if(BUILD_TESTING)
        # doctest lives inside fe, which pulls it in only for its own standalone build.
        set(DOCTEST_NO_INSTALL ON CACHE BOOL "" FORCE)
        # doctest_with_main pins itself to C++11; keep that out of compile_commands.json,
        # which scripts/gen_nanobind_bindings.py sources its parse flags from.
        set(DOCTEST_WITH_MAIN_IN_STATIC_LIB OFF CACHE BOOL "" FORCE)
        add_subdirectory(submodules/fe/submodules/doctest EXCLUDE_FROM_ALL)
        include("${PROJECT_SOURCE_DIR}/submodules/fe/submodules/doctest/scripts/cmake/doctest.cmake")
        add_subdirectory(test)
        add_subdirectory(lit)
    endif()
endif()

set(FE_INSTALL ON) # mim-config.cmake.in includes fe-config, so fe must install alongside mim.

add_subdirectory(submodules/fe)
if(MIM_BUILD_LSP)
    add_subdirectory(submodules/lsp-framework EXCLUDE_FROM_ALL)
endif()

# fe is an OBJECT library whose objects belong to libmim alone, so this exposes its usage requirements without them.
# The header-only libraries are fe's own dependencies, which a TARGET_PROPERTY cannot pull in along with the rest.
add_library(fe_usage INTERFACE)
target_include_directories(fe_usage
    INTERFACE
        $<TARGET_PROPERTY:fe,INTERFACE_INCLUDE_DIRECTORIES>
)
target_link_libraries(fe_usage
    INTERFACE
        svector::svector
        unordered_dense::unordered_dense
)
target_compile_options(fe_usage
    INTERFACE
        $<TARGET_PROPERTY:fe,INTERFACE_COMPILE_OPTIONS>
)
target_compile_definitions(fe_usage
    INTERFACE
        $<TARGET_PROPERTY:fe,INTERFACE_COMPILE_DEFINITIONS>
)

add_subdirectory(src)

if(EMSCRIPTEN)
    add_subdirectory(web)
endif()

if(MIM_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

if(MIM_BUILD_DOCS)
    find_package(Doxygen REQUIRED dot)
    add_subdirectory(docs)
endif()

if(MIM_BUILD_PYTHON)
    add_subdirectory(submodules/nanobind)
    add_subdirectory(py)
endif()

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/mim-config-version.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/mim-config.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/mim-install-config.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/mim"
)
install(
    TARGETS libmim
    EXPORT mim-targets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(
    FILES
        cmake/Mim.cmake
        "${CMAKE_CURRENT_BINARY_DIR}/mim-config-version.cmake"
    DESTINATION
        ${CMAKE_INSTALL_LIBDIR}/cmake/mim
)
install(
    FILES "${CMAKE_CURRENT_BINARY_DIR}/mim-install-config.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mim
    RENAME mim-config.cmake
)
install(
    EXPORT mim-targets
    NAMESPACE mim::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mim
)
