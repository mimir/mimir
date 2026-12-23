add_mim_plugin(tensor
    GROUP domains
    SOURCES
        tensor.cpp
        normalizers.cpp
        phase/lower.cpp
        phase/constraints.cpp
        phase/lower_map_reduce.cpp
        phase/lower_to_mem.cpp
        phase/fuse.cpp
        phase/reassoc.cpp
)
