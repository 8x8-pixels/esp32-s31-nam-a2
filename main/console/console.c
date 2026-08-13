#include "console.h"

#include <dirent.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_console.h"
#include "esp_timer.h"

#include "audio_pipeline.h"
#include "monitor.h"
#include "nam_a2_check.h"
#include "nam_a2_diag.h"
#include "nam_a2_model.h"
#include "nam_model.h"
#include "render.h"
#include "uac_host.h"
#include "usb_msc.h"
#include "wav_io.h"

#define SAMPLE_RATE_HZ 48000

#define BLOCK_SIZE_SAMPLES AUDIO_BLOCK_SAMPLES
#define DEADLINE_US AUDIO_BLOCK_DEADLINE_US

#define NAM_BUDGET_REQUIRED 6500
#define BLOCKS_PER_SECOND (SAMPLE_RATE_HZ / BLOCK_SIZE_SAMPLES)

#define STAT_SETTLE_SECONDS 3

static int nam_render_command(int argc, char **argv);

static void print_audio_status(void)
{
    uac_host_status_t status;
    uac_host_get_status(&status);

    printf("UAC device:\n");
    if (status.rx_connected || status.tx_connected) {
        printf("  VID:PID  : %04x:%04x\n", status.vid, status.pid);
    }
    printf("  RX (guitar-in)     : %s", status.rx_connected ? "connected" : "not connected");
    if (status.rx_connected) {
        printf(" (%" PRIu32 " Hz, %u ch, %u-bit)", status.rx_sample_freq, status.rx_channels,
               status.rx_bit_resolution);
    }
    printf("\n");
    printf("  TX (headphone-out) : %s", status.tx_connected ? "connected" : "not connected");
    if (status.tx_connected) {
        printf(" (%" PRIu32 " Hz, %u ch, %u-bit)", status.tx_sample_freq, status.tx_channels,
               status.tx_bit_resolution);
    }
    printf("\n");
}

static int audio_rxch_command(int argc, char **argv)
{
    uac_host_status_t status;
    uac_host_get_status(&status);

    if (argc == 1) {
        printf("audio rxch: current=%u (0=left, 1=right), rx_channels=%u\n",
               uac_host_get_rx_channel_index(), status.rx_channels);
        return 0;
    }
    if (argc != 2) {
        printf("usage: audio rxch [index]\n");
        return 1;
    }

    char *end = NULL;
    long index = strtol(argv[1], &end, 10);
    if (end == argv[1] || *end != '\0' || index < 0 || index >= 255) {
        printf("usage: audio rxch [index]\n");
        return 1;
    }
    if (status.rx_channels > 0 && index >= status.rx_channels) {
        printf("audio rxch failed: RX device only reports %u channel(s)\n", status.rx_channels);
        return 1;
    }

    uac_host_set_rx_channel_index((uint8_t)index);
    printf("audio rxch: OK (now %u)\n", uac_host_get_rx_channel_index());
    return 0;
}

static int audio_volume_command(int argc, char **argv)
{
    if (argc == 1) {
        printf("audio volume: %+.1f dB", audio_pipeline_get_volume_db());
        uint32_t c = audio_pipeline_clip_count();
        if (c) {
            printf(", %" PRIu32 " clipped samples", c);
        }
        printf("\n");
        return 0;
    }
    if (argc != 2) {
        printf("usage: audio volume [dB]   (%.0f..%+.0f, 0 = unity)\n",
               AUDIO_VOLUME_MIN_DB, AUDIO_VOLUME_MAX_DB);
        return 1;
    }
    char *end = NULL;
    float db = strtof(argv[1], &end);
    if (end == argv[1] || *end != '\0' || !audio_pipeline_set_volume_db(db)) {
        printf("audio volume: %.0f..%+.0f dB\n",
               AUDIO_VOLUME_MIN_DB, AUDIO_VOLUME_MAX_DB);
        return 1;
    }
    
    audio_pipeline_clip_reset();
    printf("audio volume: %+.1f dB\n", audio_pipeline_get_volume_db());
    return 0;
}

