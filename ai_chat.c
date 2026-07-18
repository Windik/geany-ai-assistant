/*
 * ai_chat.c — Geany Plugin: AI Chat Assistant
 *
 * Подключает плагин в боковую панель Geany.
 * Позволяет общаться с моделями Ollama (а также OpenAI-совместимыми) через чат.
 * Сохраняет историю беседы и запоминает последнюю выбранную модель.
 *
 * Зависимости:
 *   - libgeany (Geany Plugin API, >= 247)
 *   - GTK+ 3
 *   - libcurl (для HTTP-запросов)
 *   - json-glib-1.0 (для парсинга JSON-ответов)
 *
 * Сборка:
 *   make
 */

#include <geanyplugin.h>
#include <gtk/gtk.h>
#include <curl/curl.h>
#include <string.h>
#include <unistd.h>
#include <json-glib/json-glib.h>

#include "ai_settings.h"

GeanyPlugin     *geany_plugin;
GeanyData       *geany_data;

/* -----------------------------------------------------------
 *  Элементы интерфейса
 * ----------------------------------------------------------- */
static GtkWidget *chat_view;       /* GtkTextView — история чата */
static GtkWidget *chat_entry;      /* GtkTextView — многострочное поле ввода */
static GtkWidget *model_combo;     /* GtkComboBoxText — выбор модели */
static GtkWidget *main_vbox;       /* корневой контейнер плагина */
static GtkWidget *send_btn;        /* кнопка "Отправить" */
static GtkWidget *context_btn;     /* кнопка для вставки выделенного кода */
static GtkWidget *status_label;    /* строка статуса */

/* -----------------------------------------------------------
 *  Структуры данных
 * ----------------------------------------------------------- */

/* Одно сообщение в истории беседы */
typedef struct {
    gchar *role;    /* "user" | "assistant" | "system" */
    gchar *content;
} ChatMessage;

/* Данные, передаваемые в поток */
typedef struct {
    gchar   *model;          /* имя модели */
    GList   *messages;       /* GList of ChatMessage* — вся история */
    gboolean success;
    gchar   *response_text;  /* извлечённый текст ответа */
    gchar   *error_message;
} ThreadData;

/* -----------------------------------------------------------
 *  Forward declarations
 * ----------------------------------------------------------- */
static gboolean on_request_complete(gpointer user_data);
static void on_send_clicked(GtkWidget *widget, gpointer data);

/* -----------------------------------------------------------
 *  История беседы (макс. 20 сообщений, чтобы не переполнять контекст)
 * ----------------------------------------------------------- */
#define MAX_HISTORY 20

static GList *chat_history = NULL;   /* GList of ChatMessage* */

static void chat_message_free(gpointer data) {
    ChatMessage *msg = (ChatMessage*)data;
    if (msg) {
        g_free(msg->role);
        g_free(msg->content);
        g_free(msg);
    }
}

/* Добавляет сообщение в историю; если превышен лимит — удаляет самое старое */
static void history_push(const gchar *role, const gchar *content) {
    ChatMessage *msg = g_new0(ChatMessage, 1);
    msg->role    = g_strdup(role);
    msg->content = g_strdup(content);
    chat_history = g_list_append(chat_history, msg);

    if (g_list_length(chat_history) > MAX_HISTORY) {
        GList *first = g_list_first(chat_history);
        if (first) {
            chat_message_free(first->data);
            chat_history = g_list_delete_link(chat_history, first);
        }
    }
}

/* Создаёт копию списка сообщений для передачи в поток */
static GList* history_dup(void) {
    GList *copy = NULL;
    for (GList *iter = chat_history; iter; iter = iter->next) {
        ChatMessage *orig = (ChatMessage*)iter->data;
        ChatMessage *msg  = g_new0(ChatMessage, 1);
        msg->role    = g_strdup(orig->role);
        msg->content = g_strdup(orig->content);
        copy = g_list_append(copy, msg);
    }
    return copy;
}

/* Освобождает скопированный список сообщений */
static void history_copy_free(GList *msgs) {
    g_list_free_full(msgs, chat_message_free);
}

/* -----------------------------------------------------------
 *  Сохранение / загрузка истории из JSON-файла
 * ----------------------------------------------------------- */
