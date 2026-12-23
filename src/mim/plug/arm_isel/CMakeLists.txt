add_mim_plugin(arm_isel
    GROUP backends
    BOOTSTRAP
    SOURCES
        arm_isel.cpp
        gen.cpp
        normalizers.cpp
)
add_dependencies(mim_arm_isel mim_internal_arm)
