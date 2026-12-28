include(CMakeDependentOption)
include(GNUInstallDirs)

option(MIM_BUILD_LL_RUNTIME "Compile the ll backend's C runtime wrappers to LLVM IR (requires clang)." ON)
cmake_dependent_option(
    MIM_STATIC_PLUGINS
    "Link the plugins into the binary instead of loading them from shared objects."
    OFF "NOT EMSCRIPTEN" ON # a wasm build has no dlopen
)
# A cross build cannot run the mim it just built.
set(MIM_NATIVE_MIM "" CACHE FILEPATH "Native mim executable that bootstraps the plugins and generates the native rule tables.")
# A native backend compiles in the rule table that the build generates with its isel plugin.
# A native build runs mim or, when static, an auxiliary generator that links the build-only plugin; a cross build runs MIM_NATIVE_MIM.
if(CMAKE_CROSSCOMPILING AND NOT MIM_NATIVE_MIM)
    set(MIM_NATIVE_BACKENDS OFF)
else()
    set(MIM_NATIVE_BACKENDS ON)
endif()
# Where a plugin's `.mim` half is staged, so an uninstalled tree can load it.
set(MIM_PLUGIN_DIR "${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR}/mim")
find_program(MIM_CLANG NAMES clang)
if(MIM_BUILD_LL_RUNTIME AND NOT MIM_CLANG)
    message(STATUS
        "MimIR: clang not found; ll backend C runtime wrappers will not be built. "
        "Set MIM_CLANG or disable MIM_BUILD_LL_RUNTIME to silence this."
    )
endif()

# Collects the .mim files that bootstrapping mim_file reads, transitively.
# A plugin/import directive resolves to <root>/<name>/<name>.mim, mirroring add_mim_plugin's -P arguments.
# A newly added directive is only picked up on the next configure; editing an existing one is tracked.
function(mim_transitive_imports mim_file roots out)
    set(pending "${mim_file}")
    set(files "")

    while(pending)
        list(POP_FRONT pending current)
        file(READ "${current}" contents)
        string(REGEX REPLACE "/\\*[^*]*\\*+([^/*][^*]*\\*+)*/" "" contents "${contents}")
        string(REGEX REPLACE "//[^\n]*" "" contents "${contents}")
        string(REGEX MATCHALL "(plugin|import)[ \t\r\n]+[A-Za-z0-9_]+" directives "${contents}")

        foreach(directive IN LISTS directives)
            string(REGEX REPLACE "^(plugin|import)[ \t\r\n]+" "" name "${directive}")
            foreach(root IN LISTS roots)
                set(candidate "${root}/${name}/${name}.mim")
                if(EXISTS "${candidate}")
                    if(NOT candidate IN_LIST files)
                        list(APPEND files "${candidate}")
                        list(APPEND pending "${candidate}")
                    endif()
                    break()
                endif()
            endforeach()
        endforeach()
    endwhile()

    set(${out} "${files}" PARENT_SCOPE)
endfunction()

