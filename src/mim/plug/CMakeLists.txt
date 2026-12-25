set(MIM_PLUGINS
    admit
    affine
    autodiff
    btensor
    buffer
    clos
    compile
    core
    cps
    demo
    gpu
    ll
    math
    mem
    nvptx
    opt
    option
    ord
    refly
    regex
    tensor
    tuple
    vec
)
if(MIM_NATIVE_BACKENDS)
    list(APPEND MIM_PLUGINS arm arm_isel mach x86 x86_isel)
endif()

foreach(PLUGIN IN LISTS MIM_PLUGINS)
    add_subdirectory(${PLUGIN})
endforeach()

mim_extra_plugins(CMakeLists.txt MIM_EXTRA_PLUGINS)
foreach(PLUGIN IN LISTS MIM_EXTRA_PLUGINS)
    if(PLUGIN IN_LIST MIM_PLUGINS)
        message(FATAL_ERROR
            "Third-party plugin directory '${PLUGIN}' conflicts with an in-tree Mim plugin"
        )
    endif()

    message(STATUS "Adding third-party Mim plugin from 'extra/${PLUGIN}'")
    add_subdirectory("${PROJECT_SOURCE_DIR}/extra/${PLUGIN}" "${CMAKE_BINARY_DIR}/extra/${PLUGIN}")
endforeach()

list(TRANSFORM MIM_PLUGIN_LIST PREPEND "mim_internal_" OUTPUT_VARIABLE MIM_INTERNAL_PLUGINS)

add_custom_target(mim_all_plugins)
foreach(PLUGIN IN LISTS MIM_PLUGIN_LIST)
    add_dependencies(mim_all_plugins mim_${PLUGIN})
    add_dependencies(mim_${PLUGIN} ${MIM_INTERNAL_PLUGINS})
endforeach()

if(MIM_STATIC_PLUGINS)
    mim_static_plugin_registry(mim_static_plugins ${MIM_PUBLIC_PLUGIN_LIST})
endif()

# The mim that loads the build-only plugins; a backend depends on the rules it generates, so it cannot link one.
set(MIM_AUX_PLUGINS ${MIM_PLUGIN_LIST})
list(REMOVE_ITEM MIM_AUX_PLUGINS arm x86)
if(MIM_NATIVE_MIM)
    set(MIM_AUX "${MIM_NATIVE_MIM}")
    set(MIM_AUX_DEP "${MIM_NATIVE_MIM}")
elseif(MIM_STATIC_PLUGINS AND MIM_BOOTSTRAP_PLUGIN_LIST)
    mim_static_plugin_registry(mim_aux_plugins ${MIM_AUX_PLUGINS})
    add_executable(mim_aux ${PROJECT_SOURCE_DIR}/src/mim/cli/main.cpp)
    target_link_libraries(mim_aux PRIVATE libmim mim_aux_plugins)
    set(MIM_AUX $<TARGET_FILE:mim_aux> -P "${MIM_PLUGIN_DIR}")
    set(MIM_AUX_DEP mim_aux)
else()
    set(MIM_AUX $<TARGET_FILE:mim> -P "${MIM_PLUGIN_DIR}")
    set(MIM_AUX_DEP mim)
endif()

add_dependencies(mim_all mim_all_plugins)

