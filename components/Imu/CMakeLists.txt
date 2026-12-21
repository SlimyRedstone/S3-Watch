idf_component_register(
    SRCS "Imu.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES driver   # QMI8658 on the BSP I2C bus (idf_component.yml)
)