## \page add_mim_plugin_cmake add_mim_plugin
## \brief Registers a new MimIR plugin.
##
## Relative to the plugin's `CMakeLists.txt`, there should be a file
## `<plugin-name>.mim` containing the plugin's annexes.
##
## \code{.cmake}
## add_mim_plugin(<plugin-name>
##     [SOURCES <source>...]
##     [PRIVATE <private-item>...]
##     [GROUP <group>]
##     [BOOTSTRAP])
## \endcode
##
## `<plugin-name>` may only contain letters, digits, and underscores, and must
## satisfy MimIR's plugin naming constraints.
##
## The command creates two targets:
## - `mim_internal_<plugin-name>` bootstraps the plugin, generates
##   `<plugin-name>/autogen.h` for the C++ interface used to identify annexes,
##   `<plugin-name>.md` for the documentation, and copies `<plugin-name>.mim`
##   into the build tree.
## - `mim_<plugin-name>` builds the actual `MODULE` library (`STATIC` with
##   `MIM_STATIC_PLUGINS`) that contains normalizers, phases/stages, and
##   backends. One of the listed source files must export `mim_get_plugin`.
##
## `SOURCES` lists the source files that are compiled into the loadable plugin.
## `PRIVATE` lists additional private link dependencies.
##
## `GROUP` files the plugin under one of `basics`, `domains`, `lowering`, `backends`, `bootstrap` (the default with `BOOTSTRAP`), `examples`, or `extra` (the default otherwise) in the documentation's plugin menu and overview.
## The overview summarizes each plugin with the first line of prose below the title of its `.mim` documentation.
##
## `BOOTSTRAP` marks a plugin that only the build loads, such as the instruction-selection rules of a native backend.
## It is built and documented, but not installed and not linked into a `MIM_STATIC_PLUGINS` binary; the documentation lists it under *Bootstrapping*.
##
## Unless `BOOTSTRAP`, the plugin module, its `.mim` file, and the generated `autogen.h` are installed.
## The export name `mim-targets` must be exported accordingly; see CMake's
## `install(EXPORT ...)` documentation.
##
## Additional target properties can be set afterwards, for example:
## \code{.cmake}
## target_include_directories(mim_<plugin-name> <path>...)
## \endcode
function(add_mim_plugin)
    set(PLUGIN ${ARGV0})

    string(LENGTH "${PLUGIN}" PLUGIN_LENGTH)
    if(NOT PLUGIN MATCHES "^[A-Za-z0-9_]+$" OR PLUGIN_LENGTH GREATER 16)
        message(FATAL_ERROR
            "Mim plugin name '${PLUGIN}' must be 1 to 16 letters, digits, or underscores"
        )
    endif()

    cmake_parse_arguments(
        PARSE_ARGV 1        # skip first arg
        PARSED              # prefix of output variables
        "BOOTSTRAP"         # options
        "GROUP"             # one-value keywords
        "SOURCES;PRIVATE"   # multi-value keywords
    )

    if(NOT PARSED_GROUP)
        if(PARSED_BOOTSTRAP)
            set(PARSED_GROUP bootstrap)
        else()
            set(PARSED_GROUP extra)
        endif()
    endif()
    set(MIM_PLUGIN_GROUPS basics domains lowering backends bootstrap examples extra)
    if(NOT PARSED_GROUP IN_LIST MIM_PLUGIN_GROUPS)
        message(FATAL_ERROR "Mim plugin '${PLUGIN}' has unknown GROUP '${PARSED_GROUP}'; use one of: ${MIM_PLUGIN_GROUPS}")
    endif()

    set(PLUGIN_MIM      ${CMAKE_CURRENT_LIST_DIR}/${PLUGIN}.mim)
    set(OUT_PLUGIN_MIM  ${MIM_PLUGIN_DIR}/${PLUGIN}.mim)
    set(PLUGIN_MD       ${CMAKE_BINARY_DIR}/docs/plug/${PLUGIN}.md)
    set(AUTOGEN_H       ${CMAKE_BINARY_DIR}/include/mim/plug/${PLUGIN}/autogen.h)
    set(AUTOGEN_PY      ${CMAKE_BINARY_DIR}/py/mim/_plugins/${PLUGIN}.py)

    file(
        MAKE_DIRECTORY
            ${CMAKE_BINARY_DIR}/docs/plug/
            ${CMAKE_BINARY_DIR}/include/mim/plug/${PLUGIN}
            ${CMAKE_BINARY_DIR}/py/mim/_plugins/
            ${MIM_PLUGIN_DIR}/
    )

    set(PLUGIN_ROOTS "${CMAKE_SOURCE_DIR}/src/mim/plug" "${CMAKE_CURRENT_LIST_DIR}/..")
    mim_transitive_imports("${PLUGIN_MIM}" "${PLUGIN_ROOTS}" PLUGIN_IMPORTS)

    if(MIM_NATIVE_MIM)
        set(BOOTSTRAP_MIM "${MIM_NATIVE_MIM}")
        set(BOOTSTRAP_DEPENDS "")
    elseif(MIM_STATIC_PLUGINS)
        set(BOOTSTRAP_MIM "$<TARGET_FILE:mim_bootstrap>")
        set(BOOTSTRAP_DEPENDS "mim_bootstrap")
    else()
        set(BOOTSTRAP_MIM "$<TARGET_FILE:${MIM_TARGET_NAMESPACE}mim>")
        set(BOOTSTRAP_DEPENDS "${MIM_TARGET_NAMESPACE}mim")
    endif()

    add_custom_command(
        OUTPUT
            ${AUTOGEN_H}
            ${AUTOGEN_PY}
            ${PLUGIN_MD}
        COMMAND ${BOOTSTRAP_MIM} ${PLUGIN_MIM} -I "${CMAKE_SOURCE_DIR}/src/mim/plug" -I "${CMAKE_CURRENT_LIST_DIR}/.." --bootstrap
            --output-h ${AUTOGEN_H}
            --output-md ${PLUGIN_MD}
            --output-py ${AUTOGEN_PY}
        MAIN_DEPENDENCY ${PLUGIN_MIM}
        DEPENDS ${BOOTSTRAP_DEPENDS} ${PLUGIN_IMPORTS}
        COMMENT "Bootstrapping MimIR plugin '${PLUGIN_MIM}'"
        VERBATIM
    )
    add_custom_command(
        OUTPUT  ${OUT_PLUGIN_MIM}
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PLUGIN_MIM} ${OUT_PLUGIN_MIM}
        DEPENDS ${PLUGIN_MIM}
        COMMENT "Copy '${PLUGIN_MIM}' to '${OUT_PLUGIN_MIM}'"
        VERBATIM
    )

    add_custom_target(mim_internal_${PLUGIN}
        DEPENDS
            ${AUTOGEN_H}
            ${AUTOGEN_PY}
            ${PLUGIN_MD}
            ${OUT_PLUGIN_MIM}
    )

    if(PLUGIN IN_LIST MIM_PLUGIN_LIST)
        message(FATAL_ERROR "Mim plugin '${PLUGIN}' is already registered")
    endif()

    list(APPEND MIM_PLUGIN_LIST "${PLUGIN}")
    if(PARSED_BOOTSTRAP)
        list(APPEND MIM_BOOTSTRAP_PLUGIN_LIST "${PLUGIN}")
    else()
        list(APPEND MIM_PUBLIC_PLUGIN_LIST "${PLUGIN}")
    endif()

    set(MIM_PLUGIN_LIST           "${MIM_PLUGIN_LIST}"           CACHE INTERNAL "MIM_PLUGIN_LIST")
    set(MIM_PUBLIC_PLUGIN_LIST    "${MIM_PUBLIC_PLUGIN_LIST}"    CACHE INTERNAL "MIM_PUBLIC_PLUGIN_LIST")
    set(MIM_BOOTSTRAP_PLUGIN_LIST "${MIM_BOOTSTRAP_PLUGIN_LIST}" CACHE INTERNAL "MIM_BOOTSTRAP_PLUGIN_LIST")
    set(MIM_PLUGIN_GROUP_${PLUGIN} "${PARSED_GROUP}"             CACHE INTERNAL "MIM_PLUGIN_GROUP_${PLUGIN}")
    set(MIM_PLUGIN_MIM_${PLUGIN}   "${PLUGIN_MIM}"               CACHE INTERNAL "MIM_PLUGIN_MIM_${PLUGIN}")

    if(MIM_STATIC_PLUGINS)
        add_library(mim_${PLUGIN} STATIC)
        # One binary holds them all, so MIM_PLUGIN_ENTRY names each entry point after its plugin.
        target_compile_definitions(mim_${PLUGIN} PRIVATE MIM_STATIC_PLUGINS)
    else()
        add_library(mim_${PLUGIN} MODULE)
    endif()
    add_dependencies(mim_${PLUGIN} mim_internal_${PLUGIN})
    target_sources(mim_${PLUGIN}
        PRIVATE
            ${PARSED_SOURCES}
    )
    target_include_directories(mim_${PLUGIN}
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/include> # for autogen.h
    )
    if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/include")
        target_include_directories(mim_${PLUGIN}
            PRIVATE
                "${CMAKE_CURRENT_LIST_DIR}/include"
        )
    endif()
    target_link_libraries(mim_${PLUGIN}
        PRIVATE
            ${PARSED_PRIVATE}
            ${MIM_TARGET_NAMESPACE}libmim
    )
    set_target_properties(mim_${PLUGIN}
        PROPERTIES
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN 1
            WINDOWS_EXPORT_ALL_SYMBOLS OFF
            PREFIX "lib" # always use "lib" as prefix regardless of OS/compiler
            # The genex suppresses the per-config subdir a multi-config generator would append.
            LIBRARY_OUTPUT_DIRECTORY "${MIM_PLUGIN_DIR}$<0:>"
    )

    if(NOT PARSED_BOOTSTRAP)
        install(
            TARGETS
                mim_${PLUGIN}
            EXPORT mim-targets
            LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/mim
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}/mim
            RUNTIME DESTINATION ${CMAKE_INSTALL_LIBDIR}/mim
            INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/mim
        )
        install(
            FILES ${OUT_PLUGIN_MIM}
            DESTINATION ${CMAKE_INSTALL_LIBDIR}/mim
        )
        install(
            FILES ${AUTOGEN_H}
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/mim/plug/${PLUGIN}
        )
        if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/include")
            install(
                DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/include/"
                DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
            )
        endif()
    endif()