static int audio_ingain_command(int argc, char **argv)
{
    if (argc == 1) {
        printf("audio ingain: %+.1f dB", audio_pipeline_get_ingain_db());
        uint32_t c = audio_pipeline_ingain_clip_count();
        if (c) {
            printf(", %" PRIu32 " clipped samples", c);
        }
        float pk = audio_pipeline_input_peak_dbfs();
        if (pk > -200.0f) {
            printf("; input peak %+.1f dBFS, model sees %+.1f dBFS",
                   pk, pk + audio_pipeline_get_ingain_db());
        }
        printf("\n");
        return 0;
    }
    if (argc != 2) {
        printf("usage: audio ingain [dB]   (%.0f..%+.0f, 0 = unity)\n",
               AUDIO_INGAIN_MIN_DB, AUDIO_INGAIN_MAX_DB);
        return 1;
    }
    char *end = NULL;
    float db = strtof(argv[1], &end);
    if (end == argv[1] || *end != '\0' || !audio_pipeline_set_ingain_db(db)) {
        printf("audio ingain: %.0f..%+.0f dB\n",
               AUDIO_INGAIN_MIN_DB, AUDIO_INGAIN_MAX_DB);
        return 1;
    }
    printf("audio ingain: %+.1f dB\n", audio_pipeline_get_ingain_db());
    float pk = audio_pipeline_input_peak_dbfs();
    if (pk > -200.0f && pk + audio_pipeline_get_ingain_db() > -6.0f) {
        printf("  warning: model input %+.1f dBFS exceeds -6 dBFS sizing\n",
               pk + audio_pipeline_get_ingain_db());
    }
    return 0;
}

static int audio_command(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "rxch") == 0) {
        return audio_rxch_command(argc - 1, argv + 1);
    }
    if (argc >= 2 && strcmp(argv[1], "volume") == 0) {
        return audio_volume_command(argc - 1, argv + 1);
    }
    if (argc >= 2 && strcmp(argv[1], "ingain") == 0) {
        return audio_ingain_command(argc - 1, argv + 1);
    }

    if (argc != 2) {
        printf("usage: audio <start|stop|bypass|status|rxch|volume|ingain>\n");
        return 1;
    }

    if (strcmp(argv[1], "start") == 0) {
        if (!audio_pipeline_uac_connected()) {
            printf("audio start failed: UAC device not connected\n");
            return 1;
        }
        audio_pipeline_set_running(true);
        printf("audio start: OK\n");
    } else if (strcmp(argv[1], "stop") == 0) {
        audio_pipeline_set_running(false);
        printf("audio stop: OK\n");
    } else if (strcmp(argv[1], "bypass") == 0) {
        bool bypass = !audio_pipeline_is_bypass();
        audio_pipeline_set_bypass(bypass);
        printf("audio bypass: %s\n", bypass ? "on" : "off");
    } else if (strcmp(argv[1], "status") == 0) {
        print_audio_status();
    } else {
        printf("usage: audio <start|stop|bypass|status|rxch|volume|ingain>\n");
        return 1;
    }
    return 0;
}

