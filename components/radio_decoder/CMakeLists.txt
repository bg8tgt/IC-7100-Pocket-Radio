idf_component_register(
    SRCS "mp3_decoder.cpp" "radio_mp3_bridge.cpp"
    INCLUDE_DIRS "."
    REQUIRES esp_timer
)
