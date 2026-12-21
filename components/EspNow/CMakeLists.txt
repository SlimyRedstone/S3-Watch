idf_component_register(
    SRCS "EspNow.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_wifi Wifi   # esp_now, radio
)