static int stat_command(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "reset") == 0) {
        monitor_reset();
        nam_a2_diag_reset();
        
        audio_pipeline_input_peak_reset();
        printf("stat reset: OK\n");
        return 0;
    }
    
    if (argc == 3 && strcmp(argv[1], "arm") == 0) {
        long secs = strtol(argv[2], NULL, 10);
        if (secs <= 0 || secs > 3600) {
            printf("usage: stat arm <seconds>\n");
            return 1;
        }
        uint32_t settle = STAT_SETTLE_SECONDS * BLOCKS_PER_SECOND;
        uint32_t count = (uint32_t)secs * BLOCKS_PER_SECOND;
        
        monitor_arm(settle, count);
        nam_a2_diag_arm(settle, count);
        audio_pipeline_input_peak_reset();
        printf("stat arm: %ld s (%" PRIu32 " blocks) after a %d s settle;"
               " freezes on its own\n", secs, count, STAT_SETTLE_SECONDS);
        return 0;
    }
    if (argc != 1) {
        printf("usage: stat [reset|arm <seconds>]\n");
        return 1;
    }

    monitor_stats_t stats;
    monitor_get_stats(&stats);

    uint32_t win_remaining = 0;
    monitor_window_t win = monitor_window(&win_remaining);
    static const char *kWindow[] = { "free-running", "settling", "OPEN", "closed" };

    printf("Audio:\n");
    
    printf("  Window         : %s", kWindow[win]);
    if (win == MONITOR_WINDOW_SETTLING || win == MONITOR_WINDOW_OPEN) {
        printf(" (%" PRIu32 " blocks left)", win_remaining);
    }
    printf("\n");
    printf("  Fs             : %d Hz\n", SAMPLE_RATE_HZ);
    printf("  Block          : %d samples\n", BLOCK_SIZE_SAMPLES);
    printf("  Connected      : %s\n", audio_pipeline_uac_connected() ? "yes" : "no");
    printf("  Running        : %s\n", audio_pipeline_is_running() ? "yes" : "no");
    printf("  Bypass         : %s\n", audio_pipeline_is_bypass() ? "yes" : "no");
    
    {
        float ing = audio_pipeline_get_ingain_db();
        float pk = audio_pipeline_input_peak_dbfs();
        uint32_t inclip = audio_pipeline_ingain_clip_count();
        printf("  Input gain     : %+.1f dB%s\n", ing, ing == 0.0f ? " (unity)" : "");
        
        if (pk > -200.0f) {
            printf("  Input peak     : %+.1f dBFS, model sees %+.1f dBFS%s\n",
                   pk, pk + ing, (pk + ing) > -6.0f ? "  ABOVE the -6 dBFS sizing" : "");
        } else {
            printf("  Input peak     : no signal yet\n");
        }
        if (inclip) {
            printf("                 : %" PRIu32 " samples CLIPPED before the model\n",
                   inclip);
        }

        float vol = audio_pipeline_get_volume_db();
        uint32_t clipped = audio_pipeline_clip_count();
        printf("  Master volume  : %+.1f dB%s\n", vol,
               vol == 0.0f ? " (unity)" : "");
        if (clipped) {
            printf("                 : %" PRIu32 " samples CLIPPED by it\n", clipped);
        }
    }
    printf("  Blocks         : %" PRIu32 "\n", stats.blocks_processed);
    printf("  Deadline miss  : %" PRIu32 "\n", stats.deadline_miss_count);
    printf("  Input overrun  : %" PRIu32 "\n", stats.input_overrun_count);
    printf("  Output underrun: %" PRIu32 "\n", stats.output_underrun_count);
    printf("  Output overrun : %" PRIu32 "\n", stats.output_overrun_count);
    printf("  USB xfer error : %" PRIu32 "\n", stats.usb_transfer_error_count);
    
    if (audio_pipeline_model_active()) {
        const nam_a2_model_t *model = audio_pipeline_active_model();
        printf("  Model          : %s (A2 Full, sha256:%s)\n",
               model->name, model->sha256);
    } else {
        printf("  Model          : pass-through\n");
    }
    printf("  Proc time avg  : %lld us\n", (long long)stats.process_time_us_avg);
    printf("  Proc time max  : %lld us\n", (long long)stats.process_time_us_max);
    printf("  Deadline       : %d us\n", DEADLINE_US);

    
    if (stats.blocks_processed) {
        printf("  Cycles/sample  : %" PRIu32 " min, %" PRIu32 " avg, %" PRIu32 " max\n",
               stats.cycles_min / BLOCK_SIZE_SAMPLES,
               stats.cycles_avg / BLOCK_SIZE_SAMPLES,
               stats.cycles_max / BLOCK_SIZE_SAMPLES);
        if (stats.cycles_p99 && stats.cycles_p999) {
            printf("                 : %" PRIu32 " p99, %" PRIu32 " p999 (+-%d)\n",
                   stats.cycles_p99 / BLOCK_SIZE_SAMPLES,
                   stats.cycles_p999 / BLOCK_SIZE_SAMPLES,
                   MONITOR_CYCLE_BUCKET / BLOCK_SIZE_SAMPLES);
        }
        if (stats.cycles_overflow) {
            printf("                 : %" PRIu32 " blocks past %d cycles\n",
                   stats.cycles_overflow,
                   MONITOR_CYCLE_BUCKETS * MONITOR_CYCLE_BUCKET);
        }
        printf("  Budget         : required < %d cycles/sample\n",
               NAM_BUDGET_REQUIRED);
    }

    return 0;
}

