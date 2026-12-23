# No unconditional busy-wait during keyboard startup.
if(CONFIG_ZMK_SPLIT_ROLE_CENTRAL AND CONFIG_ZMK_STUDIO AND CONFIG_ZMK_RUNTIME_COMBO)
    target_sources(app PRIVATE src/sosho_shadow.c src/sosho_boot.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_definitions(app PRIVATE SOSHO_SHADOW=1)
endif()