# Generates the rule table `isel_rules.h` and the machine facts `insn_table.h` of the native backend BACKEND from its isel plugin ISEL.
# Generating needs BACKEND's `.mim` but no native backend's library.
function(mim_isel_rules BACKEND ISEL)
    set(RULES "${CMAKE_BINARY_DIR}/include/mim/plug/${BACKEND}/isel_rules.h")
    set(FACTS "${CMAKE_BINARY_DIR}/include/mim/plug/${BACKEND}/insn_table.h")
    set(GEN   "${CMAKE_CURRENT_BINARY_DIR}/${ISEL}_gen.mim")
    file(GENERATE OUTPUT "${GEN}" CONTENT
        "plugin compile;\nplugin ${ISEL};\nextern lam _compile (): compile.Phase = ${ISEL}.gen;\n"
    )
    list(TRANSFORM MIM_AUX_PLUGINS PREPEND "mim_" OUTPUT_VARIABLE PLUGINS)
    add_custom_command(
        OUTPUT "${RULES}" "${FACTS}"
        COMMAND ${MIM_AUX} "${GEN}" -X "${ISEL}:o=${RULES}" -X "${ISEL}:facts=${FACTS}"
        DEPENDS ${MIM_AUX_DEP} ${PLUGINS} mim_internal_${BACKEND} "${MIM_PLUGIN_DIR}/${BACKEND}.mim" "${MIM_PLUGIN_DIR}/${ISEL}.mim"
        COMMENT "Generating the ${BACKEND} instruction-selection rules"
        VERBATIM
    )
    add_custom_target(mim_${BACKEND}_isel_rules DEPENDS "${RULES}")
    add_dependencies(mim_${BACKEND} mim_${BACKEND}_isel_rules)
endfunction()

if(MIM_NATIVE_BACKENDS)
    mim_isel_rules(arm arm_isel)
    mim_isel_rules(x86 x86_isel)
endif()

# `--bootstrap` never loads the plugin libraries, so it cannot exercise the normalizers an annex
# relies on: a type error in a .mim only surfaces once something imports it for real.
# `--no-opt` stops after elaboration, since a backend plugin drags in `opt`'s `_default_compile`.
# Elaborating every plugin takes ~1s in total, so do it on every build.
option(MIM_VERIFY_PLUGINS "If ON, elaborate every plugin's .mim with its plugin library loaded." ON)

if(MIM_VERIFY_PLUGINS)
    set(MIM_STAGED_MIMS ${MIM_PLUGIN_LIST})
    list(TRANSFORM MIM_STAGED_MIMS PREPEND "${MIM_PLUGIN_DIR}/")
    list(TRANSFORM MIM_STAGED_MIMS APPEND ".mim")

    set(MIM_VERIFY_STAMPS "")
    foreach(PLUGIN IN LISTS MIM_PLUGIN_LIST)
        if(PLUGIN IN_LIST MIM_BOOTSTRAP_PLUGIN_LIST)
            set(VERIFY_MIM ${MIM_AUX})
            set(VERIFY_DEP ${MIM_AUX_DEP})
        else()
            set(VERIFY_MIM $<TARGET_FILE:mim> -P "${MIM_PLUGIN_DIR}")
            set(VERIFY_DEP mim)
        endif()
        set(MIM_VERIFY_MAIN  "${CMAKE_CURRENT_BINARY_DIR}/verify/${PLUGIN}.mim")
        set(MIM_VERIFY_STAMP "${CMAKE_CURRENT_BINARY_DIR}/verify/${PLUGIN}.stamp")
        # `plugin <p>;` loads libmim_<p> first, then parses <p>.mim; running <p>.mim directly would not.
        file(GENERATE OUTPUT "${MIM_VERIFY_MAIN}" CONTENT "plugin ${PLUGIN};\n")
        add_custom_command(
            OUTPUT "${MIM_VERIFY_STAMP}"
            COMMAND ${VERIFY_MIM} "${MIM_VERIFY_MAIN}" --no-opt
            COMMAND ${CMAKE_COMMAND} -E touch "${MIM_VERIFY_STAMP}"
            DEPENDS ${VERIFY_DEP} mim_all_plugins ${MIM_STAGED_MIMS}
            COMMENT "Verifying MimIR plugin '${PLUGIN}'"
            VERBATIM
        )
        list(APPEND MIM_VERIFY_STAMPS "${MIM_VERIFY_STAMP}")
    endforeach()

    add_custom_target(mim_verify_plugins ALL DEPENDS ${MIM_VERIFY_STAMPS})
    add_dependencies(mim_all mim_verify_plugins)
endif()