static gchar* history_file_path(void) {
    const gchar *dir = ai_settings_get_config_dir();
    if (!dir) return NULL;
    return g_build_filename(dir, "history.json", NULL);
}

/* Сохраняет chat_history в JSON-файл */
static void history_save(void) {
    gchar *path = history_file_path();
    if (!path) return;

    // Создаём директорию, если её нет
    gchar *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);

    JsonBuilder *builder = json_builder_new();
    json_builder_begin_array(builder);

    for (GList *iter = chat_history; iter; iter = iter->next) {
        ChatMessage *msg = (ChatMessage*)iter->data;
        json_builder_begin_object(builder);
        json_builder_set_member_name(builder, "role");
        json_builder_add_string_value(builder, msg->role);
        json_builder_set_member_name(builder, "content");
        json_builder_add_string_value(builder, msg->content);
        json_builder_end_object(builder);
    }

    json_builder_end_array(builder);

    JsonNode *root = json_builder_get_root(builder);
    gchar *json_str = json_to_string(root, TRUE); /* pretty print */
    json_node_free(root);
    g_object_unref(builder);

    g_file_set_contents(path, json_str, -1, NULL);
    g_free(json_str);
    g_free(path);
}

/* Загружает историю из JSON-файла, возвращает GList of ChatMessage* или NULL */
static GList* history_load(void) {
    gchar *path = history_file_path();
    if (!path) return NULL;

    gchar *content = NULL;
    if (!g_file_get_contents(path, &content, NULL, NULL)) {
        g_free(path);
        return NULL;
    }
    g_free(path);

    GList *loaded = NULL;
    JsonParser *parser = json_parser_new();
    GError *error = NULL;

    if (!json_parser_load_from_data(parser, content, -1, &error)) {
        g_warning("AI Chat: failed to parse history: %s", error->message);
        g_error_free(error);
        g_object_unref(parser);
        g_free(content);
        return NULL;
    }
    g_free(content);

    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_ARRAY(root)) {
        g_object_unref(parser);
        return NULL;
    }

    JsonArray *arr = json_node_get_array(root);
    guint len = json_array_get_length(arr);
    for (guint i = 0; i < len; i++) {
        JsonNode *elem = json_array_get_element(arr, i);
        if (!elem || !JSON_NODE_HOLDS_OBJECT(elem)) continue;

        JsonObject *obj = json_node_get_object(elem);
        JsonNode *role_n = json_object_get_member(obj, "role");
        JsonNode *content_n = json_object_get_member(obj, "content");
        if (!role_n || !content_n || !JSON_NODE_HOLDS_VALUE(role_n) || !JSON_NODE_HOLDS_VALUE(content_n))
            continue;

        ChatMessage *msg = g_new0(ChatMessage, 1);
        msg->role    = g_strdup(json_node_get_string(role_n));
        msg->content = g_strdup(json_node_get_string(content_n));
        loaded = g_list_append(loaded, msg);
    }

    g_object_unref(parser);
    return loaded;
}

/* Удаляет файл истории */
static void history_delete_file(void) {
    gchar *path = history_file_path();
    if (path) {
        unlink(path);
        g_free(path);
    }
}

/* Отображает загруженную историю в окне чата */
static void history_display_in_chat(GList *history) {
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat_view));
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(buffer, &end);

    for (GList *iter = history; iter; iter = iter->next) {
        ChatMessage *msg = (ChatMessage*)iter->data;
        gchar *sender;
        if (g_strcmp0(msg->role, "user") == 0)
            sender = "Вы";
        else if (g_strcmp0(msg->role, "assistant") == 0)
            sender = "AI";
        else
            sender = msg->role;

        gchar *formatted = g_strdup_printf("%s: %s\n\n", sender, msg->content);
        gtk_text_buffer_insert(buffer, &end, formatted, -1);
        g_free(formatted);
    }

    GtkTextMark *mark = gtk_text_buffer_get_insert(buffer);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(chat_view), mark, 0.0, FALSE, 0.0, 0.0);
}

/* -----------------------------------------------------------
 *  UI: добавление текста в окно чата
 * ----------------------------------------------------------- */
