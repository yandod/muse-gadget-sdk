/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * Speech from Google's Gemini TTS (CONFIG_MUSE_TTS_GEMINI), a cloud service:
 * one HTTPS request per sentence, the audio back as base64 in the JSON. The
 * request follows ai.google.dev/gemini-api/docs/speech-generation (the
 * Interactions API) and asks for raw 16-bit PCM at 16 kHz. The service takes
 * about four seconds before the first byte whatever the length, so muse_tts
 * runs several of these at once, each with a connection of its own that is
 * kept for the next sentence.
 *
 * The reply is decoded as it arrives: a small state machine finds the first
 * long "data" string and base64-decodes it straight into the PCM buffer, so
 * the JSON is never held. A WAV is accepted too, at any sample rate.
 *
 * The API key is a Kconfig string, so it is in the firmware image and in the
 * build's sdkconfig: keep both out of the repository.
 */
#include "muse_tts_gemini.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"

/* The key comes from the MUSE_TTS_GEMINI_API_KEY environment variable at build
 * time (esp32/.env, see the Makefile); the Kconfig string is the fallback. */
#ifdef MUSE_TTS_GEMINI_API_KEY
#define GEMINI_API_KEY MUSE_TTS_GEMINI_API_KEY
#else
#define GEMINI_API_KEY CONFIG_MUSE_TTS_GEMINI_API_KEY
#endif

static const char *TAG = "muse_tts_gemini";

#define URL "https://generativelanguage.googleapis.com/v1beta/interactions"
#define OUT_RATE 16000
#define OUT_MAX (320 * 1024)   /* bytes of PCM: 10 s */
#define AUDIO_MIN_CHARS 2048   /* a "data" string shorter than this isn't the audio */
#define TIMEOUT_MS 30000

struct muse_tts_gemini {
    esp_http_client_handle_t client;
    /* Parser state, per request. */
    int st;            /* 0 looking for "data", 1 between it and the value, 2 inside the value */
    int m;             /* characters of "data" matched in state 0 */
    int sm;            /* characters of "sample_rate" matched in state 0; state 3 reads its number */
    int sr_cur, sr;    /* the number being read; the rate the reply declared (0: none) */
    bool esc;
    uint8_t *out;
    size_t out_n, keep_n, str_start, str_chars;
    uint32_t acc;
    int bits;
    bool got, truncated;
    int status;
    char err[320];
    size_t err_n;
};

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    return c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
}

static void feed_char(muse_tts_gemini_t *g, unsigned char c)
{
    static const char key[] = "\"data\"";
    static const char rate_key[] = "\"sample_rate\"";
    switch (g->st) {
    case 3:
        /* The number after "sample_rate". Some models ignore the rate asked for and answer 24 kHz. */
        if (c >= '0' && c <= '9') {
            g->sr_cur = g->sr_cur * 10 + (c - '0');
        } else if (g->sr_cur || (c != ' ' && c != ':')) {
            if (g->sr_cur >= 8000 && g->sr_cur <= 96000) {
                g->sr = g->sr_cur;
            }
            g->st = 0;
        }
        break;
    case 0:
        if (c == (unsigned char)rate_key[g->sm]) {
            if (++g->sm == 13) {
                g->sm = 0;
                g->sr_cur = 0;
                g->st = 3;
                break;
            }
        } else {
            g->sm = c == '"' ? 1 : 0;
        }
        if (c == (unsigned char)key[g->m]) {
            if (++g->m == 6) {
                g->st = 1;
                g->m = 0;
            }
        } else {
            g->m = c == '"' ? 1 : 0;
        }
        break;
    case 1:
        if (c == '"') {
            g->st = 2;
            g->esc = false;
            g->str_start = g->out_n;
            g->str_chars = 0;
            g->acc = 0;
            g->bits = 0;
        } else if (c != ' ' && c != ':') {
            g->st = 0;
        }
        break;
    default:
        if (g->esc) {
            g->esc = false;   /* "\/": the slash is a base64 digit */
            if (c != '/') {
                break;
            }
        } else if (c == '\\') {
            g->esc = true;
            break;
        } else if (c == '"') {
            if (!g->got && g->str_chars >= AUDIO_MIN_CHARS) {
                g->got = true;
                g->keep_n = g->out_n;
            } else {
                g->out_n = g->got ? g->keep_n : g->str_start;   /* a short string, or a second one */
            }
            g->st = 0;
            break;
        }
        {
            const int v = b64_val(c);
            if (v < 0) {
                break;
            }
            g->str_chars++;
            g->acc = g->acc << 6 | (uint32_t)v;
            g->bits += 6;
            if (g->bits >= 8) {
                g->bits -= 8;
                if (g->out_n < OUT_MAX) {
                    g->out[g->out_n++] = (uint8_t)(g->acc >> g->bits);
                } else {
                    g->truncated = true;
                }
            }
        }
        break;
    }
}

