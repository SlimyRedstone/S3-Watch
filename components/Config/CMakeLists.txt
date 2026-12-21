idf_component_register(
    SRCS "Config.cpp"
    INCLUDE_DIRS "."
    REQUIRES json fatfs   # cJSON in the API, SD card files
)
