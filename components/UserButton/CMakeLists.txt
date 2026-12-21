idf_component_register(
    SRCS "UserButton.cpp"
    INCLUDE_DIRS "."
    REQUIRES driver esp_timer   # BOOT GPIO, power key over the BSP I2C bus (idf_component.yml)
)
