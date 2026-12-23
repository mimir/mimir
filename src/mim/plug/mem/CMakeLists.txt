add_mim_plugin(mem
    GROUP basics
    SOURCES
        escape_analysis.cpp
        mem.cpp
        normalizers.cpp
        phase/add_mem.cpp
        phase/sink_args.cpp
        phase/free_locals.cpp
        phase/heap2stack.cpp
        phase/hoist_slots.cpp
        phase/scalarize.cpp
        phase/seo.cpp
)
