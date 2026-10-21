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
 * On-device Japanese TTS experiment: sanoTTS-jp's C99 core (kana input, no
 * dictionary), run on a task of its own. The weights are mapped from the
 * "model" partition, the arena lives in PSRAM, and the audio goes to a PSRAM
 * buffer at 16 kHz for the voice task to play. This file only measures
 * whether that is fast enough inside a running Muse; it logs the real-time
 * factor, the time to the first audio and the internal RAM it leaves.
 *
 * The call sequence follows sanoTTS-jp's esp32/main/main.c (synth_once) and
 * saan_model.c, which is MIT; the weights are not (see its LICENSE-MODEL.md).
 */
#include "muse_tts.h"

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#if CONFIG_MUSE_TTS_SANO
#include "g2p.h"
#include "saanotts.h"
#include "saanotts_stream.h"
#endif
#if CONFIG_MUSE_TTS_SANO_KANJI
#include "saan_dict.h"
#include "saan_kanji.h"
#endif
#if CONFIG_MUSE_TTS_GEMINI
#include "muse_tts_gemini.h"
#endif

static const char *TAG = "muse_tts";

#if CONFIG_MUSE_TTS_SANO
#define MODEL_LABEL "model"
#define MODEL_SUBTYPE 0x42          /* partitions_muse_tts.csv */
#if CONFIG_MUSE_TTS_SANO_KANJI
#define ARENA_BYTES (136 * 1024)    /* kanji path: Viterbi for a 1024-byte key needs 138,304 B less the arena prefix */
#else
#define ARENA_BYTES (116 * 1024)    /* kana path: saan_stream_arena_peak(350) + margin */
#endif
#define MAX_IDS 350                 /* what the student was trained on */
#endif
#define MAX_INPUT_BYTES 384         /* after cleaning: digits and newlines grow to 3 bytes each */
#if CONFIG_MUSE_TTS_SANO
#define IDS_CAP (2 * MAX_INPUT_BYTES + 3)
#define OUT_RATE 16000
#define TASK_STACK 16384            /* the FFT alone takes 4 KB of locals */
#define TASK_PRIO 5
#define TASK_CORE 0
#define FNV_OFFSET 1469598103934665603ull
#define FNV_PRIME 1099511628211ull
#define REFERENCE_TEXT "きょ][おわよ][いて][んきです°ね"
#define REFERENCE_FNV 0x390bf4b2aef8f2ecull   /* sanoTTS-jp's checksum for it (W8A8 + PIE) */
#endif

static muse_tts_sink_t s_sink;
static volatile bool s_busy;
#if CONFIG_MUSE_TTS_SANO
static saan_weights s_w;
static bool s_model_ok;
static uint8_t *s_arena;
static int32_t s_ids[IDS_CAP];

/* Linear 22.05 kHz -> 16 kHz, one input sample at a time. `pos` is the output
 * sample's position on the input's index axis (Q16); `prev` is the input
 * sample before the one being pushed. */
typedef struct {
    int64_t pos, idx, step;
    int32_t prev;
} resampler_t;

static void rs_init(resampler_t *r)
{
    r->pos = 0;
    r->idx = 0;
    r->prev = 0;
    r->step = ((int64_t)SAAN_SR << 16) / OUT_RATE;
}

static size_t rs_push(resampler_t *r, int32_t x, int16_t *out)
{
    size_t n = 0;
    while (r->pos <= (r->idx << 16)) {
        int64_t frac = r->pos - ((r->idx - 1) << 16);   /* 0..65536 */
        out[n++] = (int16_t)(r->prev + (((int64_t)(x - r->prev) * frac) >> 16));
        r->pos += r->step;
    }
    r->prev = x;
    r->idx++;
    return n;
}

