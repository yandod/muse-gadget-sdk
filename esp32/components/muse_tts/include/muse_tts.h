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

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * On-device Japanese speech (sanoTTS-jp), kana only. Synthesis runs on a task
 * of its own, into a PSRAM buffer, and hands the result to the sink as 16 kHz
 * mono PCM. Only built with CONFIG_MUSE_TTS_SANO.
 */

/* Takes ownership of `pcm` (heap_caps_free); called on the TTS task. */
typedef void (*muse_tts_sink_t)(int16_t *pcm, size_t frames);

void muse_tts_set_sink(muse_tts_sink_t sink);

/* Speaks `text` (kana with sanoTTS's accent marks) through the sink. Copied;
 * returns at once. False if the TTS task isn't running or is busy. */
bool muse_tts_request(const char *text);

/* As a reply sentence is spoken (cleaned, Gemini first when built in), but through
 * the sink: the bench command ">say=". */
bool muse_tts_say(const char *text);

/*
 * Reply speech: a queue of sentences in, a queue of 16 kHz mono buffers out,
 * in order. `text` is ordinary Japanese (cleaned of markup and symbols the
 * synthesizer can't read first), up to 256 bytes. Submit returns false when
 * the input queue is full.
 */
bool muse_tts_submit(const char *text);

/* Next finished sentence, without waiting. True when one was ready: *pcm is a
 * heap_caps_malloc buffer for the caller to free (NULL if the sentence
 * couldn't be spoken). */
bool muse_tts_poll(int16_t **pcm, size_t *frames);

/* Drops queued and finished sentences, and one in progress when it ends. */
void muse_tts_cancel(void);

#ifdef __cplusplus
}
#endif
