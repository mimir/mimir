set(CLI_HELP    "${CMAKE_CURRENT_BINARY_DIR}/cli-help.md")
set(TUTORIAL_MD "${CMAKE_CURRENT_BINARY_DIR}/tutorial.md")
set(XDOT_HELP   "${CMAKE_CURRENT_BINARY_DIR}/xdot-help.gdb")
set(MIM_LOGO    "${CMAKE_CURRENT_BINARY_DIR}/logo.svg")
set(LIT_DOCS    "${PROJECT_SOURCE_DIR}/lit/docs") # the docs include them and render their graphs.
set(SVG_COLOR_SCHEME "${CMAKE_CURRENT_SOURCE_DIR}/svg-color-scheme.cmake")

# A plugin declares its -X arguments in its shared library, so all of them have to be loaded to be listed.
set(CLI_HELP_PLUGINS "")
foreach(PLUGIN IN LISTS MIM_PUBLIC_PLUGIN_LIST)
    list(APPEND CLI_HELP_PLUGINS -p ${PLUGIN})
endforeach()

add_custom_command(
    OUTPUT ${CLI_HELP}
    COMMAND mim ${CLI_HELP_PLUGINS} --help-md > ${CLI_HELP}
    DEPENDS mim mim_all_plugins
    COMMENT "Generating help text of Mim's CLI"
)

add_custom_command(
    OUTPUT ${TUTORIAL_MD}
    COMMAND mim lit/docs/tutorial.mim --output-md ${TUTORIAL_MD}
    DEPENDS mim mim_all_plugins "${LIT_DOCS}/tutorial.mim"
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "Generating the tutorial page from lit/docs/tutorial.mim"
)

set(MIM_DOC_EXAMPLES sq count dep iter)

# The tour graphs are small and fit on the page, so we render them to *static* SVGs
# (embedded via @image html) for tight margins.
set(DOC_GRAPH_FLAGS --dot-show-hidden)

# A graph's colors are baked by the compiler, so each one needs its own dark rendering; `dotgraph.css` picks.
set(DOC_GRAPH_SVGS "")
foreach(graph IN LISTS MIM_DOC_EXAMPLES)
    set(flags ${DOC_GRAPH_FLAGS})
    if(graph STREQUAL dep)
        list(APPEND flags --dot-follow-types)
    endif()
    foreach(theme IN ITEMS light dark)
        set(name "${graph}")
        set(theme_flags "")
        if(theme STREQUAL dark)
            set(name "${graph}-dark")
            set(theme_flags --dot-dark)
        endif()
        set(dot "${CMAKE_CURRENT_BINARY_DIR}/${name}.dot")
        set(svg "${CMAKE_CURRENT_BINARY_DIR}/${name}.svg")
        add_custom_command(
            OUTPUT ${svg}
            COMMAND mim lit/docs/${graph}.mim ${flags} ${theme_flags} --output-dot ${dot}
            COMMAND ${DOXYGEN_DOT_EXECUTABLE} -Tsvg ${dot} -o ${svg}
            COMMAND ${CMAKE_COMMAND} -DSVG=${svg} -P ${SVG_COLOR_SCHEME}
            DEPENDS mim mim_all_plugins "${LIT_DOCS}/${graph}.mim" ${SVG_COLOR_SCHEME}
            WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
            COMMENT "Generating ${theme} MimIR graph for the ${graph} example"
        )
        list(APPEND DOC_GRAPH_SVGS ${svg})
    endforeach()
endforeach()

# Backend output shown in the docs; generated, so it cannot drift from the compiler.
set(DOC_EXCERPTS "")
function(add_doc_excerpt name example mode)
    set(out "${CMAKE_CURRENT_BINARY_DIR}/${name}")
    if(MIM_NATIVE_BACKENDS)
        add_custom_command(
            OUTPUT ${out}
            COMMAND mim -p opt lit/docs/${example}.mim ${ARGN}
            COMMAND ${CMAKE_COMMAND} -DFILE=${out} -DMODE=${mode} -P ${CMAKE_CURRENT_SOURCE_DIR}/excerpt.cmake
            DEPENDS mim mim_all_plugins "${LIT_DOCS}/${example}.mim" excerpt.cmake
            WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
            COMMENT "Generating ${name} for the docs"
        )
    else()
        file(WRITE ${out} "# This build has no native backends.\n")
    endif()
    set(DOC_EXCERPTS ${DOC_EXCERPTS} ${out} PARENT_SCOPE)
endfunction()