static bool open_model(void)
{
    if (s_model_ok) {
        return true;
    }
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, MODEL_SUBTYPE, MODEL_LABEL);
    if (!part) {
        ESP_LOGE(TAG, "no '%s' partition: flash partitions_muse_tts.csv and the weights", MODEL_LABEL);
        return false;
    }
    const void *ptr = NULL;
    esp_partition_mmap_handle_t handle;
    esp_err_t err = esp_partition_mmap(part, 0, part->size, ESP_PARTITION_MMAP_DATA, &ptr, &handle);
    if (err != ESP_OK || !ptr) {
        ESP_LOGE(TAG, "mmap of the model partition: %s", esp_err_to_name(err));
        return false;
    }
    /* An unaligned base faults deep inside the first conv, far from the cause. */
    if ((uintptr_t)ptr & 15u) {
        ESP_LOGE(TAG, "model blob at %p isn't 16-byte aligned", ptr);
        return false;
    }
    saan_status s = saan_weights_open(&s_w, ptr, part->size);
    if (s != SAAN_OK) {
        ESP_LOGE(TAG, "saan_weights_open: %s (is the int8 v2 blob flashed?)", saan_strerror(s));
        return false;
    }
    uint32_t dtype = 0, dims[4] = { 0 };
    uint64_t nbytes = 0;
    if (!saan_tensor(&s_w, "duration.blocks.0.c1.weight.scale", &dtype, dims, &nbytes)) {
        ESP_LOGE(TAG, "the blob is fp32: PIE would never run. Flash the int8 blob");
        return false;
    }
    ESP_LOGI(TAG, "model ok: %" PRIu32 " tensors at %p (partition 0x%" PRIx32 ", %" PRIu32 " B)", s_w.n_tensors, ptr,
             (uint32_t)part->address, (uint32_t)part->size);
    s_model_ok = true;
    return true;
}

