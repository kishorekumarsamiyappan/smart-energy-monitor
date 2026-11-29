idf_component_register(
    SRCS "sensors.c" "zmpt101b.c"
    INCLUDE_DIRS "include"
    REQUIRES adc esp_timer
)
