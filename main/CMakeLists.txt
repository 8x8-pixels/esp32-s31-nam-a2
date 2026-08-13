idf_component_register(
    SRCS
        main.c
        audio/audio_ring.c
        audio/audio_pipeline.c
        audio/uac_host.c
        console/console.c
        console/monitor.c
        nam/nam_a2_full.c
        nam/nam_model.c
        nam/nam_a2_check.c
        nam/nam_a2_stream_check.c
        nam/nam_a2_diag.c
        nam/nam_kernel_s31_layer.S
        nam/nam_kernel_s31_head.S
        nam/nam_kernel_s31_ring.S
        nam/nam_a2_model.c
        nam/nam_a2_vectors.c
        storage/usb_msc.c
        storage/wav_io.c
        storage/render.c
    INCLUDE_DIRS
        .
        audio
        console
        nam
        storage
    REQUIRES
        freertos
        console
        nvs_flash
        spi_flash
        esp_timer
        heap
        soc
        usb_host_uac
        usb_host_msc
        fatfs
        vfs
)

# Per-segment cycle stamps inside the block, for diagnosing which stage a
# latency tail comes from. They cost about 13 cycles/sample on the block
# minimum, so they are off unless asked for:
#
#     idf.py -DNAM_DIAG=1 build
#
if(NAM_DIAG)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NAM_A2_DIAG=1)
endif()