static void log_heap(const char *when)
{
    ESP_LOGI(TAG, "heap %s: internal %uK free / %uK largest, PSRAM %uK free", when,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
}

static bool ensure_arena(void)
{
    if (s_arena) {
        return true;
    }
    if (saan_stream_arena_peak(MAX_IDS) > (size_t)ARENA_BYTES) {
        ESP_LOGE(TAG, "arena %d B is below the core's need of %u B", ARENA_BYTES,
                 (unsigned)saan_stream_arena_peak(MAX_IDS));
        return false;
    }
    s_arena = heap_caps_aligned_alloc(16, ARENA_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_arena) {
        ESP_LOGE(TAG, "no PSRAM for the %d B arena", ARENA_BYTES);
    }
    return s_arena != NULL;
}

#if CONFIG_MUSE_TTS_SANO_KANJI
static jdict_t s_dict;
static bool s_dict_tried, s_dict_ok;

/* Maps and checks the dictionary once. A failure leaves kana working. */
static bool ensure_dict(void)
{
    if (!s_dict_tried) {
        s_dict_tried = true;
        s_dict_ok = saan_dict_open(&s_dict);
        const size_t vit = saan_kanji_vitbytes(ARENA_BYTES);
        const size_t need = 64u * ((size_t)SAAN_KANJI_KEY_MAX + 1u);
        if (s_dict_ok && vit < need) {
            ESP_LOGE(TAG, "arena leaves the Viterbi %u B of the %u B a long key needs", (unsigned)vit, (unsigned)need);
            s_dict_ok = false;
        }
    }
    return s_dict_ok;
}
#endif

static void synth_impl(const char *text, int16_t **pcm_out, size_t *frames_out)
{
    const size_t nbytes = strlen(text);
    if (nbytes == 0 || nbytes > MAX_INPUT_BYTES) {
        ESP_LOGE(TAG, "input must be 1..%d bytes (got %u)", MAX_INPUT_BYTES, (unsigned)nbytes);
        return;
    }
    if (!open_model() || !ensure_arena()) {
        return;
    }
    saan_g2p_status why = SAAN_G2P_OK;
    int32_t err_byte = -1;
    const saan_g2p_route route = saan_g2p_classify(text, nbytes, &why, &err_byte);
    int32_t n_ids = 0;
    const int64_t t_g2p = esp_timer_get_time();
    if (route == SAAN_G2P_ROUTE_KANA) {
        saan_g2p_info gi;
        if (saan_g2p(text, nbytes, s_ids, IDS_CAP, &n_ids, &gi) != SAAN_G2P_OK) {
            ESP_LOGE(TAG, "g2p failed");
            return;
        }
    } else if (route == SAAN_G2P_ROUTE_DICT) {
#if CONFIG_MUSE_TTS_SANO_KANJI
        if (!ensure_dict()) {
            ESP_LOGE(TAG, "the dictionary isn't usable; kana only (see the saan_dict log)");
            return;
        }
        int n_tok = 0;
        saan_kanji_status ks =
            saan_kanji_to_ids(&s_dict, text, nbytes, s_arena, ARENA_BYTES, s_ids, IDS_CAP, &n_ids, &n_tok);
        if (ks != SAAN_KANJI_OK) {
            ESP_LOGE(TAG, "kanji g2p: %s", saan_kanji_strerror(ks));
            return;
        }
        ESP_LOGI(TAG, "kanji g2p: %u B -> %d morphemes, %d ids", (unsigned)nbytes, n_tok, (int)n_ids);
#else
        ESP_LOGE(TAG, "kanji needs CONFIG_MUSE_TTS_SANO_KANJI; use hiragana (byte %d)", (int)err_byte);
        return;
#endif
    } else {
        ESP_LOGE(TAG, "rejected (byte %d): accent marks mixed with text the kana table can't read", (int)err_byte);
        return;
    }
    if (n_ids > MAX_IDS) {
        ESP_LOGE(TAG, "too long (%d ids, limit %d): split the text", (int)n_ids, MAX_IDS);
        return;
    }
    ESP_LOGI(TAG, "%s route: g2p %.1f ms", route == SAAN_G2P_ROUTE_KANA ? "kana" : "dictionary",
             (esp_timer_get_time() - t_g2p) / 1000.0);
    log_heap("before");

    saan_arena a;
    saan_arena_init(&a, s_arena, ARENA_BYTES);
    saan_stream st;
    const int64_t t_start = esp_timer_get_time();
    saan_status s = saan_stream_init(&st, &s_w, &a, s_ids, n_ids, SAAN_S_V);
    const int64_t t_init = esp_timer_get_time() - t_start;
    if (s != SAAN_OK || a.used != saan_stream_arena_used(n_ids)) {
        ESP_LOGE(TAG, "stream_init: %s (arena used %u, expected %u)", saan_strerror(s), (unsigned)a.used,
                 (unsigned)saan_stream_arena_used(n_ids));
        return;
    }
    const double audio_s = (double)st.n_frames * SAAN_HOP / SAAN_SR;
    const size_t cap = (size_t)((double)st.n_frames * SAAN_HOP * OUT_RATE / SAAN_SR) + 64;
    int16_t *out = heap_caps_malloc(cap * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) {
        ESP_LOGE(TAG, "no PSRAM for %u samples of output", (unsigned)cap);
        return;
    }
    ESP_LOGI(TAG, "%d ids, %d frames, %.2f s of audio; init %.1f ms", (int)n_ids, (int)st.n_frames, audio_s,
             t_init / 1000.0);

    resampler_t rs;
    rs_init(&rs);
    size_t n_out = 0;
    uint64_t fnv = FNV_OFFSET;
    int clipped = 0;
    int pulls = 0, full = 0, over = 0;
    int64_t sum_us = 0, first_us = 0, max_us = 0, full_sum_us = 0;
    bool ok = true;
    for (;;) {
        const float *chunk = NULL;
        int32_t n = 0;
        const int64_t t0 = esp_timer_get_time();
        s = saan_stream_pull_ptr(&st, &chunk, &n);
        const int64_t dt = esp_timer_get_time() - t0;
        if (s != SAAN_OK) {
            ESP_LOGE(TAG, "pull: %s", saan_strerror(s));
            ok = false;
            break;
        }
        if (n <= 0) {
            break;
        }
        const int64_t budget = (int64_t)n * SAAN_HOP * 1000000 / SAAN_SR;
        if (pulls == 0) {
            first_us = dt;
        } else if (n == SAAN_CHUNK) {
            full++;
            full_sum_us += dt;
        }
        over += dt > budget;
        sum_us += dt;
        max_us = dt > max_us ? dt : max_us;
        pulls++;
        for (int32_t i = 0; i < n * SAAN_HOP; i++) {
            long v = lrintf(chunk[i] * 32767.0f);
            if (v > 32767 || v < -32768) {
                v = v > 0 ? 32767 : -32768;
                clipped++;
            }
            const uint16_t u = (uint16_t)(int16_t)v;
            fnv = (fnv ^ (uint8_t)(u & 0xff)) * FNV_PRIME;
            fnv = (fnv ^ (uint8_t)(u >> 8)) * FNV_PRIME;
            if (n_out + 2 < cap) {
                n_out += rs_push(&rs, (int16_t)v, out + n_out);
            }
        }
        /* Muse doesn't disable the task watchdog: let the idle task run. */
        vTaskDelay(1);
    }
    const int64_t wall_us = esp_timer_get_time() - t_start;
    log_heap("after");
    const double xrt = audio_s > 0 ? (double)(sum_us + t_init) / 1e6 / audio_s : 0;
    const double xrt_full = full ? (double)full_sum_us / full / (SAAN_CHUNK * SAAN_HOP * 1e6 / SAAN_SR) : 0;
    ESP_LOGI(TAG, "xRT %.3f overall (steady, full chunks %.3f) / first audio after %.0f ms / %d of %d pulls over budget "
                  "/ max pull %.1f ms / wall %.2f s for %.2f s of audio / clipped %d",
             xrt, xrt_full, (t_init + first_us) / 1000.0, over, pulls, max_us / 1000.0, wall_us / 1e6, audio_s,
             clipped);
    ESP_LOGI(TAG, "PCM @22.05 kHz: FNV-1a 0x%016llx%s", (unsigned long long)fnv,
             !strcmp(text, REFERENCE_TEXT)
                 ? (fnv == REFERENCE_FNV ? " == sanoTTS-jp's reference (build is correct)"
                                         : " != 0x390bf4b2aef8f2ec, sanoTTS-jp's reference")
                 : "");
    ESP_LOGI(TAG, "task stack high-water: %u B free of %d",
             (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)), TASK_STACK);
    if (ok && n_out) {
        *pcm_out = out;
        *frames_out = n_out;
    } else {
        heap_caps_free(out);
    }
}

