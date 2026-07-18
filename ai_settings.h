#ifndef AI_SETTINGS_H
#define AI_SETTINGS_H

#include <geanyplugin.h>

/**
 * ModelInfo:
 * @name: отображаемое имя модели (например "deepseek-coder:33b")
 * @url: полный URL эндпоинта API (например "http://192.168.1.51:11434/api/chat")
 *
 * Каждая модель может иметь свой URL, так как Ollama может быть
 * развёрнута на нескольких портах.
 */
typedef struct {
    gchar *name;
    gchar *url;
} ModelInfo;

// Глобальные настройки
typedef struct {
    GList *models; // GList of ModelInfo*
} AISettings;

extern AISettings *ai_settings;

// Функции для работы с настройками
void ai_settings_init(GeanyPlugin *plugin);
void ai_settings_cleanup(void);
void ai_settings_show_dialog(GtkWidget *parent);

/**
 * ai_settings_add_model:
 * @name: имя модели
 * @url: URL эндпоинта
 *
 * Добавляет модель в список.
 */
void ai_settings_add_model(const gchar *name, const gchar *url);

/**
 * ai_settings_remove_model:
 * @name: имя модели для удаления
 *
 * Удаляет модель по имени. Если есть дубликаты — удаляет первый.
 */
void ai_settings_remove_model(const gchar *name);

GList* ai_settings_get_models(void);

/**
 * ai_settings_find_model:
 * @name: имя модели
 *
 * Ищет модель по имени. Возвращает ModelInfo или NULL.
 */
ModelInfo* ai_settings_find_model(const gchar *name);

// Получить базовую директорию конфигов плагина (~/.config/geany/plugins/ai_chat/)
const gchar* ai_settings_get_config_dir(void);

// Последняя выбранная модель
void ai_settings_set_last_model(const gchar *name);
const gchar* ai_settings_get_last_model(void);

// Callback для уведомления об изменении настроек
typedef void (*SettingsChangedCallback)(gpointer user_data);
void ai_settings_set_changed_callback(SettingsChangedCallback callback, gpointer user_data);

// Утилита: освобождение ModelInfo
void ai_settings_model_free(gpointer data);

#endif // AI_SETTINGS_H