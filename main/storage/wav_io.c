#include "wav_io.h"

#include <inttypes.h>
#include <string.h>

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

esp_err_t wav_open_read(const char *path, wav_reader_t *r)
{
    memset(r, 0, sizeof(*r));

    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        printf("wav: cannot open %s\n", path);
        return ESP_ERR_NOT_FOUND;
    }

    uint8_t hdr[12];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)
        || memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        printf("wav: %s is not a RIFF/WAVE file\n", path);
        fclose(f);
        return ESP_ERR_INVALID_ARG;
    }

    bool have_fmt = false;
    uint32_t data_bytes = 0;
    long data_start = 0;

    for (;;) {
        uint8_t ch[8];
        if (fread(ch, 1, sizeof(ch), f) != sizeof(ch)) {
            break;      
        }
        uint32_t size = rd32(ch + 4);

        if (memcmp(ch, "fmt ", 4) == 0) {
            uint8_t fmt[16];
            if (size < sizeof(fmt) || fread(fmt, 1, sizeof(fmt), f) != sizeof(fmt)) {
                printf("wav: %s has a truncated fmt chunk\n", path);
                fclose(f);
                return ESP_ERR_INVALID_SIZE;
            }
            uint16_t format = rd16(fmt);
            uint16_t channels = rd16(fmt + 2);
            uint32_t rate = rd32(fmt + 4);
            uint16_t bits = rd16(fmt + 14);

            if (format != 1) {
                printf("wav: %s is format %u, expected 1 (uncompressed PCM)\n",
                       path, format);
                fclose(f);
                return ESP_ERR_NOT_SUPPORTED;
            }
            if (rate != WAV_RATE) {
                printf("wav: %s is %" PRIu32 " Hz, expected %d. The model is "
                       "trained at %d Hz and resampling is not done here.\n",
                       path, rate, WAV_RATE, WAV_RATE);
                fclose(f);
                return ESP_ERR_NOT_SUPPORTED;
            }
            if (channels != WAV_CHANNELS) {
                printf("wav: %s has %u channels, expected %d (mono)\n",
                       path, channels, WAV_CHANNELS);
                fclose(f);
                return ESP_ERR_NOT_SUPPORTED;
            }
            if (bits != WAV_BITS) {
                printf("wav: %s is %u-bit, expected %d\n", path, bits, WAV_BITS);
                fclose(f);
                return ESP_ERR_NOT_SUPPORTED;
            }
            have_fmt = true;
            if (fseek(f, (long)size - (long)sizeof(fmt), SEEK_CUR) != 0) {
                break;
            }
        } else if (memcmp(ch, "data", 4) == 0) {
            data_start = ftell(f);
            data_bytes = size;
            break;
        } else {
            if (fseek(f, (long)size + (size & 1), SEEK_CUR) != 0) {
                break;
            }
        }
    }

    if (!have_fmt) {
        printf("wav: %s has no fmt chunk\n", path);
        fclose(f);
        return ESP_ERR_INVALID_ARG;
    }
    if (data_bytes == 0) {
        printf("wav: %s has no data chunk, or it is empty\n", path);
        fclose(f);
        return ESP_ERR_INVALID_ARG;
    }

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return ESP_FAIL;
    }
    long file_end = ftell(f);
    uint32_t avail = (uint32_t)(file_end - data_start);
    if (data_bytes > avail) {
        printf("wav: %s claims %" PRIu32 " data bytes but holds %" PRIu32
               "; using what is there\n", path, data_bytes, avail);
        data_bytes = avail;
    }
    if (fseek(f, data_start, SEEK_SET) != 0) {
        fclose(f);
        return ESP_FAIL;
    }

    r->f = f;
    r->samples = data_bytes / sizeof(int16_t);
    r->data_start = data_start;
    return ESP_OK;
}

size_t wav_read(wav_reader_t *r, int16_t *dst, size_t count)
{
    return fread(dst, sizeof(int16_t), count, r->f);
}

void wav_close_read(wav_reader_t *r)
{
    if (r->f != NULL) {
        fclose(r->f);
        r->f = NULL;
    }
}

static void build_header(uint8_t *h, uint32_t data_bytes)
{
    memcpy(h, "RIFF", 4);
    wr32(h + 4, 36 + data_bytes);
    memcpy(h + 8, "WAVEfmt ", 8);
    wr32(h + 16, 16);                                   
    wr16(h + 20, 1);                                    
    wr16(h + 22, WAV_CHANNELS);
    wr32(h + 24, WAV_RATE);
    wr32(h + 28, WAV_RATE * WAV_CHANNELS * (WAV_BITS / 8));
    wr16(h + 32, WAV_CHANNELS * (WAV_BITS / 8));        
    wr16(h + 34, WAV_BITS);
    memcpy(h + 36, "data", 4);
    wr32(h + 40, data_bytes);
}

esp_err_t wav_open_write(const char *path, wav_writer_t *w)
{
    memset(w, 0, sizeof(*w));

    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        printf("wav: cannot create %s\n", path);
        return ESP_FAIL;
    }
    uint8_t h[44];
    build_header(h, 0);
    if (fwrite(h, 1, sizeof(h), f) != sizeof(h)) {
        printf("wav: cannot write the header of %s\n", path);
        fclose(f);
        return ESP_FAIL;
    }
    w->f = f;
    return ESP_OK;
}

esp_err_t wav_write(wav_writer_t *w, const int16_t *src, size_t count)
{
    if (fwrite(src, sizeof(int16_t), count, w->f) != count) {
        printf("wav: write failed after %" PRIu32 " samples (disk full, or the "
               "stick was pulled)\n", w->samples);
        return ESP_FAIL;
    }
    w->samples += (uint32_t)count;
    return ESP_OK;
}

esp_err_t wav_close_write(wav_writer_t *w)
{
    if (w->f == NULL) {
        return ESP_OK;
    }
    uint8_t h[44];
    build_header(h, w->samples * sizeof(int16_t));

    esp_err_t err = ESP_OK;
    if (fseek(w->f, 0, SEEK_SET) != 0
        || fwrite(h, 1, sizeof(h), w->f) != sizeof(h)) {
        printf("wav: could not patch the header; the file is unfinished\n");
        err = ESP_FAIL;
    }
    fclose(w->f);
    w->f = NULL;
    return err;
}