static esp_err_t on_event(esp_http_client_event_t *evt)
{
    muse_tts_gemini_t *g = (muse_tts_gemini_t *)evt->user_data;
    if (evt->event_id != HTTP_EVENT_ON_DATA || !g->out) {
        return ESP_OK;
    }
    g->status = esp_http_client_get_status_code(evt->client);
    const uint8_t *p = (const uint8_t *)evt->data;
    if (g->status != 200) {
        for (int i = 0; i < evt->data_len && g->err_n < sizeof(g->err) - 1; i++) {
            g->err[g->err_n++] = (char)p[i];   /* the service says why: a bad key, the quota, a model */
        }
        return ESP_OK;
    }
    for (int i = 0; i < evt->data_len; i++) {
        feed_char(g, p[i]);
    }
    return ESP_OK;
}

static uint32_t le32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static size_t json_escape(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (; *in && o + 8 < cap; in++) {
        const unsigned char c = (unsigned char)*in;
        if (c == '"' || c == '\\') {
            out[o++] = '\\';
            out[o++] = (char)c;
        } else if (c == '\n') {
            out[o++] = '\\';
            out[o++] = 'n';
        } else if (c < 0x20) {
            out[o++] = ' ';
        } else {
            out[o++] = (char)c;
        }
    }
    out[o] = '\0';
    return o;
}

muse_tts_gemini_t *muse_tts_gemini_new(void)
{
    muse_tts_gemini_t *g = calloc(1, sizeof(*g));
    if (!g) {
        return NULL;
    }
    esp_http_client_config_t cfg = {
        .url = URL,
        .method = HTTP_METHOD_POST,
        .timeout_ms = TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
        .keep_alive_enable = true,
        .event_handler = on_event,
        .user_data = g,
    };
    g->client = esp_http_client_init(&cfg);
    if (!g->client) {
        free(g);
        return NULL;
    }
    esp_http_client_set_header(g->client, "Content-Type", "application/json");
    esp_http_client_set_header(g->client, "x-goog-api-key", GEMINI_API_KEY);
    return g;
}

