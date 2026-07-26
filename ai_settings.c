/*
 * ai_settings.c — Model configuration persistence and settings dialog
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

#include "ai_settings.h"
#include <gtk/gtk.h>

AISettings *ai_settings = NULL;
static GeanyPlugin *settings_plugin = NULL;
static SettingsChangedCallback settings_changed_callback = NULL;
static gpointer settings_changed_user_data = NULL;
static gchar *config_dir = NULL;
static gchar *last_model = NULL;

/* ------- helpers ------- */

void ai_settings_model_free(gpointer data) {
    ModelInfo *info = (ModelInfo*)data;
    if (info) {
        g_free(info->name);
        g_free(info->url);
        g_free(info);
    }
}

void ai_settings_add_model(const gchar *name, const gchar *url) {
    if (!ai_settings) return;
    ModelInfo *info = g_new0(ModelInfo, 1);
    info->name = g_strdup(name);
    info->url = g_strdup(url);
    ai_settings->models = g_list_append(ai_settings->models, info);
}

void ai_settings_remove_model(const gchar *name) {
    if (!ai_settings || !name) return;
    for (GList *iter = ai_settings->models; iter; iter = iter->next) {
        ModelInfo *info = (ModelInfo*)iter->data;
        if (g_strcmp0(info->name, name) == 0) {
            ai_settings_model_free(info);
            ai_settings->models = g_list_delete_link(ai_settings->models, iter);
            return;
        }
    }
}

ModelInfo* ai_settings_find_model(const gchar *name) {
    if (!ai_settings || !name) return NULL;
    for (GList *iter = ai_settings->models; iter; iter = iter->next) {
        ModelInfo *info = (ModelInfo*)iter->data;
        if (g_strcmp0(info->name, name) == 0)
            return info;
    }
    return NULL;
}

GList* ai_settings_get_models(void) {
    return ai_settings ? ai_settings->models : NULL;
}

void ai_settings_set_changed_callback(SettingsChangedCallback callback, gpointer user_data) {
    settings_changed_callback = callback;
    settings_changed_user_data = user_data;
}

/* ------- init / cleanup ------- */

void ai_settings_init(GeanyPlugin *plugin) {
    settings_plugin = plugin;
    ai_settings = g_new0(AISettings, 1);
    ai_settings->models = NULL;

    // Load from config file
    GKeyFile *config = g_key_file_new();
    gchar *config_file = g_build_filename(plugin->geany_data->app->configdir,
                                          "plugins", "ai_chat", "ai_chat.conf", NULL);

    if (g_key_file_load_from_file(config, config_file, G_KEY_FILE_NONE, NULL)) {
        gsize count = 0;
        gchar **names  = g_key_file_get_string_list(config, "models", "names",  &count, NULL);
        gchar **urls   = g_key_file_get_string_list(config, "models", "urls",   NULL,   NULL);

        if (names && urls) {
            for (gsize i = 0; i < count && names[i] && urls[i]; i++) {
                ai_settings_add_model(names[i], urls[i]);
            }
        }

        g_strfreev(names);
        g_strfreev(urls);

        // Load last model
        g_free(last_model);
        last_model = g_key_file_get_string(config, "settings", "last_model", NULL);
    }

    // Default models if config is empty
    if (!ai_settings->models) {
        ai_settings_add_model("deepseek-coder:33b",
            "http://192.168.1.51:11434/api/chat");
        ai_settings_add_model("mentor-deepseek-33b:latest",
            "http://192.168.1.51:11434/api/chat");
        ai_settings_add_model("mentor-llama3-70b:latest",
            "http://192.168.1.51:11434/api/chat");
        ai_settings_add_model("deepseek-coder:6.7b",
            "http://192.168.1.51:11435/api/chat");
    }

    g_key_file_free(config);
    g_free(config_file);
}

const gchar* ai_settings_get_config_dir(void) {
    if (!config_dir && settings_plugin) {
        config_dir = g_build_filename(
            settings_plugin->geany_data->app->configdir,
            "plugins", "ai_chat", NULL);
    }
    return config_dir;
}

