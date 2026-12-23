add_mim_plugin(gpu
    GROUP domains
    SOURCES
        gpu.cpp
        phase/lower_map_reduce.cpp
        phase/mem_checks.cpp
        phase/remove_double_syncs.cpp
        phase/split_apply.cpp
        phase/split_off_kernels.cpp
)