endfunction()

## \page mim_static_plugin_registry_cmake mim_static_plugin_registry
## \brief Creates the object library that registers the statically linked plugins.
##
## \code{.cmake}
## mim_static_plugin_registry(<target> <plugin>...)
## \endcode
##
## `MIM_STATIC_PLUGINS` builds have no shared object to `dlopen`, so `<target>` holds a generated static
## initializer that hands every `<plugin>` to `mim::Driver::add_static_plugin`.
## It must be an object library: nothing references the registrations, so an archive member would be dropped.
function(mim_static_plugin_registry TARGET)
    set(DECLS "")
    set(CALLS "")
    foreach(PLUGIN IN LISTS ARGN)
        string(APPEND DECLS "Plugin MIM_PLUGIN_ENTRY_NAME(${PLUGIN})();\n")
        string(APPEND CALLS "        Driver::add_static_plugin(\"${PLUGIN}\", MIM_PLUGIN_ENTRY_NAME(${PLUGIN}));\n")
    endforeach()

    set(GENERATED ${CMAKE_BINARY_DIR}/src/mim/${TARGET}.cpp)
    file(CONFIGURE
        OUTPUT ${GENERATED}
        CONTENT "// Generated by mim_static_plugin_registry; see cmake/Mim.cmake.
#include \"mim/driver.h\"

using namespace mim;

extern \"C\" {
${DECLS}}