void ai_settings_set_last_model(const gchar *name) {
    g_free(last_model);
    last_model = g_strdup(name);
    // Save immediately to avoid data loss on crash
    if (settings_plugin) {
        GKeyFile *config = g_key_file_new();
        gchar *config_file = g_build_filename(
            settings_plugin->geany_data->app->configdir,
            "plugins", "ai_chat", "ai_chat.conf", NULL);
        g_key_file_set_string(config, "settings", "last_model", last_model ? last_model : "");
        gchar *data = g_key_file_to_data(config, NULL, NULL);
        g_file_set_contents(config_file, data, -1, NULL);
        g_free(data);
        g_free(config_file);
        g_key_file_free(config);
    }
}

const gchar* ai_settings_get_last_model(void) {
    return last_model;
}

void ai_settings_cleanup(void) {
    if (ai_settings) {
        g_list_free_full(ai_settings->models, ai_settings_model_free);
        g_free(ai_settings);
        ai_settings = NULL;
    }
    g_free(last_model);
    last_model = NULL;
    g_free(config_dir);
    config_dir = NULL;
}

/* ------- save ------- */

static void save_settings(void) {
    if (!ai_settings || !settings_plugin) return;

    GKeyFile *config = g_key_file_new();
    gchar *config_file = g_build_filename(
        settings_plugin->geany_data->app->configdir,
        "plugins", "ai_chat", "ai_chat.conf", NULL);

    guint count = g_list_length(ai_settings->models);
    gchar **names = g_new0(gchar*, count + 1);
    gchar **urls  = g_new0(gchar*, count + 1);

    GList *iter = ai_settings->models;
    for (guint i = 0; i < count && iter; i++, iter = iter->next) {
        ModelInfo *info = (ModelInfo*)iter->data;
        names[i] = g_strdup(info->name);
        urls[i]  = g_strdup(info->url);
    }
    names[count] = NULL;
    urls[count]  = NULL;

    g_key_file_set_string_list(config, "models", "names",
                               (const gchar * const *)names, count);
    g_key_file_set_string_list(config, "models", "urls",
                               (const gchar * const *)urls, count);
    g_strfreev(names);
    g_strfreev(urls);

    gchar *config_dir_path = g_path_get_dirname(config_file);
    g_mkdir_with_parents(config_dir_path, 0755);
    g_free(config_dir_path);

    gchar *data = g_key_file_to_data(config, NULL, NULL);
    g_file_set_contents(config_file, data, -1, NULL);

    g_free(data);
    g_free(config_file);
    g_key_file_free(config);
}

/* ------- settings dialog ------- */

enum {
    COL_NAME = 0,
    COL_URL,
    COL_COUNT
};

typedef struct {
    GtkListStore *store;
    GtkEntry     *name_entry;
    GtkEntry     *url_entry;
} DialogData;

static void on_add_clicked(GtkWidget *btn, gpointer user_data) {
    (void)btn;
    DialogData *data = (DialogData*)user_data;
    const gchar *name = gtk_entry_get_text(data->name_entry);
    const gchar *url  = gtk_entry_get_text(data->url_entry);

    if (!name || !*name || !url || !*url) return;

    GtkTreeIter iter;
    gtk_list_store_append(data->store, &iter);
    gtk_list_store_set(data->store, &iter,
                       COL_NAME, name,
                       COL_URL,  url, -1);

    gtk_entry_set_text(data->name_entry, "");
    gtk_entry_set_text(data->url_entry,  "");
}

static void on_remove_clicked(GtkWidget *btn, gpointer user_data) {
    (void)btn;
    GtkTreeView *tree = GTK_TREE_VIEW(user_data);
    GtkTreeSelection *sel = gtk_tree_view_get_selection(tree);
    GtkTreeModel *model;
    GtkTreeIter iter;

    if (gtk_tree_selection_get_selected(sel, &model, &iter))
        gtk_list_store_remove(GTK_LIST_STORE(model), &iter);
}

