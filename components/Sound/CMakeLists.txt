idf_component_register(
    SRCS "Sound.cpp" "rtttl.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES driver   # I2S slot mode (audio_player.h)
)
