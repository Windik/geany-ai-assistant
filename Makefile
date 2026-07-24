# Makefile for building the Geany AI Chat Assistant (WebView) plugin
# Dependencies: geany, gtk+-3.0, libcurl, json-glib-1.0, webkit2gtk-4.1

CC      ?= gcc
CFLAGS  ?= -O2 -Wall -Wextra -fPIC

PC_DEPS    := geany gtk+-3.0 libcurl json-glib-1.0 webkit2gtk-4.1
PC_CFLAGS  := $(shell pkg-config --cflags $(PC_DEPS))
PC_LIBS    := $(shell pkg-config --libs   $(PC_DEPS))

CFLAGS  += $(PC_CFLAGS)

SRCS     = ai_chat.c ai_settings.c
OBJS     = $(SRCS:.c=.o)
TARGET   = ai_chat.so

PLUGIN_DIR = $(HOME)/.config/geany/plugins

.PHONY: all clean install

all: $(OBJS)
	$(CC) -shared -o $(TARGET) $(OBJS) $(PC_LIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

install: $(TARGET)
	mkdir -p $(PLUGIN_DIR)
	install -m 644 $(TARGET) $(PLUGIN_DIR)/
	@echo "Plugin installed in $(PLUGIN_DIR)/$(TARGET)"

clean:
	rm -f $(OBJS) $(TARGET) resources.h