#endif /* CONFIG_MUSE_TTS_SANO */

/* Drops what the synthesizer can't say: markup, links, symbols and emoji. */
static void clean(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 5 < cap;) {
        const unsigned char c = (unsigned char)in[i];
        if (!strncmp(in + i, "http://", 7) || !strncmp(in + i, "https://", 8)) {
            while (in[i] && in[i] != ' ' && in[i] != '\n') {
                i++;
            }
            continue;
        }
        if (c >= 0xF0) {   /* 4-byte sequences: emoji and the like */
            i += c >= 0xF8 ? 1 : 4;
            continue;
        }
        if (c == 0xEF && (unsigned char)in[i + 1] == 0xB8) {   /* variation selectors */
            i += 3;
            continue;
        }
        if (c == 0xE2 && ((unsigned char)in[i + 1] >= 0x98 && (unsigned char)in[i + 1] <= 0x9E)) {   /* U+2600..U+27BF */
            i += 3;
            continue;
        }
        if (c < 0x80) {
            if (strchr("*#`_~|<>{}[]^$\\\"", c) || c == '\r') {
                i++;
                continue;
            }
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
                /* The same for Latin letters: ASCII ones are silent, full-width ones are
                 * spelled out letter by letter (a word like "Wi-Fi" is read as W-i-F-i). */
                out[o++] = '\xEF';
                if (c <= 'Z') {
                    out[o++] = '\xBC';
                    out[o++] = (char)(0xA1 + (c - 'A'));    /* U+FF21.. */
                } else {
                    out[o++] = '\xBD';
                    out[o++] = (char)(0x81 + (c - 'a'));    /* U+FF41.. */
                }
                i++;
                continue;
            }
            if (c >= '0' && c <= '9') {
                /* The pruned dictionary has no readings for ASCII digits (they come out
                 * silent); full-width digits go through Open JTalk's digit rules and
                 * are read as numbers, the same as written in kanji. */
                out[o++] = '\xEF';
                out[o++] = '\xBC';
                out[o++] = (char)(0x90 + (c - '0'));
                i++;
                continue;
            }
            if (c == '\n') {
                out[o++] = '\xE3';   /* a sentence end, which the splitter and Open JTalk read as a pause */
                out[o++] = '\x80';
                out[o++] = '\x82';
                i++;
                continue;
            }
        }
        out[o++] = (char)c;
        i++;
    }
    out[o] = '\0';
}

