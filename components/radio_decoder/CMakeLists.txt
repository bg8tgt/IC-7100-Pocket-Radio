idf_component_register(
    SRCS "mp3_decoder.cpp" "radio_mp3_bridge.cpp"
    INCLUDE_DIRS "."
    REQUIRES esp_timer
)

# helix MP3 解码是纯整数热点。工程整体用 -Og（DEBUG 优化），C3 单核上解一帧
# 1152 样本要 30ms 以上，追不上 48kHz 的 24ms/帧节拍，I2S 必然持续欠载
#（声音沙哑、内容比真实时间短）。本组件单独提到 -O2，其余组件保持原样。
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
