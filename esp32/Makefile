# Convenience wrapper around tools/muse/board.sh.
#
#   make build            build BOARD (default: cores3)
#   make flash            flash BOARD
#   make all              build, then flash
#   make monitor          boot log of BOARD, via tools/muse/monitor.py
#   make ports            list attached boards
#   make BOARD=plus2 all  any board name board.sh knows
#
# Override ESP-IDF or its Python env if they live elsewhere:
#   make IDF_EXPORT=/path/to/export.sh IDF_PYENV=/path/to/python_env/bin
#
# Secrets live in esp32/.env (gitignored), one KEY=value per line:
#   MUSE_TTS_GEMINI_API_KEY=...   Gemini TTS key, compiled into the firmware
-include .env
export MUSE_TTS_GEMINI_API_KEY

BOARD     ?= cores3
IDF_EXPORT ?= $(HOME)/esp/esp-idf-v6/export.sh
IDF_PYENV  ?= $(HOME)/.espressif/python_env/idf6.0_py3.12_env/bin

# export.sh picks the first python3 on PATH; put the IDF venv's ahead of it.
RUN = PATH="$(IDF_PYENV):$$PATH" IDF_EXPORT="$(IDF_EXPORT)"

.PHONY: build flash all monitor ports

build:
	$(RUN) tools/muse/board.sh build $(BOARD)

flash:
	$(RUN) tools/muse/board.sh flash $(BOARD)

all: build flash

monitor:
	$(RUN) python tools/muse/monitor.py $$(python tools/muse/ports.py $(BOARD))

ports:
	$(RUN) python tools/muse/ports.py --list
