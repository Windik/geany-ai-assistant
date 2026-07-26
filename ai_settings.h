/* 
 * ai_settings.h — Model configuration and settings management
 *
 * Copyright (C) 2024 Windik
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef AI_SETTINGS_H
#define AI_SETTINGS_H

#include <geanyplugin.h>

/**
 * ModelInfo:
 * @name: display name (e.g. "deepseek-coder:33b")
 * @url: API endpoint URL (e.g. "http://192.168.1.51:11434/api/chat")
 *
 * Each model can have its own URL (e.g. when Ollama runs on multiple ports).
 */
typedef struct {
    gchar *name;
    gchar *url;
} ModelInfo;

// Global settings structure
typedef struct {
    GList *models; // GList of ModelInfo*
} AISettings;

extern AISettings *ai_settings;

// Settings API
void ai_settings_init(GeanyPlugin *plugin);
void ai_settings_cleanup(void);
void ai_settings_show_dialog(GtkWidget *parent);

/**
 * ai_settings_add_model:
 * @name: model name
 * @url: endpoint URL
 *
 * Append a model to the list.
 */
void ai_settings_add_model(const gchar *name, const gchar *url);

/**
 * ai_settings_remove_model:
 * @name: model name to remove
 *
 * Remove a model by name. Removes the first match if duplicates exist.
 */
void ai_settings_remove_model(const gchar *name);

GList* ai_settings_get_models(void);

/**
 * ai_settings_find_model:
 * @name: model name
 *
 * Find a model by name. Returns ModelInfo or NULL.
 */
ModelInfo* ai_settings_find_model(const gchar *name);

// Get the plugin config directory (~/.config/geany/plugins/ai_chat/)
const gchar* ai_settings_get_config_dir(void);

// Last selected model
void ai_settings_set_last_model(const gchar *name);
const gchar* ai_settings_get_last_model(void);

// Settings change notification callback
typedef void (*SettingsChangedCallback)(gpointer user_data);
void ai_settings_set_changed_callback(SettingsChangedCallback callback, gpointer user_data);

// Utility: free a ModelInfo struct
void ai_settings_model_free(gpointer data);

#endif // AI_SETTINGS_H