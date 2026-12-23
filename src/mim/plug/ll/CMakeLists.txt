add_mim_plugin(ll
    GROUP backends
    SOURCES
        ll.cpp
        phase/abi.cpp
)

add_mim_runtime(ll
    SOURCES
        rt/mim_rt.c
)