# The doc examples as shown, without lit's RUN lines; EXAMPLE_PATH has these instead of lit/docs.
foreach(example IN ITEMS ${MIM_DOC_EXAMPLES} backend)
    set(out "${CMAKE_CURRENT_BINARY_DIR}/${example}.mim")
    add_custom_command(
        OUTPUT ${out}
        COMMAND ${CMAKE_COMMAND} -E copy "${LIT_DOCS}/${example}.mim" ${out}
        COMMAND ${CMAKE_COMMAND} -DFILE=${out} -DMODE=run -P ${CMAKE_CURRENT_SOURCE_DIR}/excerpt.cmake
        DEPENDS "${LIT_DOCS}/${example}.mim" excerpt.cmake
        COMMENT "Staging the ${example} example for the docs"
    )
    list(APPEND DOC_EXCERPTS ${out})
endforeach()

set(EXCERPT_DIR "${CMAKE_CURRENT_BINARY_DIR}")
add_doc_excerpt(sq-x86.s      sq      asm    -p x86 -X x86:o=${EXCERPT_DIR}/sq-x86.s)
add_doc_excerpt(sq-arm.s      sq      asm    -p arm -X arm:o=${EXCERPT_DIR}/sq-arm.s)
add_doc_excerpt(backend-x86.s backend asm    -p x86 -X x86:o=${EXCERPT_DIR}/backend-x86.s)
add_doc_excerpt(backend-arm.s backend asm    -p arm -X arm:o=${EXCERPT_DIR}/backend-arm.s)
add_doc_excerpt(backend-x86.mim backend extern -p x86 -X x86:o=${EXCERPT_DIR}/backend-x86.tmp.s -o ${EXCERPT_DIR}/backend-x86.mim)

add_custom_command(
    OUTPUT ${XDOT_HELP}
    COMMAND gdb --silent -x docs/generate_xdot_help.gdb > ${XDOT_HELP}
    DEPENDS ../scripts/xdot.gdb generate_xdot_help.gdb
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "Generating GDB xdot help text"
)

configure_file("${PROJECT_SOURCE_DIR}/assets/logo.svg" "${MIM_LOGO}" COPYONLY)

set(PLUGIN_OVERVIEW "${CMAKE_CURRENT_BINARY_DIR}/plugin-overview.md")
set(PLUGIN_GROUP_TITLES
    basics=Basics
    domains=Domains
    "lowering=Pipeline and Lowering"
    backends=Backends
    examples=Examples
    extra=Other
)
set(PLUGIN_OVERVIEW_ARGS "")
set(PLUGIN_MIMS "")
set(SORTED_PLUGINS ${MIM_PLUGIN_LIST})
list(SORT SORTED_PLUGINS)
set(MIM_PLUGIN_LAYOUT "<tab type=\"user\" url=\"@ref plugin_overview\" title=\"Overview\"/>")
foreach(entry IN LISTS PLUGIN_GROUP_TITLES)
    string(REPLACE "=" ";" entry "${entry}")
    list(GET entry 0 group)
    list(GET entry 1 title)
    set(tabs "")
    foreach(PLUGIN IN LISTS SORTED_PLUGINS)
        if(NOT MIM_PLUGIN_GROUP_${PLUGIN} STREQUAL group)
            continue()
        endif()
        set(bootstrap 0)
        set(mark "")
        if(PLUGIN IN_LIST MIM_BOOTSTRAP_PLUGIN_LIST)
            set(bootstrap 1)
            set(mark " 🔨")
        endif()
        string(APPEND tabs "<tab type=\"user\" url=\"@ref ${PLUGIN}\" title=\"${PLUGIN}${mark}\"/>")
        list(APPEND PLUGIN_OVERVIEW_ARGS "${PLUGIN}:${group}:${bootstrap}:${MIM_PLUGIN_MIM_${PLUGIN}}")
        list(APPEND PLUGIN_MIMS "${MIM_PLUGIN_MIM_${PLUGIN}}")
    endforeach()
    if(tabs)
        string(APPEND MIM_PLUGIN_LAYOUT "<tab type=\"usergroup\" title=\"${title}\">${tabs}</tab>")
    endif()
endforeach()

add_custom_command(
    OUTPUT ${PLUGIN_OVERVIEW}
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/plugin_overview.py ${PLUGIN_OVERVIEW} ${PLUGIN_GROUP_TITLES} -- ${PLUGIN_OVERVIEW_ARGS}
    DEPENDS plugin_overview.py ${PLUGIN_MIMS}
    COMMENT "Generating the plugin overview"
    VERBATIM
)

