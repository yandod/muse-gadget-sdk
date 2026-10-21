# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# On-device Japanese TTS experiment (CONFIG_MUSE_TTS_SANO): the sanoTTS-jp core,
# compiled from a checkout kept outside this repository. Empty otherwise.
set(srcs)
set(priv_inc)
if(CONFIG_MUSE_TTS_SANO)
    set(sano "${CONFIG_MUSE_TTS_SANO_SRC}")
    if(NOT EXISTS "${sano}/csrc/saanotts.c")
        message(FATAL_ERROR "MUSE_TTS_SANO_SRC must be a sanoTTS-jp checkout (csrc/saanotts.c not found in '${sano}')")
    endif()
    list(APPEND srcs
        "muse_tts.c"
        "${sano}/csrc/saanotts.c"
        "${sano}/csrc/saanotts_stream.c"
        "${sano}/csrc/saanotts_int8.c"
        "${sano}/csrc/fft.c"
        "${sano}/csrc/g2p.c")
    list(APPEND priv_inc
        "${sano}/csrc"
        "${sano}/esp32/components/saanotts_core")   # saan_port_esp32.h
    if(CONFIG_MUSE_TTS_SANO_KANJI)
        # sanoTTS-jp's own saanotts_core component, plus its main/'s dictionary
        # mapper and the kanji -> ids stage. Open JTalk is vendored there
        # unmodified; its allocations go to PSRAM through -include below.
        file(GLOB oj_srcs "${sano}/csrc/openjtalk/*.c")
        list(APPEND srcs
            "${sano}/csrc/jdict.c"
            "${sano}/csrc/accent.c"
            "${sano}/csrc/njd_rules.c"
            "${sano}/csrc/label_ids.c"
            "${sano}/esp32/components/saanotts_core/oj_heap_psram.c"
            "${sano}/esp32/main/saan_kanji.c"
            "${sano}/esp32/main/saan_dict.c"
            ${oj_srcs})
        list(APPEND priv_inc "${sano}/esp32/main")
        set_source_files_properties(${oj_srcs} PROPERTIES
            COMPILE_OPTIONS "-include;${sano}/csrc/oj_heap_psram.h")
    endif()
endif()
if(CONFIG_MUSE_TTS_GEMINI)
    list(APPEND srcs "muse_tts_gemini.c")
    if(NOT CONFIG_MUSE_TTS_SANO)
        list(APPEND srcs "muse_tts.c")
    endif()
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS ${priv_inc}
    PRIV_REQUIRES esp_partition esp_timer mbedtls esp_http_client esp-tls
)

if(CONFIG_MUSE_TTS_GEMINI AND DEFINED ENV{MUSE_TTS_GEMINI_API_KEY} AND NOT "$ENV{MUSE_TTS_GEMINI_API_KEY}" STREQUAL "")
    # Keeps the key out of the build's sdkconfig; it comes from esp32/.env via the Makefile.
    set_source_files_properties(muse_tts_gemini.c PROPERTIES
        COMPILE_DEFINITIONS "MUSE_TTS_GEMINI_API_KEY=\"$ENV{MUSE_TTS_GEMINI_API_KEY}\"")
endif()

if(CONFIG_MUSE_TTS_SANO)
    # The core's W8A8 + PIE configuration, as sanoTTS-jp's own saanotts_core
    # component builds it. Both defines are needed: without SAAN_INT8_ACT the
    # PIE kernel is never reached and the speed is not the S3's.
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        SAAN_INT8_ACT=1 SAAN_PIE=1 "SAAN_PORT_HEADER=\"saan_port_esp32.h\"")
    if(CONFIG_MUSE_TTS_SANO_KANJI)
        # Same definitions as saanotts_core's SAAN_KANJI branch. The token
        # table is borrowed from the synthesis arena (LABEL_IDS_EXTERNAL_SCRATCH),
        # which saan_kanji.c hands over on every call. The dictionary is mapped
        # with esp_partition_mmap, as the model is: both fit the 8 MB mapping
        # pool (12 + 109 pages), and the two mappers don't know each other.
        target_compile_definitions(${COMPONENT_LIB} PRIVATE
            CHARSET_UTF_8 SAAN_KANJI=1 LABEL_IDS_EXTERNAL_SCRATCH=1 LABEL_IDS_MAX_TOKENS=256 SAAN_DICT_MMU=0)
        # sanoTTS-jp's optional SHA-256 check of the dictionary isn't enabled:
        # it uses mbedtls/sha256.h, which Mbed TLS 4 in IDF v6 no longer ships.
        # Check the blob when flashing it instead.
    endif()
endif()
