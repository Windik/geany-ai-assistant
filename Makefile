# Makefile для сборки плагина Geany AI Chat Assistant
#
# Зависимости: geany, gtk+-3.0, libcurl, json-glib-1.0
# Установка (Debian/Ubuntu):
#   sudo apt install geany libgeany-dev libgtk-3-dev libcurl4-openssl-dev libjson-glib-dev
#
# Сборка:
#   make
#
# Установка:
#   make install
#
# Очистка:
#   make clean

CC      ?= gcc
CFLAGS  ?= -O2 -Wall -Wextra -fPIC

# Получаем флаги через pkg-config
PC_DEPS    := geany gtk+-3.0 libcurl json-glib-1.0
PC_CFLAGS  := $(shell pkg-config --cflags $(PC_DEPS))
PC_LIBS    := $(shell pkg-config --libs   $(PC_DEPS))

CFLAGS  += $(PC_CFLAGS)

# Исходники
SRCS     = ai_chat.c ai_settings.c
OBJS     = $(SRCS:.c=.o)
TARGET   = ai_chat.so

# Директория для плагинов Geany
PLUGIN_DIR = $(HOME)/.config/geany/plugins

.PHONY: all clean install

all: $(OBJS)
	$(CC) -shared -o $(TARGET) $(OBJS) $(PC_LIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

install: $(TARGET)
	mkdir -p $(PLUGIN_DIR)
	install -m 644 $(TARGET) $(PLUGIN_DIR)/
	@echo "Плагин установлен в $(PLUGIN_DIR)/$(TARGET)"
	@echo "Перезапустите Geany или включите плагин в меню Tools -> Plugin Manager"

clean:
	rm -f $(OBJS) $(TARGET)