idf_component_register(
    SRCS "Wifi.cpp"
    INCLUDE_DIRS "."
    REQUIRES json Config                                                       # cJSON in the API, network list
    PRIV_REQUIRES esp_wifi esp_netif esp_event esp_http_client esp-tls mbedtls   # station, HTTP(S), CA bundle
)

set_source_files_properties(
    Wifi.cpp
    PROPERTIES
        COMPILE_FLAGS "-Wno-missing-field-initializers"
)
