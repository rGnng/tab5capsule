idf_component_register(
    SRCS
        "main.cpp"
        "drmario_game.cpp"
        "drmario_audio.cpp"
        "nes_ppu_render.cpp"
        "board_power.cpp"
        "usb_input.cpp"
        "usb_gamepad.cpp"
        "keyboard_hid.cpp"
        "gamepad_protocol.cpp"
    INCLUDE_DIRS "."
    REQUIRES M5Unified M5GFX nvs_flash esp_timer driver
    PRIV_REQUIRES espressif__usb espressif__usb_host_hid hal esp_hw_support esp_mm esp_driver_i2s
)
set_source_files_properties("main.cpp" "nes_ppu_render.cpp" PROPERTIES COMPILE_OPTIONS "-O3")
idf_component_get_property(usb_component_dir espressif__usb COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE "${usb_component_dir}/private_include")
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=hcd_port_recover" "-Wl,--wrap=hcd_port_command" "-Wl,--wrap=enum_install")