# FE's theme and the doxygen-awesome-css it pulls in; both manuals wear the same colors.
set(DOXY_STYLESHEETS
    "${FE_DOXY_AWESOME}/doxygen-awesome.css"
    "${FE_DOXY_AWESOME}/doxygen-awesome-sidebar-only.css"
    "${FE_DOXY_AWESOME}/doxygen-awesome-sidebar-only-darkmode-toggle.css"
    "${FE_DOXY_AWESOME}/doxygen-custom/custom.css"
    "${FE_DOXY_DIR}/theme.css"
    "${FE_DOXY_DIR}/doxygen-fixes.css"
    "${CMAKE_CURRENT_SOURCE_DIR}/version-switcher.css"
    "${CMAKE_CURRENT_SOURCE_DIR}/dotgraph.css"
    "${CMAKE_CURRENT_SOURCE_DIR}/fences.css"
    "${CMAKE_CURRENT_SOURCE_DIR}/button.css"
    "${CMAKE_CURRENT_SOURCE_DIR}/landing.css"
    "${CMAKE_CURRENT_SOURCE_DIR}/code.css"
    "${CMAKE_CURRENT_SOURCE_DIR}/ebnf.css"
    "${CMAKE_CURRENT_SOURCE_DIR}/mim.css"
)
set(DOXY_ASSETS
    "${FE_DOXY_AWESOME}/doxygen-awesome-darkmode-toggle.js"
    "${FE_DOXY_AWESOME}/doxygen-awesome-fragment-copy-button.js"
    "${FE_DOXY_AWESOME}/doxygen-awesome-paragraph-link.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/version-switcher.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/code.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/ebnf.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/llvm.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/asm.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/share-link.js"
    "${CMAKE_CURRENT_SOURCE_DIR}/mim.js"
    "${PROJECT_SOURCE_DIR}/assets/logo-1280x640.png"
)
set(DOXY_FILTER     "${CMAKE_CURRENT_SOURCE_DIR}/fences.py")
set(DOXY_HEADER     "${CMAKE_CURRENT_SOURCE_DIR}/header.html")
set(DOXYFILE        "${CMAKE_CURRENT_BINARY_DIR}/Doxyfile")
set(DOXY_LAYOUT     "${CMAKE_CURRENT_BINARY_DIR}/DoxygenLayout.xml")
set(DOXY_INDEX_HTML "${PROJECT_BINARY_DIR}/html/index.html") # Doxyfile.in sets OUTPUT_DIRECTORY to PROJECT_BINARY_DIR.
set(DOXY_EXTRA_FILES
    mimir.md
    cli.md
    coding.md
    dev.md
    langref.md
    python.md
    plugins.md
    rewriting.md
    phases.md
    backend.md
    glossary.md
    index.md
)
list(TRANSFORM DOXY_EXTRA_FILES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
list(APPEND DOXY_EXTRA_FILES "${TUTORIAL_MD}" "${PLUGIN_OVERVIEW}")

# Doxyfile.in wants space-separated lists.
string(REPLACE ";" " " DOXY_EXTRA_FILES_CONFIG "${DOXY_EXTRA_FILES}")
string(REPLACE ";" " " DOXY_STYLESHEETS_CONFIG "${DOXY_STYLESHEETS}")
string(REPLACE ";" " " DOXY_ASSETS_CONFIG      "${DOXY_ASSETS}")

configure_file(Doxyfile.in ${DOXYFILE} @ONLY)
configure_file(DoxygenLayout.xml.in ${DOXY_LAYOUT} @ONLY)

add_custom_command(
    OUTPUT ${DOXY_INDEX_HTML}
    COMMAND ${DOXYGEN_EXECUTABLE} ${DOXYFILE}
    MAIN_DEPENDENCY ${DOXYFILE}
    DEPENDS
        mim
        ${CLI_HELP}
        ${XDOT_HELP}
        ${DOC_GRAPH_SVGS}
        ${DOC_EXCERPTS}
        ${DOXY_EXTRA_FILES}
        ${DOXY_STYLESHEETS}
        ${DOXY_ASSETS}
        ${DOXY_FILTER}
        ${DOXY_HEADER}
        ${DOXY_LAYOUT}
        ${MIM_LOGO}
    COMMENT "Generating Doxygen HTML documentation"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
)

list(TRANSFORM MIM_PLUGIN_LIST PREPEND mim_internal_ OUTPUT_VARIABLE INTERNAL_LIST)
add_custom_target(docs
    ALL
    DEPENDS
        ${DOXY_INDEX_HTML}
        ${INTERNAL_LIST}
)

add_dependencies(mim_all docs)