static void nam_info(void)
{
    const nam_a2_model_t *model = audio_pipeline_active_model();
    if (model == NULL) {
        model = nam_model_get(0);
    }
    printf("Model:\n");
    printf("  Name       : %s\n", model->name);
    printf("  Source     : .nam sha256:%s\n", model->sha256);
    printf("  Geometry   : A2 Full, %d channels, %d layers, head %d taps\n",
           NAM_A2_CHANNELS, NAM_A2_LAYERS, NAM_A2_HEAD_TAPS);
    printf("  Block      : %d samples, prewarm %d\n",
           NAM_A2_BLOCK, NAM_A2_PREWARM_SAMPLES);
    printf("  Weights    : %u bytes in the DRAM arena\n",
           (unsigned)(nam_model_map()->total_words * sizeof(int16_t)));
    printf("  Loaded     : %s\n",
           audio_pipeline_model_active() ? "yes" : "no (audio passes through)");
}

static int nam_command(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "info") == 0) {
        nam_info();
        return 0;
    }
    if (strcmp(argv[1], "diag") == 0) {
        nam_a2_diag_report();
        return 0;
    }
    if (strcmp(argv[1], "diagreset") == 0) {
        nam_a2_diag_reset();
        printf("nam diag reset: OK\n");
        return 0;
    }
    if (strcmp(argv[1], "render") == 0) {
        return nam_render_command(argc - 1, argv + 1);
    }
    if (strcmp(argv[1], "layers") == 0) {
        nam_a2_layer_check();
        return 0;
    }
    if (strcmp(argv[1], "ring") == 0) {
        nam_a2_ring_check();
        return 0;
    }

    if (strcmp(argv[1], "check") == 0 || strcmp(argv[1], "perf") == 0) {
        if (audio_pipeline_is_running()) {
            printf("nam: stop audio first ('audio stop'); this shares the model "
                   "state with the audio path\n");
            return 1;
        }
        if (strcmp(argv[1], "perf") == 0) {
            nam_a2_perf();
            return 0;
        }
        if (!audio_pipeline_model_active()) {
            printf("nam: the model is not loaded; nothing to check\n");
            return 1;
        }
        nam_a2_block_check();
        return 0;
    }
    printf("nam: unknown subcommand '%s'\n", argv[1]);
    return 1;
}

static int model_command(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "info") == 0) {
        nam_info();
        return 0;
    }
    if (strcmp(argv[1], "list") == 0) {
        const nam_a2_model_t *active = audio_pipeline_active_model();
        printf("Embedded models:\n");
        for (size_t i = 0; i < nam_model_count(); i++) {
            const nam_a2_model_t *model = nam_model_get(i);
            printf("  %u: %s (A2 Full, sha256:%s)%s\n", (unsigned)i,
                   model->name, model->sha256, model == active ? " [loaded]" : "");
        }
        return 0;
    }
    if (strcmp(argv[1], "load") == 0) {
        if (argc != 3) {
            printf("usage: model load <index>\n");
            return 1;
        }
        char *end = NULL;
        long index = strtol(argv[2], &end, 10);
        if (end == argv[2] || *end != '\0' || index < 0
            || (size_t)index >= nam_model_count()) {
            printf("model load: invalid index; use 'model list'\n");
            return 1;
        }
        if (audio_pipeline_is_running()) {
            printf("model load: stop audio first ('audio stop')\n");
            return 1;
        }
        const nam_a2_model_t *model = nam_model_get((size_t)index);
        printf("model load %ld: copying %s from rodata and prewarming on HP1...\n",
               index, model->name);
        esp_err_t err = audio_pipeline_load_model((size_t)index);
        if (err != ESP_OK) {
            printf("model load %ld: failed (%s)\n", index, esp_err_to_name(err));
            return 1;
        }
        printf("model load %ld: OK\n", index);
        return 0;
    }
    printf("usage: model [info|list|load <index>]\n");
    return 1;
}