static void append_to_chat(const char *sender, const char *text) {
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat_view));
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(buffer, &end);

    gchar *formatted = g_strdup_printf("%s: %s\n\n", sender, text);
    gtk_text_buffer_insert(buffer, &end, formatted, -1);
    g_free(formatted);

    GtkTextMark *mark = gtk_text_buffer_get_insert(buffer);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(chat_view), mark, 0.0, FALSE, 0.0, 0.0);
}

/* -----------------------------------------------------------
 *  Получение текста из многострочного поля ввода
 * ----------------------------------------------------------- */
static gchar* get_entry_text(void) {
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat_entry));
    GtkTextIter start, end;
    gtk_text_buffer_get_start_iter(buffer, &start);
    gtk_text_buffer_get_end_iter(buffer, &end);
    return gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
}

/* Очистка поля ввода */
static void clear_entry(void) {
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat_entry));
    gtk_text_buffer_set_text(buffer, "", -1);
}

/* -----------------------------------------------------------
 *  JSON: парсинг ответа от сервера
 *
 *  Поддерживается два формата:
 *
 *  1. Ollama /api/chat:
 *     { "model": "...", "message": { "role": "assistant", "content": "..." }, "done": true }
 *
 *  2. OpenAI-совместимый /v1/chat/completions:
 *     { "choices": [ { "message": { "content": "..." } } ] }
 * ----------------------------------------------------------- */
static gchar* extract_response_text(const gchar *raw_json) {
    if (!raw_json || !*raw_json)
        return g_strdup("(пустой ответ)");

    GError *error = NULL;
    JsonParser *parser = json_parser_new();
    if (!json_parser_load_from_data(parser, raw_json, -1, &error)) {
        gchar *err = g_strdup_printf("(ошибка парсинга JSON: %s)", error->message);
        g_error_free(error);
        g_object_unref(parser);
        return err;
    }

    JsonNode *root = json_parser_get_root(parser);
    if (!root || JSON_NODE_HOLDS_NULL(root)) {
        g_object_unref(parser);
        return g_strdup("(пустой JSON)");
    }

    JsonObject *obj = json_node_get_object(root);
    gchar *content = NULL;

    /* Попытка 1: Ollama /api/chat — ищем message.content */
    JsonNode *msg_node = json_object_get_member(obj, "message");
    if (msg_node && JSON_NODE_HOLDS_OBJECT(msg_node)) {
        JsonObject *msg_obj = json_node_get_object(msg_node);
        JsonNode *content_node = json_object_get_member(msg_obj, "content");
        if (content_node && JSON_NODE_HOLDS_VALUE(content_node))
            content = g_strdup(json_node_get_string(content_node));
    }

    /* Попытка 2: OpenAI — ищем choices[0].message.content */
    if (!content) {
        JsonNode *choices_node = json_object_get_member(obj, "choices");
        if (choices_node && JSON_NODE_HOLDS_ARRAY(choices_node)) {
            JsonArray *arr = json_node_get_array(choices_node);
            if (json_array_get_length(arr) > 0) {
                JsonNode *first = json_array_get_element(arr, 0);
                if (first && JSON_NODE_HOLDS_OBJECT(first)) {
                    JsonObject *ch_obj = json_node_get_object(first);
                    JsonNode *msg_n = json_object_get_member(ch_obj, "message");
                    if (msg_n && JSON_NODE_HOLDS_OBJECT(msg_n)) {
                        JsonObject *msg_o = json_node_get_object(msg_n);
                        JsonNode *cn = json_object_get_member(msg_o, "content");
                        if (cn && JSON_NODE_HOLDS_VALUE(cn))
                            content = g_strdup(json_node_get_string(cn));
                    }
                }
            }
        }
    }

    /* Попытка 3: прямой ключ "response" (Ollama generate) */
    if (!content) {
        JsonNode *resp_node = json_object_get_member(obj, "response");
        if (resp_node && JSON_NODE_HOLDS_VALUE(resp_node))
            content = g_strdup(json_node_get_string(resp_node));
    }

    g_object_unref(parser);

    if (!content)
        content = g_strdup("(не удалось извлечь ответ из JSON)");

    return content;
}

/* -----------------------------------------------------------
 *  CURL: write callback — накапливает сырые данные
 * ----------------------------------------------------------- */
typedef struct {
    GString *body;
} CurlBuffer;