namespace {
struct Register {
    Register() {
${CALLS}    }
} register_;
} // namespace
"
    )

    set(PLUGIN_TARGETS ${ARGN})
    list(TRANSFORM PLUGIN_TARGETS PREPEND "mim_")

    add_library(${TARGET} OBJECT ${GENERATED})
    target_compile_definitions(${TARGET} PRIVATE MIM_STATIC_PLUGINS)
    target_link_libraries(${TARGET} PUBLIC ${MIM_TARGET_NAMESPACE}libmim ${PLUGIN_TARGETS})
endfunction()

## \page add_mim_runtime_cmake add_mim_runtime
## \brief Compiles a plugin's C runtime wrappers into a single LLVM IR module.
##
## \code{.cmake}
## add_mim_runtime(<plugin-name>
##     SOURCES <source>...)
## \endcode
##
## All `SOURCES` are compiled with `clang` and merged into a single textual module
## `<libdir>/mim/rt/<plugin-name>_rt.ll`, next to the plugins. A backend locates
## that one file via the driver's search paths (see
## \ref mim::plug::ll::Emitter::load_rt_module) and either embeds it into or links
## it with its emitted module (see `-X <plugin-name>:rt=embed|extern`). Producing a
## single module keeps the runtime addressable by one well-known name regardless of
## how many source files it is split into.
##
## A single source is compiled directly to the module; multiple sources are compiled
## to bitcode and merged with `llvm-link` (which must then be on `PATH`).
##
## If `clang` is unavailable (see `MIM_CLANG`) or `MIM_BUILD_LL_RUNTIME` is off,
## the command is a no-op; the runtime is simply not built.
function(add_mim_runtime)
    set(PLUGIN ${ARGV0})

    cmake_parse_arguments(
        PARSE_ARGV 1        # skip first arg
        PARSED              # prefix of output variables
        ""                  # options (none)
        ""                  # one-value keywords (none)
        "SOURCES"           # multi-value keywords
    )

    if(NOT MIM_BUILD_LL_RUNTIME OR NOT MIM_CLANG)
        return()
    endif()

    set(RT_DIR ${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR}/mim/rt)
    file(MAKE_DIRECTORY ${RT_DIR})
    set(RT_LL ${RT_DIR}/${PLUGIN}_rt.ll)

    set(RT_SOURCES ${PARSED_SOURCES})
    list(TRANSFORM RT_SOURCES PREPEND ${CMAKE_CURRENT_LIST_DIR}/)

    list(LENGTH RT_SOURCES N_SOURCES)
    if(N_SOURCES EQUAL 1)
        add_custom_command(
            OUTPUT  ${RT_LL}
            COMMAND ${MIM_CLANG} -S -emit-llvm -O2 ${PARSED_SOURCES} -o ${RT_LL}
            DEPENDS ${RT_SOURCES}
            WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
            COMMENT "Compiling MimIR runtime '${PLUGIN}' to LLVM IR"
            VERBATIM
        )
    else()
        find_program(MIM_LLVM_LINK NAMES llvm-link)
        if(NOT MIM_LLVM_LINK)
            message(FATAL_ERROR
                "add_mim_runtime(${PLUGIN}) with multiple SOURCES needs llvm-link to merge them"
            )
        endif()
        set(RT_BCS "")
        foreach(src IN LISTS PARSED_SOURCES)
            cmake_path(GET src STEM stem)
            set(bc ${RT_DIR}/${PLUGIN}_${stem}.bc)
            add_custom_command(
                OUTPUT  ${bc}
                COMMAND ${MIM_CLANG} -emit-llvm -O2 -c ${src} -o ${bc}
                DEPENDS ${CMAKE_CURRENT_LIST_DIR}/${src}
                WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
                COMMENT "Compiling MimIR runtime source '${stem}' to LLVM bitcode"
                VERBATIM
            )
            list(APPEND RT_BCS ${bc})
        endforeach()
        add_custom_command(
            OUTPUT  ${RT_LL}
            COMMAND ${MIM_LLVM_LINK} -S ${RT_BCS} -o ${RT_LL}
            DEPENDS ${RT_BCS}
            COMMENT "Linking MimIR runtime '${PLUGIN}' into a single LLVM IR module"
            VERBATIM
        )
    endif()

    add_custom_target(mim_runtime_${PLUGIN} ALL DEPENDS ${RT_LL})
    if(TARGET mim_${PLUGIN})
        add_dependencies(mim_${PLUGIN} mim_runtime_${PLUGIN})
    endif()
    install(
        FILES ${RT_LL}
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/mim/rt
    )
endfunction()
