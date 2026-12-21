idf_component_register(
    SRCS "Ble.cpp"
    INCLUDE_DIRS "."
    REQUIRES bt                       # NimBLE types for the apps' GATT tables
    PRIV_REQUIRES nvs_flash Wifi      # bonds in NVS, radio lock
)

set_source_files_properties(
    Ble.cpp
    PROPERTIES
        COMPILE_FLAGS "-Wno-missing-field-initializers"
)
