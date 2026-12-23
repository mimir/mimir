add_mim_plugin(nvptx
    GROUP backends
    SOURCES
        nvptx.cpp
        phase/nvptx.cpp
)

add_mim_runtime(nvptx
    SOURCES
        rt/mim_cuda_rt.c
)