static int usb_command(int argc, char **argv)
{

    if (argc >= 2 && strcmp(argv[1], "raw") == 0) {
        usb_msc_dump_sector0();
        return 0;
    }
    if (!usb_msc_mounted()) {
        printf("usb: nothing mounted at %s (FAT32 expected)\n", USB_MSC_MOUNT_POINT);
        return 1;
    }

    uint64_t total = 0, freeb = 0;
    usb_msc_space(&total, &freeb);
    printf("usb: mounted at %s, %llu MB total, %llu MB free\n",
           USB_MSC_MOUNT_POINT,
           (unsigned long long)(total / (1024 * 1024)),
           (unsigned long long)(freeb / (1024 * 1024)));

    if (argc >= 2 && strcmp(argv[1], "ls") == 0) {
        DIR *d = opendir(USB_MSC_MOUNT_POINT);
        if (d == NULL) {
            printf("usb: cannot read %s\n", USB_MSC_MOUNT_POINT);
            return 1;
        }
        struct dirent *e;
        int n = 0;
        while ((e = readdir(d)) != NULL) {
            char path[280];
            struct stat st;
            snprintf(path, sizeof(path), "%s/%s", USB_MSC_MOUNT_POINT, e->d_name);
            if (stat(path, &st) == 0) {
                printf("  %-32s %10ld bytes\n", e->d_name, (long)st.st_size);
            } else {
                printf("  %-32s\n", e->d_name);
            }
            n++;
        }
        closedir(d);
        printf("  %d entries\n", n);
    }
    return 0;
}

static int nam_render_command(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: nam render <in.wav>\n"
               "  Writes <model>_<in>.wav beside the input.\n"
               "  48 kHz 16-bit mono only.\n");
        return 1;
    }
    if (!usb_msc_mounted()) {
        printf("nam render: nothing mounted at %s\n", USB_MSC_MOUNT_POINT);
        return 1;
    }
    if (audio_pipeline_is_running()) {
        printf("nam render: stop audio first ('audio stop')\n");
        return 1;
    }

    wav_reader_t probe;
    if (wav_open_read(argv[1], &probe) != ESP_OK) {
        return 1;
    }
    double secs = (double)probe.samples / WAV_RATE;
    wav_close_read(&probe);
    printf("nam render: %.2f s of audio, expect roughly %.0f s\n",
           secs, secs * 1.2);

    return render_file(argv[1]) == ESP_OK ? 0 : 1;
}

void console_register_commands(void)
{
    const esp_console_cmd_t audio_cmd = {
        .command = "audio",
        .help = "Audio pipeline control",
        .hint = "<start|stop|bypass|status|rxch [i]|volume [dB]|ingain [dB]>",
        .func = &audio_command,
    };
    const esp_console_cmd_t stat_cmd = {
        .command = "stat",
        .help = "Print audio pipeline statistics",
        .hint = "[reset|arm <seconds>]",
        .func = &stat_command,
    };
    const esp_console_cmd_t nam_cmd = {
        .command = "nam",
        .help = "Model info, HP1 self-checks, and offline WAV rendering",
        .hint = "[info|check|layers|ring|perf|render <in.wav>|diag|diagreset]",
        .func = &nam_command,
    };
    const esp_console_cmd_t model_cmd = {
        .command = "model",
        .help = "List or load a model embedded in rodata",
        .hint = "[info|list|load <index>]",
        .func = &model_command,
    };
    const esp_console_cmd_t usb_cmd = {
        .command = "usb",
        .help = "USB mass storage status",
        .hint = "[ls|raw]",
        .func = &usb_command,
    };

    ESP_ERROR_CHECK(esp_console_cmd_register(&audio_cmd));
    ESP_ERROR_CHECK(esp_console_cmd_register(&stat_cmd));
    ESP_ERROR_CHECK(esp_console_cmd_register(&nam_cmd));
    ESP_ERROR_CHECK(esp_console_cmd_register(&model_cmd));
    ESP_ERROR_CHECK(esp_console_cmd_register(&usb_cmd));
}
