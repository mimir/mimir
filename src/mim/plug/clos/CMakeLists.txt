add_mim_plugin(clos
    GROUP lowering
    SOURCES
        clos.cpp
        normalizers.cpp
        phase/hoist_up.cpp
        phase/absclos_to_sjlj.cpp
        phase/absclos_elim.cpp
        phase/lowering.cpp
)