static size_t write_cb(void *contents, size_t size, size_t nmemb, void *user_data) {
    size_t total = size * nmemb;
    CurlBuffer *buf = (CurlBuffer*)user_data;
    g_string_append_len(buf->body, (const char*)contents, total);
    return total;
}

/* -----------------------------------------------------------
 *  Формирование JSON-тела запроса (Ollama /api/chat)
 * ----------------------------------------------------------- */
static gchar* build_request_json(const gchar *model, GList *messages) {
    JsonBuilder *builder = json_builder_new();
    json_builder_begin_object(builder);

    /* model */
    json_builder_set_member_name(builder, "model");
    json_builder_add_string_value(builder, model);

    /* messages */
    json_builder_set_member_name(builder, "messages");
    json_builder_begin_array(builder);

    for (GList *iter = messages; iter; iter = iter->next) {
        ChatMessage *msg = (ChatMessage*)iter->data;
        json_builder_begin_object(builder);
        json_builder_set_member_name(builder, "role");
        json_builder_add_string_value(builder, msg->role);
        json_builder_set_member_name(builder, "content");
        json_builder_add_string_value(builder, msg->content);
        json_builder_end_object(builder);
    }

    json_builder_end_array(builder);

    /* stream: false (важно для Ollama — получаем полный ответ за раз) */
    json_builder_set_member_name(builder, "stream");
    json_builder_add_boolean_value(builder, FALSE);

    json_builder_end_object(builder);

    JsonNode *root = json_builder_get_root(builder);
    gchar *json_str = json_to_string(root, FALSE);
    json_node_free(root);
    g_object_unref(builder);

    return json_str;
}

/* -----------------------------------------------------------
 *  Поток: отправка HTTP-запроса (выполняется в GThread)
 * ----------------------------------------------------------- */
static gpointer send_message_thread(gpointer user_data) {
    ThreadData *td = (ThreadData*)user_data;

    CURL *curl = curl_easy_init();
    if (!curl) {
        td->success = FALSE;
        td->error_message = g_strdup("Не удалось инициализировать CURL");
        return NULL;
    }

    // Находим модель и получаем её URL
    ModelInfo *info = ai_settings_find_model(td->model);
    const gchar *url = info ? info->url : "http://localhost:11434/api/chat";

    // Формируем JSON
    gchar *json_body = build_request_json(td->model, td->messages);

    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    CurlBuffer buf;
    buf.body = g_string_new("");

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);

    CURLcode res = curl_easy_perform(curl);

    if (res != CURLE_OK) {
        td->success = FALSE;
        td->error_message = g_strdup_printf("Ошибка CURL: %s", curl_easy_strerror(res));
    } else {
        td->success = TRUE;
        td->response_text = extract_response_text(buf.body->str);
    }

    g_string_free(buf.body, TRUE);
    curl_slist_free_all(headers);
    g_free(json_body);
    curl_easy_cleanup(curl);

    g_idle_add((GSourceFunc)on_request_complete, td);

    return NULL;
}

/* -----------------------------------------------------------
 *  Callback главного цикла — выполняется в потоке GTK
 * ----------------------------------------------------------- */
static gboolean on_request_complete(gpointer user_data) {
    ThreadData *td = (ThreadData*)user_data;

    if (td->success) {
        append_to_chat("AI", td->response_text);
        history_push("assistant", td->response_text);
        history_save(); /* сохраняем историю */
    } else {
        append_to_chat("Ошибка", td->error_message);
    }

    // Обновляем статус
    if (td->success)
        gtk_label_set_text(GTK_LABEL(status_label), "✅ Ответ получен");
    else
        gtk_label_set_text(GTK_LABEL(status_label), "❌ Ошибка");

    // Разблокируем UI
    gtk_widget_set_sensitive(send_btn, TRUE);
    gtk_widget_set_sensitive(chat_entry, TRUE);
    gtk_widget_set_sensitive(context_btn, TRUE);
    gtk_widget_grab_focus(chat_entry);

    // Освобождаем данные потока
    g_free(td->model);
    history_copy_free(td->messages);
    g_free(td->response_text);
    g_free(td->error_message);
    g_free(td);

    return G_SOURCE_REMOVE;
}

