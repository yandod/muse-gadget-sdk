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

/* One connection to the service, kept between sentences. Not shared between tasks. */
typedef struct muse_tts_gemini muse_tts_gemini_t;

muse_tts_gemini_t *muse_tts_gemini_new(void);

/* Speaks `text` with Gemini TTS: 16 kHz mono PCM in a PSRAM buffer (heap_caps_free it).
 * False on any failure (the reason is logged). Blocks for the network, so call it from a
 * task with a deep stack (TLS): the one Muse starts for it has 24 KB in PSRAM. */
bool muse_tts_gemini(muse_tts_gemini_t *g, const char *text, int16_t **pcm_out, size_t *frames_out);
