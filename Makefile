# Built on the Maschine+ developer image (gcc 11, libasound headers)
CFLAGS ?= -O2 -g -Wall -Wextra -std=gnu11 -Wno-override-init
SRC = src/pushine3d.c src/surface.c src/draw.c
pushine3d: $(SRC) src/pushine3.h src/draw.h src/font.h
	$(CC) $(CFLAGS) -o $@ $(SRC) -lasound -lpthread -lm
# The fonts come from the demo script of the developer image; draw.c names these styles
DEMO ?= /usr/bin/ni-maschine-plus-demo
FONT_STYLES = LABEL WORDMARK BIG
font:
	python3 tools/gen_font.py $(DEMO) $(FONT_STYLES) > src/font.h.new && mv src/font.h.new src/font.h
clean:
	rm -f pushine3d
.PHONY: clean font