/* -----------------------------------------------------------
 *  Обработчик кнопки "Отправить" / Enter
 * ----------------------------------------------------------- */
static void on_send_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    (void)data;

    gchar *text = get_entry_text();
    if (!text || strlen(text) == 0) {
        g_free(text);
        return;
    }

    g_strstrip(text);
    if (strlen(text) == 0) {
        g_free(text);
        return;
    }

    gchar *model = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(model_combo));
    if (!model) {
        append_to_chat("Ошибка", "Модель не выбрана");
        g_free(text);
        return;
    }

    append_to_chat("Вы", text);
    history_push("user", text);
    history_save(); /* сохраняем после каждого сообщения */
    clear_entry();

    // Блокируем UI
    gtk_widget_set_sensitive(send_btn, FALSE);
    gtk_widget_set_sensitive(chat_entry, FALSE);
    gtk_widget_set_sensitive(context_btn, FALSE);
    gtk_label_set_text(GTK_LABEL(status_label), "⏳ Отправка запроса...");

    ThreadData *td = g_new0(ThreadData, 1);
    td->model    = model;
    td->messages = history_dup();
    td->success  = FALSE;
    td->response_text = NULL;
    td->error_message = NULL;

    GThread *thread = g_thread_new("ai_request", send_message_thread, td);
    g_thread_unref(thread);

    g_free(text);
}

/* -----------------------------------------------------------
 *  Обработчик клавиш в поле ввода
 * ----------------------------------------------------------- */
static gboolean on_entry_key_press(GtkWidget *widget, GdkEventKey *event, gpointer data) {
    (void)widget;
    (void)data;

    if (event->keyval == GDK_KEY_Return || event->keyval == GDK_KEY_KP_Enter) {
        if (event->state & GDK_SHIFT_MASK)
            return FALSE;

        on_send_clicked(NULL, NULL);
        return TRUE;
    }

    return FALSE;
}

/* -----------------------------------------------------------
 *  Вставка выделенного текста из редактора в поле ввода
 * ----------------------------------------------------------- */
static void on_context_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    (void)data;

    GeanyDocument *doc = document_get_current();
    if (!doc || !doc->is_valid || !doc->editor) return;

    gchar *sel = NULL;

    if (sci_has_selection(doc->editor->sci))
        sel = sci_get_selection_contents(doc->editor->sci);

    if (!sel || strlen(sel) == 0) {
        if (sel) g_free(sel);
        gint length = sci_get_length(doc->editor->sci);
        sel = sci_get_contents_range(doc->editor->sci, 0, length);
    }

    if (!sel || strlen(sel) == 0) {
        g_free(sel);
        return;
    }

    const gchar *fname = doc->file_name ? doc->file_name : "untitled";

    gchar *context = g_strdup_printf(
        "Файл: %s\n```%s\n%s\n```\n",
        fname,
        doc->file_type ? doc->file_type->name : "",
        sel);
    g_free(sel);

    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat_entry));
    gtk_text_buffer_set_text(buf, context, -1);
    g_free(context);

    gtk_widget_grab_focus(chat_entry);
}

/* -----------------------------------------------------------
 *  Очистка чата (кнопка)
 * ----------------------------------------------------------- */
static void on_clear_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    (void)data;

    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat_view));
    gtk_text_buffer_set_text(buffer, "", -1);
    g_list_free_full(chat_history, chat_message_free);
    chat_history = NULL;

    history_delete_file(); // удаляем сохранённую историю
}

/* -----------------------------------------------------------
 *  Кнопка настроек
 * ----------------------------------------------------------- */
static void on_settings_clicked(GtkWidget *button, gpointer data) {
    (void)data;
    GtkWidget *parent = gtk_widget_get_toplevel(button);
    ai_settings_show_dialog(parent);
}

/* -----------------------------------------------------------
 *  Обновление выпадающего списка моделей из настроек
 * ----------------------------------------------------------- */
static void update_model_combo(void) {
    gchar *current = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(model_combo));

    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(model_combo));

    GList *models = ai_settings_get_models();
    gint active_idx = 0;
    gint idx = 0;

    for (GList *iter = models; iter; iter = iter->next, idx++) {
        ModelInfo *info = (ModelInfo*)iter->data;
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(model_combo), info->name);
        if (current && g_strcmp0(info->name, current) == 0)
            active_idx = idx;
    }

    if (models)
        gtk_combo_box_set_active(GTK_COMBO_BOX(model_combo), active_idx);

    g_free(current);
}

