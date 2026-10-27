Import("env")

from pathlib import Path


audio_source = (
    Path(env.subst("$PROJECT_LIBDEPS_DIR"))
    / env.subst("$PIOENV")
    / "ESP32-audioI2S"
    / "src"
    / "Audio.cpp"
)

if not audio_source.is_file():
    raise RuntimeError(f"ESP32-audioI2S source not found: {audio_source}")

source = audio_source.read_text()
default_dma = "    m_i2s_config.dma_buf_count        = 16;\n    m_i2s_config.dma_buf_len          = 512;"
previous_test_dma = "    m_i2s_config.dma_buf_count        = 4;\n    m_i2s_config.dma_buf_len          = 128;"
stable_dma = "    m_i2s_config.dma_buf_count        = 8;\n    m_i2s_config.dma_buf_len          = 256;"
reduced_dma = "    m_i2s_config.dma_buf_count        = 6;\n    m_i2s_config.dma_buf_len          = 192;"
clean_dma = "    m_i2s_config.dma_buf_count        = 4;\n    m_i2s_config.dma_buf_len          = 192;"
lower_dma = "    m_i2s_config.dma_buf_count        = 6;\n    m_i2s_config.dma_buf_len          = 160;"

for previous_dma in (default_dma, previous_test_dma, stable_dma, clean_dma, lower_dma):
    if previous_dma in source:
        source = source.replace(previous_dma, reduced_dma, 1)
        break
else:
    if reduced_dma not in source:
        raise RuntimeError("ESP32-audioI2S DMA configuration has changed")

if reduced_dma not in source:
    raise RuntimeError("ESP32-audioI2S DMA configuration has changed")

audio_source.write_text(source)