bool muse_tts_gemini(muse_tts_gemini_t *g, const char *text, int16_t **pcm_out, size_t *frames_out)
{
    if (!GEMINI_API_KEY[0]) {
        ESP_LOGE(TAG, "no API key: put MUSE_TTS_GEMINI_API_KEY in esp32/.env");
        return false;
    }
    char esc[1100];
    json_escape(text, esc, sizeof(esc));
    char req[1500];
    const int req_len = snprintf(req, sizeof(req),
                                 "{\"model\":\"%s\",\"input\":\"%s\","
                                 "\"response_format\":{\"type\":\"audio\",\"mime_type\":\"audio/l16\",\"sample_rate\":%d},"
                                 "\"generation_config\":{\"speech_config\":[{\"voice\":\"%s\"}]}}",
                                 CONFIG_MUSE_TTS_GEMINI_MODEL, esc, OUT_RATE, CONFIG_MUSE_TTS_GEMINI_VOICE);
    if (req_len <= 0 || req_len >= (int)sizeof(req)) {
        ESP_LOGE(TAG, "request too long");
        return false;
    }
    uint8_t *out = heap_caps_malloc(OUT_MAX + 16, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) {
        ESP_LOGE(TAG, "no PSRAM for the audio");
        return false;
    }

    const int64_t t0 = esp_timer_get_time();
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 2; attempt++) {
        g->st = g->m = g->sm = g->sr = g->sr_cur = 0;
        g->out = out;
        g->out_n = g->keep_n = 0;
        g->got = g->truncated = false;
        g->status = 0;
        g->err_n = 0;
        esp_http_client_set_post_field(g->client, req, req_len);
        err = esp_http_client_perform(g->client);
        /* A kept connection the service closed meanwhile fails before any data: once more, fresh. */
        if (err == ESP_OK || g->status != 0 || g->out_n != 0) {
            break;
        }
        esp_http_client_close(g->client);
    }
    g->out = NULL;
    const int64_t t_net = esp_timer_get_time() - t0;
    g->err[g->err_n] = '\0';
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "request failed after %.1f s: %s", t_net / 1e6, esp_err_to_name(err));
        esp_http_client_close(g->client);
        heap_caps_free(out);
        return false;
    }
    if (g->status != 200) {
        ESP_LOGE(TAG, "HTTP %d after %.1f s: %.300s", g->status, t_net / 1e6, g->err);
        heap_caps_free(out);
        return false;
    }
    if (!g->got) {
        ESP_LOGE(TAG, "no audio in the reply after %.1f s", t_net / 1e6);
        heap_caps_free(out);
        return false;
    }

    uint8_t *pcm = out;
    size_t n = g->keep_n;
    int rate = g->sr ? g->sr : OUT_RATE;
    if (n > 44 && !memcmp(out, "RIFF", 4)) {
        /* A WAV: find fmt and data (the header isn't always 44 bytes). */
        size_t p = 12;
        const uint8_t *data = NULL;
        size_t data_n = 0;
        while (p + 8 <= n) {
            const uint32_t sz = le32(out + p + 4);
            if (!memcmp(out + p, "fmt ", 4) && p + 16 <= n) {
                rate = (int)le32(out + p + 12);
            } else if (!memcmp(out + p, "data", 4)) {
                data = out + p + 8;
                data_n = n - (p + 8) < sz ? n - (p + 8) : sz;
                break;
            }
            p += 8 + sz + (sz & 1);
        }
        if (!data) {
            ESP_LOGE(TAG, "WAV without a data chunk");
            heap_caps_free(out);
            return false;
        }
        memmove(out, data, data_n);
        n = data_n;
    }
    size_t frames = n / 2;
    if (rate != OUT_RATE && rate > 0) {
        /* Linear, for a service that gave another rate (24 kHz by default). */
        const int16_t *in = (const int16_t *)(const void *)pcm;
        const size_t cap = (size_t)((uint64_t)frames * OUT_RATE / (uint32_t)rate) + 4;
        int16_t *res = heap_caps_malloc(cap * sizeof(int16_t) + 16, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!res) {
            heap_caps_free(out);
            return false;
        }
        const uint64_t step = ((uint64_t)rate << 16) / OUT_RATE;
        uint64_t pos = 0;
        size_t o = 0;
        while (o < cap && (pos >> 16) + 1 < frames) {
            const size_t i = (size_t)(pos >> 16);
            const int32_t a = in[i], b = in[i + 1];
            res[o++] = (int16_t)(a + (int32_t)(((int64_t)(b - a) * (int64_t)(pos & 0xffff)) >> 16));
            pos += step;
        }
        heap_caps_free(out);
        *pcm_out = res;
        *frames_out = o;
        frames = o;
    } else {
        /* Give back what the audio didn't use: this buffer is held until it is played. */
        uint8_t *fit = heap_caps_realloc(out, frames * 2 + 16, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        *pcm_out = (int16_t *)(void *)(fit ? fit : out);
        *frames_out = frames;
    }
    ESP_LOGI(TAG, "%.2f s of audio at %d Hz after %.2f s%s", (double)frames / OUT_RATE, rate, t_net / 1e6,
             g->truncated ? " (cut at the 10 s buffer)" : "");
    return frames > 0;
}