static void on_settings_changed(gpointer user_data) {
    (void)user_data;
    update_model_combo();
}

/* -----------------------------------------------------------
 *  Обработчик смены модели в комбобоксе
 *  Сохраняет выбор в настройки
 * ----------------------------------------------------------- */
static void on_model_combo_changed(GtkComboBox *combo, gpointer data) {
    (void)data;
    gchar *model = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(combo));
    if (model) {
        ai_settings_set_last_model(model);
        g_free(model);
    }
}

/* -----------------------------------------------------------
 *  Инициализация плагина (вызывается Geany)
 * ----------------------------------------------------------- */
static gboolean ai_chat_init(GeanyPlugin *plugin, gpointer pdata) {
    (void)pdata;

    geany_plugin = plugin;
    geany_data   = plugin->geany_data;

    ai_settings_init(plugin);
    curl_global_init(CURL_GLOBAL_DEFAULT);

    /* ---- Корневой контейнер ---- */
    main_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_container_set_border_width(GTK_CONTAINER(main_vbox), 5);

    /* ---- Верхняя панель: выбор модели + кнопки ---- */
    GtkWidget *top_hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_box_pack_start(GTK_BOX(main_vbox), top_hbox, FALSE, FALSE, 2);

    GtkWidget *model_label = gtk_label_new("Модель:");
    gtk_box_pack_start(GTK_BOX(top_hbox), model_label, FALSE, FALSE, 2);

    model_combo = gtk_combo_box_text_new();
    GList *models = ai_settings_get_models();

    // Определяем, какую модель выбрать
    const gchar *last = ai_settings_get_last_model();
    gint active_idx = 0;
    gint idx = 0;

    for (GList *iter = models; iter; iter = iter->next, idx++) {
        ModelInfo *info = (ModelInfo*)iter->data;
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(model_combo), info->name);
        if (last && g_strcmp0(info->name, last) == 0)
            active_idx = idx;
    }
    if (models)
        gtk_combo_box_set_active(GTK_COMBO_BOX(model_combo), active_idx);

    // Сигнал на изменение модели — сохраняем выбор
    g_signal_connect(model_combo, "changed", G_CALLBACK(on_model_combo_changed), NULL);

    gtk_box_pack_start(GTK_BOX(top_hbox), model_combo, TRUE, TRUE, 2);

    // Кнопка очистки чата
    GtkWidget *clear_btn = gtk_button_new_from_icon_name("edit-clear", GTK_ICON_SIZE_BUTTON);
    gtk_button_set_relief(GTK_BUTTON(clear_btn), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(clear_btn, "Очистить чат");
    g_signal_connect(clear_btn, "clicked", G_CALLBACK(on_clear_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(top_hbox), clear_btn, FALSE, FALSE, 2);

    // Кнопка настроек
    GtkWidget *settings_btn = gtk_button_new_from_icon_name("preferences-system", GTK_ICON_SIZE_BUTTON);
    gtk_button_set_relief(GTK_BUTTON(settings_btn), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(settings_btn, "Настройки");
    g_signal_connect(settings_btn, "clicked", G_CALLBACK(on_settings_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(top_hbox), settings_btn, FALSE, FALSE, 2);

    /* ---- Окно чата (история) ---- */
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);

    chat_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(chat_view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(chat_view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(chat_view), FALSE);
    gtk_container_add(GTK_CONTAINER(scroll), chat_view);
    gtk_box_pack_start(GTK_BOX(main_vbox), scroll, TRUE, TRUE, 2);

    /* ---- Загружаем и отображаем сохранённую историю ---- */
    GList *saved = history_load();
    if (saved) {
        chat_history = saved;
        history_display_in_chat(chat_history);
    }

    /* ---- Нижняя панель: поле ввода слева, кнопки справа вертикально ---- */
    GtkWidget *bottom_hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_box_pack_start(GTK_BOX(main_vbox), bottom_hbox, FALSE, FALSE, 2);

    GtkWidget *entry_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(entry_scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_widget_set_hexpand(entry_scroll, TRUE);
    gtk_widget_set_size_request(entry_scroll, -1, 80);

    chat_entry = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(chat_entry), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(chat_entry), FALSE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(chat_entry), 4);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(chat_entry), 2);

    g_signal_connect(chat_entry, "key-press-event",
                     G_CALLBACK(on_entry_key_press), NULL);
    gtk_container_add(GTK_CONTAINER(entry_scroll), chat_entry);
    gtk_box_pack_start(GTK_BOX(bottom_hbox), entry_scroll, TRUE, TRUE, 2);

    // Вертикальный контейнер для кнопок справа
    GtkWidget *button_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_widget_set_valign(button_vbox, GTK_ALIGN_END);
    gtk_box_pack_start(GTK_BOX(bottom_hbox), button_vbox, FALSE, FALSE, 2);

    send_btn = gtk_button_new_from_icon_name("mail-send", GTK_ICON_SIZE_BUTTON);
    gtk_button_set_relief(GTK_BUTTON(send_btn), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(send_btn, "Отправить (Enter)");
    plugin_signal_connect(plugin, G_OBJECT(send_btn), "clicked",
                          FALSE, G_CALLBACK(on_send_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(button_vbox), send_btn, FALSE, FALSE, 2);

    context_btn = gtk_button_new_from_icon_name("insert-text", GTK_ICON_SIZE_BUTTON);
    gtk_button_set_relief(GTK_BUTTON(context_btn), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(context_btn,
        "Вставить выделенный текст (или весь файл) как контекст");
    plugin_signal_connect(plugin, G_OBJECT(context_btn), "clicked",
                          FALSE, G_CALLBACK(on_context_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(button_vbox), context_btn, FALSE, FALSE, 2);

    /* ---- Строка статуса ---- */
    status_label = gtk_label_new("Готов");
    gtk_widget_set_halign(status_label, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(status_label), "dim-label");
    gtk_box_pack_start(GTK_BOX(main_vbox), status_label, FALSE, FALSE, 0);

    /* ---- Вкладка в боковую панель ---- */
    GtkWidget *tab_label = gtk_label_new("Чат ИИ");
    gtk_widget_show_all(main_vbox);

    gtk_notebook_append_page(GTK_NOTEBOOK(geany_data->main_widgets->sidebar_notebook),
                             main_vbox, tab_label);
    gtk_widget_show_all(geany_data->main_widgets->sidebar_notebook);

    ai_settings_set_changed_callback(on_settings_changed, NULL);

    // Если история загружена — не показываем приветствие
    if (!saved) {
        append_to_chat("Система",
            "Плагин AI Chat загружен. Выберите модель, "
            "настройте URL в 'Настройки' и отправляйте сообщения.\n"
            "Enter — отправить, Shift+Enter — новая строка.");
    }

    return TRUE;
}

/* -----------------------------------------------------------
 *  Очистка (вызывается при выгрузке плагина)
 * ----------------------------------------------------------- */
static void ai_chat_cleanup(GeanyPlugin *plugin, gpointer pdata) {
    (void)plugin;
    (void)pdata;

    if (main_vbox && GTK_IS_WIDGET(main_vbox)) {
        gint page = gtk_notebook_page_num(
            GTK_NOTEBOOK(geany_data->main_widgets->sidebar_notebook), main_vbox);
        if (page >= 0)
            gtk_notebook_remove_page(
                GTK_NOTEBOOK(geany_data->main_widgets->sidebar_notebook), page);
    }

    g_list_free_full(chat_history, chat_message_free);
    chat_history = NULL;

    ai_settings_cleanup();
    curl_global_cleanup();
}

/* -----------------------------------------------------------
 *  Точка входа (Geany Plugin API)
 * ----------------------------------------------------------- */
G_MODULE_EXPORT
void geany_load_module(GeanyPlugin *plugin) {
    plugin->info->name        = "AI Chat Assistant";
    plugin->info->description = "Chat panel for local AI models (Ollama)";
    plugin->info->version     = "2.1";
    plugin->info->author      = "Windik";

    plugin->funcs->init    = ai_chat_init;
    plugin->funcs->cleanup = ai_chat_cleanup;

    GEANY_PLUGIN_REGISTER(plugin, 247);
}