/*
 * Jobs and results. Sentences are numbered as they are submitted; several can be
 * in flight at once (Gemini takes seconds for each, whatever the length), and
 * muse_tts_poll hands them back in their order. sanoTTS runs on one task, which
 * is also where a sentence goes when Gemini can't speak it.
 */
typedef struct {
    char *text;
    uint32_t gen;
    uint32_t seq;
    bool console;   /* >tts= and >say=: the sink plays it instead of the results */
    bool raw;       /* kana with accent marks for sanoTTS as typed: not cleaned, not sent to Gemini */
} job_t;

#define SLOTS 8

typedef struct {
    int16_t *pcm;
    size_t frames;
    uint32_t gen;
    uint32_t seq;
    bool used;
} slot_t;

static QueueHandle_t s_jobs;   /* ordinary sentences: Gemini's workers, or the sanoTTS task without Gemini */
static QueueHandle_t s_sano;   /* the sanoTTS task's: typed kana, and what Gemini couldn't speak */
static SemaphoreHandle_t s_lock;
static slot_t s_slots[SLOTS];
static uint32_t s_seq_in, s_seq_out;   /* under s_lock */
static volatile uint32_t s_gen;

/* A finished job: to the sink, or into its place in the results. Takes the buffer. */
static void finish(const job_t *job, int16_t *pcm, size_t frames)
{
    if (job->console) {
        if (pcm && s_sink) {
            s_sink(pcm, frames);   /* takes ownership */
        } else {
            heap_caps_free(pcm);
        }
        s_busy = false;
        return;
    }
    for (;;) {
        bool stored = false;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (job->gen != s_gen) {
            xSemaphoreGive(s_lock);
            break;   /* cancelled meanwhile */
        }
        for (int i = 0; i < SLOTS && !stored; i++) {
            if (!s_slots[i].used) {
                s_slots[i] = (slot_t){ pcm, frames, job->gen, job->seq, true };
                stored = true;
            }
        }
        xSemaphoreGive(s_lock);
        if (stored) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(20));   /* no room: the player is behind */
    }
    heap_caps_free(pcm);
}