static void on_dialog_response(GtkDialog *dialog, gint response, gpointer user_data) {
    if (response == GTK_RESPONSE_OK) {
        DialogData *data = (DialogData*)user_data;

        // Clear old model list
        g_list_free_full(ai_settings->models, ai_settings_model_free);
        ai_settings->models = NULL;

        GtkTreeIter iter;
        gboolean valid = gtk_tree_model_get_iter_first(
            GTK_TREE_MODEL(data->store), &iter);

        while (valid) {
            gchar *name, *url;
            gtk_tree_model_get(GTK_TREE_MODEL(data->store), &iter,
                               COL_NAME, &name,
                               COL_URL,  &url, -1);
            if (name && url)
                ai_settings_add_model(name, url);
            g_free(name);
            g_free(url);
            valid = gtk_tree_model_iter_next(GTK_TREE_MODEL(data->store), &iter);
        }

        save_settings();

        if (settings_changed_callback)
            settings_changed_callback(settings_changed_user_data);
    }

    g_free((DialogData*)user_data);
    gtk_widget_destroy(GTK_WIDGET(dialog));
}

void ai_settings_show_dialog(GtkWidget *parent) {
    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        "AI Chat Settings",
        GTK_WINDOW(parent),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Save", GTK_RESPONSE_OK,
        NULL);

    gtk_window_set_default_size(GTK_WINDOW(dialog), 700, 500);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 10);

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_container_add(GTK_CONTAINER(content), grid);

    /* ---- New model input fields ---- */
    GtkWidget *lbl_name = gtk_label_new("Model name:");
    gtk_widget_set_halign(lbl_name, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), lbl_name, 0, 0, 1, 1);

    GtkWidget *entry_name = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry_name),
        "e.g. deepseek-coder:33b");
    gtk_grid_attach(GTK_GRID(grid), entry_name, 1, 0, 1, 1);

    GtkWidget *lbl_url = gtk_label_new("URL:");
    gtk_widget_set_halign(lbl_url, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), lbl_url, 0, 1, 1, 1);

    GtkWidget *entry_url = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry_url),
        "http://192.168.1.51:11434/api/chat");
    gtk_grid_attach(GTK_GRID(grid), entry_url, 1, 1, 1, 1);

    GtkWidget *add_btn = gtk_button_new_with_label("Add");
    gtk_grid_attach(GTK_GRID(grid), add_btn, 2, 0, 1, 2);

    /* ---- Model list ---- */
    GtkListStore *store = gtk_list_store_new(COL_COUNT, G_TYPE_STRING, G_TYPE_STRING);

    // Populate from current settings
    for (GList *iter = ai_settings->models; iter; iter = iter->next) {
        ModelInfo *info = (ModelInfo*)iter->data;
        GtkTreeIter ti;
        gtk_list_store_append(store, &ti);
        gtk_list_store_set(store, &ti,
                           COL_NAME, info->name,
                           COL_URL,  info->url, -1);
    }

    GtkWidget *tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
    gtk_widget_set_vexpand(tree, TRUE);
    g_object_unref(store);

    // Column "Model"
    GtkCellRenderer *r_text = gtk_cell_renderer_text_new();
    GtkTreeViewColumn *col = gtk_tree_view_column_new_with_attributes(
        "Model", r_text, "text", COL_NAME, NULL);
    gtk_tree_view_column_set_resizable(col, TRUE);
    gtk_tree_view_column_set_min_width(col, 200);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), col);

    // Column "URL"
    col = gtk_tree_view_column_new_with_attributes(
        "URL", r_text, "text", COL_URL, NULL);
    gtk_tree_view_column_set_resizable(col, TRUE);
    gtk_tree_view_column_set_expand(col, TRUE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), col);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(
        GTK_SCROLLED_WINDOW(scroll), 200);
    gtk_container_add(GTK_CONTAINER(scroll), tree);
    gtk_grid_attach(GTK_GRID(grid), scroll, 0, 2, 2, 1);

    // Remove button
    GtkWidget *rm_btn = gtk_button_new_with_label("Remove selected");
    gtk_grid_attach(GTK_GRID(grid), rm_btn, 2, 2, 1, 1);
    gtk_widget_set_valign(rm_btn, GTK_ALIGN_START);

    // Assemble dialog data
    DialogData *dd = g_new0(DialogData, 1);
    dd->store      = store;
    dd->name_entry = GTK_ENTRY(entry_name);
    dd->url_entry  = GTK_ENTRY(entry_url);

    g_signal_connect(add_btn, "clicked", G_CALLBACK(on_add_clicked), dd);
    g_signal_connect(rm_btn,  "clicked", G_CALLBACK(on_remove_clicked), tree);
    g_signal_connect(dialog,  "response", G_CALLBACK(on_dialog_response), dd);

    gtk_widget_show_all(dialog);
}