#if CONFIG_MUSE_TTS_SANO
static void sano_task(void *arg)
{
    (void)arg;
    for (;;) {
        job_t job;
        if (xQueueReceive(s_sano, &job, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        int16_t *pcm = NULL;
        size_t frames = 0;
        if (job.gen == s_gen) {
            synth_impl(job.text, &pcm, &frames);
        }
        free(job.text);
        finish(&job, pcm, frames);
    }
}
#endif

#if CONFIG_MUSE_TTS_GEMINI
/* One of several: each has a connection of its own, kept between sentences. */
static void gemini_worker(void *arg)
{
    (void)arg;
    muse_tts_gemini_t *g = muse_tts_gemini_new();
    for (;;) {
        job_t job;
        if (xQueueReceive(s_jobs, &job, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (job.gen != s_gen) {
            free(job.text);
            continue;
        }
        int16_t *pcm = NULL;
        size_t frames = 0;
        if (g && muse_tts_gemini(g, job.text, &pcm, &frames)) {
            free(job.text);
            finish(&job, pcm, frames);
            continue;
        }
#if CONFIG_MUSE_TTS_SANO
        ESP_LOGW(TAG, "Gemini didn't speak sentence %u; sanoTTS does", (unsigned)job.seq);
        if (xQueueSend(s_sano, &job, pdMS_TO_TICKS(2000)) != pdTRUE) {
            free(job.text);
            finish(&job, NULL, 0);
        }
#else
        ESP_LOGW(TAG, "Gemini didn't speak sentence %u", (unsigned)job.seq);
        free(job.text);
        finish(&job, NULL, 0);
#endif
    }
}
#endif

static bool start(void)
{
    if (s_jobs) {
        return true;
    }
    s_lock = xSemaphoreCreateMutex();
#if CONFIG_MUSE_TTS_SANO
    s_sano = xQueueCreate(4, sizeof(job_t));
#endif
#if CONFIG_MUSE_TTS_GEMINI
    s_jobs = xQueueCreate(6, sizeof(job_t));
#else
    s_jobs = s_sano;   /* sanoTTS speaks everything */
#endif
    bool ok = s_lock && s_jobs;
#if CONFIG_MUSE_TTS_SANO
    ok = ok && s_sano &&
         xTaskCreatePinnedToCore(sano_task, "muse_tts", TASK_STACK, NULL, TASK_PRIO, NULL, TASK_CORE) == pdPASS;
#endif
#if CONFIG_MUSE_TTS_GEMINI
    for (int i = 0; ok && i < CONFIG_MUSE_TTS_GEMINI_PARALLEL; i++) {
        /* TLS wants a deep stack and internal RAM is scarce next to Muse: 24 KB in PSRAM each. */
        ok = xTaskCreatePinnedToCoreWithCaps(gemini_worker, "tts_gemini", 24 * 1024, NULL, 5, NULL, tskNO_AFFINITY,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
    }
#endif
    if (!ok) {
        ESP_LOGE(TAG, "can't start the TTS tasks");
        s_jobs = NULL;
        s_sano = NULL;
        return false;
    }
    return true;
}

void muse_tts_set_sink(muse_tts_sink_t sink)
{
    s_sink = sink;
}

static bool enqueue(const char *text, bool console, bool raw)
{
    if (!start()) {
        return false;
    }
    char *copy = malloc(MAX_INPUT_BYTES + 8);
    if (!copy) {
        return false;
    }
    if (raw) {
        /* The bench command takes the accent marks ([ ] # etc.) as typed. */
        strlcpy(copy, text, MAX_INPUT_BYTES + 8);
    } else {
        clean(text, copy, MAX_INPUT_BYTES + 8);
    }
    if (!copy[0]) {
        free(copy);
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    job_t job = { copy, s_gen, s_seq_in, console, raw };
    /* Typed kana is sanoTTS's alone; everything else goes to the first free worker. */
    QueueHandle_t q = raw ? s_sano : s_jobs;   /* no sanoTTS: typed kana has nowhere to go */
    const bool sent = q && xQueueSend(q, &job, 0) == pdTRUE;
    if (sent && !console) {
        s_seq_in++;
    }
    xSemaphoreGive(s_lock);
    if (!sent) {
        free(copy);
    }
    return sent;
}

static bool request(const char *text, bool raw)
{
    if (s_busy) {
        ESP_LOGW(TAG, "busy");
        return false;
    }
    s_busy = true;
    if (!enqueue(text, true, raw)) {
        s_busy = false;
        return false;
    }
    return true;
}

bool muse_tts_request(const char *text)
{
    return request(text, true);
}

bool muse_tts_say(const char *text)
{
    return request(text, false);
}

bool muse_tts_submit(const char *text)
{
    return enqueue(text, false, false);
}

bool muse_tts_poll(int16_t **pcm, size_t *frames)
{
    if (!s_lock) {
        return false;
    }
    bool found = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < SLOTS; i++) {
        if (s_slots[i].used && s_slots[i].seq == s_seq_out && s_slots[i].gen == s_gen) {
            *pcm = s_slots[i].pcm;
            *frames = s_slots[i].frames;
            s_slots[i].used = false;
            s_seq_out++;
            found = true;
            break;
        }
    }
    xSemaphoreGive(s_lock);
    return found;
}

static void drain(QueueHandle_t q)
{
    job_t job;
    while (q && xQueueReceive(q, &job, 0) == pdTRUE) {
        free(job.text);
        if (job.console) {
            s_busy = false;
        }
    }
}

void muse_tts_cancel(void)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_gen++;   /* what is in flight is dropped when it finishes */
    s_seq_in = s_seq_out = 0;
    for (int i = 0; i < SLOTS; i++) {
        if (s_slots[i].used) {
            heap_caps_free(s_slots[i].pcm);
            s_slots[i].used = false;
        }
    }
    xSemaphoreGive(s_lock);
    drain(s_jobs);
    if (s_sano != s_jobs) {
        drain(s_sano);
    }
}
