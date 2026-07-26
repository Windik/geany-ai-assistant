/*
 * ai_chat.c — Geany Plugin: AI Chat Assistant (WebView)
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
 *
 * Uses GtkWebView + embedded highlight.js for beautiful
 * rendering of Markdown, syntax highlighting and a copy button.
 *
 * Dependencies: geany, gtk+-3.0, libcurl, json-glib-1.0, webkit2gtk-4.1
 *
 * Build:
 *   python3 gen_resources.py && make
 */

#include <geanyplugin.h>
#include <gtk/gtk.h>
#include <curl/curl.h>
#include <string.h>
#include <unistd.h>
#include <json-glib/json-glib.h>
#include <webkit2/webkit2.h>

#include "ai_settings.h"
#include "resources.h"

GeanyPlugin *geany_plugin;
GeanyData   *geany_data;

/* -----------------------------------------------------------
 *  UI elements
 * ----------------------------------------------------------- */
static GtkWidget *webview;
static GtkWidget *chat_entry;
static GtkWidget *model_combo;
static GtkWidget *main_vbox;
static GtkWidget *send_btn;
static GtkWidget *context_btn;
static GtkWidget *status_label;

/* -----------------------------------------------------------
 *  Data types
 * ----------------------------------------------------------- */
typedef struct { gchar *role; gchar *content; } ChatMessage;
typedef struct {
    gchar *model; GList *messages;
    gboolean success;
    gchar *response_text;
    gchar *error_message;
} ThreadData;

static gboolean on_request_complete(gpointer);
static void on_send_clicked(GtkWidget *, gpointer);

/* -----------------------------------------------------------
 *  History
 * ----------------------------------------------------------- */
#define MAX_HISTORY 20
static GList *chat_history = NULL;

static void chat_message_free(gpointer d) {
    ChatMessage *m = (ChatMessage*)d;
    if (m) { g_free(m->role); g_free(m->content); g_free(m); }
}

static void history_push(const gchar *role, const gchar *content) {
    ChatMessage *m = g_new0(ChatMessage, 1);
    m->role = g_strdup(role); m->content = g_strdup(content);
    chat_history = g_list_append(chat_history, m);
    if (g_list_length(chat_history) > MAX_HISTORY) {
        GList *f = g_list_first(chat_history);
        if (f) { chat_message_free(f->data); chat_history = g_list_delete_link(chat_history, f); }
    }
}

static GList* history_dup(void) {
    GList *c = NULL;
    for (GList *i = chat_history; i; i = i->next) {
        ChatMessage *o = (ChatMessage*)i->data;
        ChatMessage *m = g_new0(ChatMessage, 1);
        m->role = g_strdup(o->role); m->content = g_strdup(o->content);
        c = g_list_append(c, m);
    }
    return c;
}

static void history_copy_free(GList *m) { g_list_free_full(m, chat_message_free); }

static gchar* history_file_path(void) {
    const gchar *d = ai_settings_get_config_dir();
    return d ? g_build_filename(d, "history.json", NULL) : NULL;
}

static void history_save(void) {
    gchar *p = history_file_path();
    if (!p) return;
    gchar *d = g_path_get_dirname(p);
    g_mkdir_with_parents(d, 0755); g_free(d);
    JsonBuilder *b = json_builder_new();
    json_builder_begin_array(b);
    for (GList *i = chat_history; i; i = i->next) {
        ChatMessage *m = (ChatMessage*)i->data;
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "role"); json_builder_add_string_value(b, m->role);
        json_builder_set_member_name(b, "content"); json_builder_add_string_value(b, m->content);
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
    JsonNode *r = json_builder_get_root(b);
    gchar *s = json_to_string(r, TRUE);
    json_node_free(r); g_object_unref(b);
    g_file_set_contents(p, s, -1, NULL);
    g_free(s); g_free(p);
}

static GList* history_load(void) {
    gchar *p = history_file_path();
    if (!p) return NULL;
    gchar *c = NULL;
    if (!g_file_get_contents(p, &c, NULL, NULL)) { g_free(p); return NULL; }
    g_free(p);
    GList *ld = NULL;
    JsonParser *ps = json_parser_new();
    GError *e = NULL;
    if (!json_parser_load_from_data(ps, c, -1, &e)) {
        g_warning("AI Chat: history parse: %s", e->message);
        g_error_free(e); g_object_unref(ps); g_free(c); return NULL;
    }
    g_free(c);
    JsonNode *rt = json_parser_get_root(ps);
    if (!rt || !JSON_NODE_HOLDS_ARRAY(rt)) { g_object_unref(ps); return NULL; }
    JsonArray *a = json_node_get_array(rt);
    for (guint i = 0; i < json_array_get_length(a); i++) {
        JsonNode *el = json_array_get_element(a, i);
        if (!el || !JSON_NODE_HOLDS_OBJECT(el)) continue;
        JsonObject *o = json_node_get_object(el);
        JsonNode *rn = json_object_get_member(o, "role");
        JsonNode *cn = json_object_get_member(o, "content");
        if (!rn || !cn) continue;
        ChatMessage *m = g_new0(ChatMessage, 1);
        m->role = g_strdup(json_node_get_string(rn));
        m->content = g_strdup(json_node_get_string(cn));
        ld = g_list_append(ld, m);
    }
    g_object_unref(ps);
    return ld;
}

static void history_delete_file(void) {
    gchar *p = history_file_path();
    if (p) { unlink(p); g_free(p); }
}

/* -----------------------------------------------------------
 *  Logging
 * ----------------------------------------------------------- */
static void log_raw_response(const gchar *model, const gchar *raw) {
    const gchar *dir = ai_settings_get_config_dir();
    if (!dir) return;
    gchar *lp = g_build_filename(dir, "raw_responses.log", NULL);
    if (!lp) return;
    gchar *ld = g_path_get_dirname(lp);
    g_mkdir_with_parents(ld, 0755); g_free(ld);
    GDateTime *n = g_date_time_new_now_local();
    gchar *ts = g_date_time_format(n, "%Y-%m-%d %H:%M:%S");
    gchar *en = g_strdup_printf("=== %s ===\nModel: %s\n%s\n\n", ts, model ?: "unknown", raw ?: "(null)");
    g_date_time_unref(n); g_free(ts);
    GFile *f = g_file_new_for_path(lp);
    GError *err = NULL;
    GFileOutputStream *st = g_file_append_to(f, G_FILE_CREATE_NONE, NULL, &err);
    if (st) {
        g_output_stream_write(G_OUTPUT_STREAM(st), en, strlen(en), NULL, &err);
        g_output_stream_close(G_OUTPUT_STREAM(st), NULL, NULL);
        g_object_unref(st);
    } else { g_warning("AI Chat: log error: %s", err->message); g_error_free(err); }
    g_object_unref(f); g_free(en); g_free(lp);
}

/* -----------------------------------------------------------
 *  Markdown → HTML parser (operates on plain text input)
 *  Supports:
 *    ```lang ... ``` → <pre><code class="language-...">
 *    `code`          → <code>
 *    # heading       → <h1>..<h3>
 *    **bold**        → <strong>
 * ----------------------------------------------------------- */
static GString* escape_and_markdown(const gchar *text) {
    if (!text || !*text) return g_string_new("");

    GString *out = g_string_new("");
    const gchar *p = text;
    gboolean in_code_fence = FALSE;
    GString *code_accum = NULL;
    gchar *code_lang = NULL;

    while (*p) {
        const gchar *nl = strchr(p, '\n');
        gint line_len = nl ? (gint)(nl - p) : (gint)strlen(p);
        gchar *line = g_strndup(p, line_len);
        gboolean is_fence = (line_len >= 3 && line[0] == '`' && line[1] == '`' && line[2] == '`');

        if (is_fence) {
            if (!in_code_fence) {
                /* Code block start */
                in_code_fence = TRUE;
                code_accum = g_string_new("");
                /* Extract language after ``` */
                if (line_len > 3) {
                    g_free(code_lang);
                    code_lang = g_strstrip(g_strndup(line + 3, line_len - 3));
                }
                g_free(line);
                p += line_len; if (nl) p++;
                while (*p) {
                    const gchar *cnl = strchr(p, '\n');
                    gint cl = cnl ? (gint)(cnl - p) : (gint)strlen(p);
                    if (cl >= 3 && p[0] == '`' && p[1] == '`' && p[2] == '`') {
                        p += cl; if (cnl) p++;
                        break;
                    }
                    if (code_accum->len > 0) g_string_append_c(code_accum, '\n');
                    g_string_append_len(code_accum, p, cl);
                    p += cl; if (cnl) p++; else break;
                }
                /* Generate HTML for the code block */
                GString *esc_code = g_string_new("");
                for (const gchar *cp = code_accum->str; *cp; cp++) {
                    switch (*cp) {
                        case '&': g_string_append(esc_code, "&"); break;
                        case '<': g_string_append(esc_code, "<"); break;
                        case '>': g_string_append(esc_code, ">"); break;
                        case '"': g_string_append(esc_code, "&#34;"); break;
                        default:  g_string_append_c(esc_code, *cp); break;
                    }
                }
                /* Pass code to JS via a data-attribute.
                   Must escape quotes and slashes for the HTML attribute. */
                GString *attr_code = g_string_new("");
                for (const gchar *cp = code_accum->str; *cp; cp++) {
                    if (*cp == '&') g_string_append(attr_code, "&");
                    else if (*cp == '"') g_string_append(attr_code, "&#34;");
                    else if (*cp == '\'') g_string_append(attr_code, "&#39;");
                    else if (*cp == '<') g_string_append(attr_code, "<");
                    else if (*cp == '>') g_string_append(attr_code, ">");
                    else g_string_append_c(attr_code, *cp);
                }
                g_string_append_printf(out,
                    "<div class=\"code-block\">"
                    "<div class=\"code-header\">"
                    "<span class=\"code-lang\">%s</span>"
                    "<button class=\"copy-btn\" onclick=\"(function(el){var ta=document.createElement('textarea');ta.value=el.dataset.code;ta.style.position='fixed';ta.style.opacity='0';document.body.appendChild(ta);ta.select();try{document.execCommand('copy')}catch(e){}document.body.removeChild(ta);el.textContent='\\u2713';setTimeout(function(){el.textContent='Copy'},2000)})(this)\" "
                    "data-code=\"%s\">Copy</button>"
                    "</div>"
                    "<pre><code class=\"language-%s hljs\">%s</code></pre>"
                    "</div>\n",
                    code_lang ? code_lang : "code",
                    attr_code->str,
                    code_lang ? code_lang : "",
                    esc_code->str);
                g_string_free(attr_code, TRUE);
                g_string_free(esc_code, TRUE);
                g_string_free(code_accum, TRUE);
                code_accum = NULL;
                continue;
            }
            g_free(line);
            p += line_len; if (nl) p++;
            continue;
        }

        if (in_code_fence) {
            g_free(line);
            p += line_len; if (nl) p++;
            continue;
        }

        /* Plain line — escape HTML then parse inline Markdown */
        GString *esc = g_string_new("");
        for (const gchar *cp = line; *cp; cp++) {
            switch (*cp) {
                case '&': g_string_append(esc, "&"); break;
                case '<': g_string_append(esc, "<"); break;
                case '>': g_string_append(esc, ">"); break;
                case '"': g_string_append(esc, "&#34;"); break;
                default:  g_string_append_c(esc, *cp); break;
            }
        }
        gchar *esc_str = g_string_free(esc, FALSE);

        /* Check for heading # */
        gboolean is_heading = FALSE;
        if (line_len > 1 && line[0] == '#') {
            gint hlevel = 1;
            while (hlevel < line_len && line[hlevel] == '#') hlevel++;
            if (hlevel <= 6 && hlevel < line_len && line[hlevel] == ' ') {
                gint offset = hlevel + 1; // skip ### and space
                const gchar *heading_text = esc_str + offset;
                g_string_append_printf(out, "<h%d>%s</h%d>\n", hlevel, heading_text, hlevel);
                is_heading = TRUE;
            }
        }

        if (!is_heading) {
            /* Inline code: `...` → <code>...</code> */
            GString *with_code = g_string_new("");
            const gchar *sp = esc_str;
            while (*sp) {
                const gchar *bt = strchr(sp, '`');
                if (!bt) {
                    g_string_append(with_code, sp);
                    break;
                }
                g_string_append_len(with_code, sp, bt - sp);
                const gchar *bte = strchr(bt + 1, '`');
                if (!bte) {
                    g_string_append_c(with_code, '`');
                    g_string_append(with_code, bt + 1);
                    break;
                }
                gint clen = bte - bt - 1;
                g_string_append_printf(with_code, "<code>");
                g_string_append_len(with_code, bt + 1, clen);
                g_string_append_printf(with_code, "</code>");
                sp = bte + 1;
            }

            /* **bold** → <strong> */
            GString *with_bold = g_string_new("");
            const gchar *sp2 = with_code->str;
            while (*sp2) {
                const gchar *bs = strstr(sp2, "**");
                if (!bs) {
                    g_string_append(with_bold, sp2);
                    break;
                }
                g_string_append_len(with_bold, sp2, bs - sp2);
                const gchar *be = strstr(bs + 2, "**");
                if (!be) {
                    g_string_append(with_bold, bs);
                    break;
                }
                gint blen = be - bs - 2;
                if (blen > 0) {
                    g_string_append_printf(with_bold, "<strong>");
                    g_string_append_len(with_bold, bs + 2, blen);
                    g_string_append_printf(with_bold, "</strong>");
                }
                sp2 = be + 2;
            }

            g_string_append_printf(out, "<p>%s</p>\n", with_bold->str);
            g_string_free(with_bold, TRUE);
            g_string_free(with_code, TRUE);
        }

        g_free(esc_str);
        g_free(line);
        p += line_len; if (nl) p++;
    }

    g_free(code_lang);
    return out;
}

/* -----------------------------------------------------------
 *  HTML generation
 * ----------------------------------------------------------- */
static gchar* build_chat_html(void) {
    GString *html = g_string_new("");
    for (GList *i = chat_history; i; i = i->next) {
        ChatMessage *m = (ChatMessage*)i->data;
        const gchar *sender, *cls;
        if (g_strcmp0(m->role, "user") == 0)       { sender = "You"; cls = "user"; }
        else if (g_strcmp0(m->role, "assistant") == 0) { sender = "AI"; cls = "ai"; }
        else if (g_strcmp0(m->role, "system") == 0)    { sender = "System"; cls = "system"; }
        else { sender = m->role; cls = "other"; }

        /* Convert Markdown → HTML */
        GString *content_html = escape_and_markdown(m->content);
        g_string_append_printf(html,
            "<div class=\"msg %s\">"
            "<div class=\"sender\">%s:</div>"
            "<div class=\"content\">%s</div>"
            "</div>\n",
            cls, sender, content_html->str);
        g_string_free(content_html, TRUE);
    }
    return g_string_free(html, FALSE);
}

/* -----------------------------------------------------------
 *  Render HTML in WebView
 * ----------------------------------------------------------- */
static void render_chat(void);

static gboolean render_chat_idle(gpointer _unused) {
    (void)_unused;
    render_chat();
    return G_SOURCE_REMOVE;
}

static void render_chat(void) {
    gchar *msgs = build_chat_html();
    /* Get embedded JS and CSS as null-terminated strings */
    gchar *js_str = g_malloc(highlight_js_len + 1);
    memcpy(js_str, _highlight_js_data, highlight_js_len);
    js_str[highlight_js_len] = '\0';

    gchar *css_str = g_malloc(highlight_css_len + 1);
    memcpy(css_str, _highlight_css_data, highlight_css_len);
    css_str[highlight_css_len] = '\0';

    /* Escape JS string for embedding in <script> — actually we embed it directly,
       but need to handle </script> sequences. highlight.min.js has none. */

    const char *tmpl =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\">\n"
        "<style>\n"
        "  *{margin:0;padding:0;box-sizing:border-box;}\n"
        "  body{font-family:-apple-system,'Segoe UI',sans-serif;font-size:14px;"
        "background:#1a1a2e;color:#e0e0e0;padding:8px 12px;line-height:1.6;}\n"
        "  .msg{margin-bottom:10px;}\n"
        "  .sender{font-weight:bold;margin-bottom:2px;}\n"
        "  .user .sender{color:#a6e22e;}\n"
        "  .ai .sender{color:#66d9ef;}\n"
        "  .system .sender{color:#888;}\n"
        "  .content p{margin:4px 0;}\n"
        "  .content code{background:#3a3a3a;color:#e6db74;padding:1px 5px;border-radius:3px;"
        "font-family:'Consolas','Courier New',monospace;font-size:13px;}\n"
        "  .content h1,.content h2,.content h3{color:#66d9ef;margin:8px 0 4px;}\n"
        "  .code-block{background:#1e1e1e;border:1px solid #333;border-radius:6px;margin:8px 0;overflow:hidden;}\n"
        "  .code-header{display:flex;justify-content:space-between;align-items:center;"
        "background:#2d2d2d;padding:4px 12px;border-bottom:1px solid #333;font-size:12px;}\n"
        "  .code-lang{color:#888;}\n"
        "  .copy-btn{background:#3a3a3a;color:#ccc;border:1px solid #555;border-radius:4px;"
        "padding:2px 8px;cursor:pointer;font-size:12px;}\n"
        "  .copy-btn:hover{background:#555;color:#fff;}\n"
        "  pre{margin:0!important;padding:8px 12px!important;background:transparent!important;border:none!important;}\n"
        "  pre code{background:transparent!important;padding:0!important;"
        "font-size:13px;line-height:1.4;}\n"
        "%s\n"
        "</style>\n"
        "</head><body><div id=\"chat\">%s</div>\n"
        "<script>\n"
        "function copyText(t){navigator.clipboard.writeText(t).catch(function(e){});"
        "document.getElementById('status').innerText='✅ Code copied';setTimeout(function(){"
        "document.getElementById('status').innerText='';},2000);}\n"
        "</script>\n"
        "<script>%s</script>\n"
        "<script>hljs.highlightAll();</script>\n"
        "<script>window.scrollTo(0,document.body.scrollHeight);</script>\n"
        "<div id=\"status\" style=\"position:fixed;bottom:0;right:8px;font-size:12px;color:#888;\"></div>\n"
        "</body></html>\n";

    gchar *full = g_strdup_printf(tmpl, css_str, msgs, js_str);
    g_free(msgs);
    g_free(js_str);
    g_free(css_str);

    webkit_web_view_load_html(WEBKIT_WEB_VIEW(webview), full, NULL);
    g_free(full);
}

/* -----------------------------------------------------------
 *  append_to_chat
 * ----------------------------------------------------------- */
static void append_to_chat(const char *sender, const char *text) {
    const gchar *role;
    if (g_strcmp0(sender, "You") == 0) role = "user";
    else if (g_strcmp0(sender, "AI") == 0) role = "assistant";
    else if (g_strcmp0(sender, "System") == 0) role = "system";
    else role = "user";
    history_push(role, text);
    history_save();
    render_chat();
}

/* -----------------------------------------------------------
 *  Status — with dynamic colouring
 * ----------------------------------------------------------- */
static guint status_timer = 0;
static gboolean reset_status(gpointer d) {
    (void)d;
    gtk_label_set_text(GTK_LABEL(status_label), "Ready");
    gtk_widget_set_name(status_label, "ai-status-ready");
    return G_SOURCE_REMOVE;
}
static void set_status(const gchar *msg, guint sec) {
    gtk_label_set_text(GTK_LABEL(status_label), msg);
    if (status_timer) { g_source_remove(status_timer); }
    status_timer = sec ? g_timeout_add_seconds(sec, reset_status, NULL) : 0;
    /* Pick a colour based on message content */
    const gchar *name;
    if (g_str_has_prefix(msg, "⏳"))
        name = "ai-status-wait";
    else if (g_str_has_prefix(msg, "✅"))
        name = "ai-status-ok";
    else if (g_str_has_prefix(msg, "❌"))
        name = "ai-status-err";
    else
        name = "ai-status-ready";
    gtk_widget_set_name(status_label, name);
}

static gchar* get_entry_text(void) {
    GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat_entry));
    GtkTextIter s, e;
    gtk_text_buffer_get_start_iter(b, &s); gtk_text_buffer_get_end_iter(b, &e);
    return gtk_text_buffer_get_text(b, &s, &e, FALSE);
}
static void clear_entry(void) {
    GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat_entry));
    gtk_text_buffer_set_text(b, "", -1);
}

static gchar* extract_response_text(const gchar *raw_json) {
    if (!raw_json || !*raw_json) return g_strdup("(empty response)");
    GError *err = NULL;
    JsonParser *ps = json_parser_new();
    if (!json_parser_load_from_data(ps, raw_json, -1, &err)) {
        gchar *r = g_strdup_printf("(JSON: %s)", err->message);
        g_error_free(err); g_object_unref(ps); return r;
    }
    JsonNode *rt = json_parser_get_root(ps);
    if (!rt || JSON_NODE_HOLDS_NULL(rt)) { g_object_unref(ps); return g_strdup("(empty JSON)"); }
    JsonObject *obj = json_node_get_object(rt);
    gchar *content = NULL;
    JsonNode *mn = json_object_get_member(obj, "message");
    if (mn && JSON_NODE_HOLDS_OBJECT(mn)) {
        JsonNode *cn = json_object_get_member(json_node_get_object(mn), "content");
        if (cn && JSON_NODE_HOLDS_VALUE(cn)) content = g_strdup(json_node_get_string(cn));
    }
    if (!content) {
        JsonNode *cn = json_object_get_member(obj, "choices");
        if (cn && JSON_NODE_HOLDS_ARRAY(cn)) {
            JsonArray *a = json_node_get_array(cn);
            if (json_array_get_length(a) > 0) {
                JsonNode *f = json_array_get_element(a, 0);
                if (f && JSON_NODE_HOLDS_OBJECT(f)) {
                    JsonNode *ms = json_object_get_member(json_node_get_object(f), "message");
                    if (ms && JSON_NODE_HOLDS_OBJECT(ms)) {
                        JsonNode *c = json_object_get_member(json_node_get_object(ms), "content");
                        if (c && JSON_NODE_HOLDS_VALUE(c)) content = g_strdup(json_node_get_string(c));
                    }
                }
            }
        }
    }
    if (!content) {
        JsonNode *rn = json_object_get_member(obj, "response");
        if (rn && JSON_NODE_HOLDS_VALUE(rn)) content = g_strdup(json_node_get_string(rn));
    }
    g_object_unref(ps);
    return content ?: g_strdup("(parse failed)");
}

typedef struct { GString *body; } CurlBuffer;
static size_t write_cb(void *c, size_t s, size_t n, void *u) {
    size_t t = s * n;
    CurlBuffer *b = (CurlBuffer*)u;
    g_string_append_len(b->body, (const char*)c, t);
    return t;
}

static gchar* build_request_json(const gchar *model, GList *msgs) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "model"); json_builder_add_string_value(b, model);
    json_builder_set_member_name(b, "messages"); json_builder_begin_array(b);
    for (GList *i = msgs; i; i = i->next) {
        ChatMessage *m = (ChatMessage*)i->data;
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "role"); json_builder_add_string_value(b, m->role);
        json_builder_set_member_name(b, "content"); json_builder_add_string_value(b, m->content);
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
    json_builder_set_member_name(b, "stream"); json_builder_add_boolean_value(b, FALSE);
    json_builder_end_object(b);
    JsonNode *r = json_builder_get_root(b);
    gchar *s = json_to_string(r, FALSE);
    json_node_free(r); g_object_unref(b);
    return s;
}

static gpointer send_message_thread(gpointer ud) {
    ThreadData *td = (ThreadData*)ud;
    CURL *curl = curl_easy_init();
    if (!curl) { td->success = FALSE; td->error_message = g_strdup("CURL init failed"); return NULL; }
    ModelInfo *info = ai_settings_find_model(td->model);
    const gchar *url = info ? info->url : "http://localhost:11434/api/chat";
    gchar *jbody = build_request_json(td->model, td->messages);
    struct curl_slist *h = NULL;
    h = curl_slist_append(h, "Content-Type: application/json");
    CurlBuffer buf; buf.body = g_string_new("");
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, jbody);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        td->success = FALSE;
        if (res == CURLE_OPERATION_TIMEDOUT) {
            td->error_message = g_strdup("⏳ Timeout reached. The model is taking too long to respond. "
                "Try increasing the timeout or check if the model is still running.");
        } else {
            td->error_message = g_strdup_printf("CURL: %s", curl_easy_strerror(res));
        }
    } else {
        td->success = TRUE;
        log_raw_response(td->model, buf.body->str);
        td->response_text = extract_response_text(buf.body->str);
    }
    g_string_free(buf.body, TRUE);
    curl_slist_free_all(h); g_free(jbody);
    curl_easy_cleanup(curl);
    g_idle_add((GSourceFunc)on_request_complete, td);
    return NULL;
}

static gboolean on_request_complete(gpointer ud) {
    ThreadData *td = (ThreadData*)ud;
    if (td->success) { append_to_chat("AI", td->response_text); }
    else { append_to_chat("Error", td->error_message); }
    set_status(td->success ? "✅ Response received" : "❌ Error", 3);
    gtk_widget_set_sensitive(send_btn, TRUE);
    gtk_widget_set_sensitive(chat_entry, TRUE);
    gtk_widget_set_sensitive(context_btn, TRUE);
    gtk_widget_grab_focus(chat_entry);
    g_free(td->model); history_copy_free(td->messages);
    g_free(td->response_text); g_free(td->error_message); g_free(td);
    return G_SOURCE_REMOVE;
}

static void on_send_clicked(GtkWidget *w, gpointer d) {
    (void)w; (void)d;
    gchar *text = get_entry_text();
    if (!text || strlen(text) == 0) { g_free(text); return; }
    g_strstrip(text);
    if (strlen(text) == 0) { g_free(text); return; }
    gchar *model = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(model_combo));
    if (!model) { append_to_chat("Error", "No model selected"); g_free(text); return; }
    append_to_chat("You", text); clear_entry();
    gtk_widget_set_sensitive(send_btn, FALSE);
    gtk_widget_set_sensitive(chat_entry, FALSE);
    gtk_widget_set_sensitive(context_btn, FALSE);
    set_status("⏳ Sending...", 0);
    ThreadData *td = g_new0(ThreadData, 1);
    td->model = model; td->messages = history_dup();
    td->success = FALSE; td->response_text = NULL; td->error_message = NULL;
    GThread *th = g_thread_new("ai_req", send_message_thread, td);
    g_thread_unref(th);
    g_free(text);
}

static gboolean on_entry_key_press(GtkWidget *w, GdkEventKey *ev, gpointer d) {
    (void)w; (void)d;
    if ((ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) && !(ev->state & GDK_SHIFT_MASK)) {
        on_send_clicked(NULL, NULL);
        return TRUE;
    }
    return FALSE;
}

static void on_context_clicked(GtkWidget *w, gpointer d) {
    (void)w; (void)d;
    GeanyDocument *doc = document_get_current();
    if (!doc || !doc->is_valid || !doc->editor) return;
    gchar *sel = NULL;
    if (sci_has_selection(doc->editor->sci)) sel = sci_get_selection_contents(doc->editor->sci);
    if (!sel || strlen(sel) == 0) {
        if (sel) g_free(sel);
        gint len = sci_get_length(doc->editor->sci);
        sel = sci_get_contents_range(doc->editor->sci, 0, len);
    }
    if (!sel || strlen(sel) == 0) { g_free(sel); return; }
    const gchar *fn = doc->file_name ?: "untitled";
    gchar *ctx = g_strdup_printf("File: %s\n```%s\n%s\n```\n", fn,
        doc->file_type ? doc->file_type->name : "", sel);
    g_free(sel);
    GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(chat_entry));
    gtk_text_buffer_set_text(b, ctx, -1);
    g_free(ctx);
    gtk_widget_grab_focus(chat_entry);
}

static void on_clear_clicked(GtkWidget *w, gpointer d) {
    (void)w; (void)d;
    g_list_free_full(chat_history, chat_message_free);
    chat_history = NULL;
    history_delete_file();
    render_chat();
}

static void on_settings_clicked(GtkWidget *btn, gpointer d) {
    (void)d;
    GtkWidget *p = gtk_widget_get_toplevel(btn);
    ai_settings_show_dialog(p);
}

static void update_model_combo(void) {
    gchar *cur = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(model_combo));
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(model_combo));
    GList *m = ai_settings_get_models();
    gint act = 0, idx = 0;
    for (GList *i = m; i; i = i->next, idx++) {
        ModelInfo *info = (ModelInfo*)i->data;
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(model_combo), info->name);
        if (cur && g_strcmp0(info->name, cur) == 0) act = idx;
    }
    if (m) gtk_combo_box_set_active(GTK_COMBO_BOX(model_combo), act);
    g_free(cur);
}
static void on_settings_changed(gpointer d) { (void)d; update_model_combo(); }
static void on_model_combo_changed(GtkComboBox *cb, gpointer d) {
    (void)d;
    gchar *m = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(cb));
    if (m) { ai_settings_set_last_model(m); g_free(m); }
}

static void history_display_in_chat(GList *h) {
    for (GList *i = h; i; i = i->next) {
        ChatMessage *m = (ChatMessage*)i->data;
        const gchar *s;
        if (g_strcmp0(m->role, "user") == 0) s = "You";
        else if (g_strcmp0(m->role, "assistant") == 0) s = "AI";
        else s = m->role;
        append_to_chat(s, m->content);
    }
}

/* -----------------------------------------------------------
 *  Init
 * ----------------------------------------------------------- */
static gboolean ai_chat_init(GeanyPlugin *plugin, gpointer pdata) {
    (void)pdata;
    geany_plugin = plugin;
    geany_data = plugin->geany_data;
    ai_settings_init(plugin);
    curl_global_init(CURL_GLOBAL_DEFAULT);

    main_vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_container_set_border_width(GTK_CONTAINER(main_vbox), 5);

    /* Top bar */
    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_box_pack_start(GTK_BOX(main_vbox), top, FALSE, FALSE, 2);
    GtkWidget *ml = gtk_label_new("Model:");
    gtk_box_pack_start(GTK_BOX(top), ml, FALSE, FALSE, 2);

    model_combo = gtk_combo_box_text_new();
    GList *models = ai_settings_get_models();
    const gchar *last = ai_settings_get_last_model();
    gint act = 0, idx = 0;
    for (GList *i = models; i; i = i->next, idx++) {
        ModelInfo *info = (ModelInfo*)i->data;
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(model_combo), info->name);
        if (last && g_strcmp0(info->name, last) == 0) act = idx;
    }
    if (models) gtk_combo_box_set_active(GTK_COMBO_BOX(model_combo), act);
    g_signal_connect(model_combo, "changed", G_CALLBACK(on_model_combo_changed), NULL);
    gtk_box_pack_start(GTK_BOX(top), model_combo, TRUE, TRUE, 2);

    GtkWidget *cb = gtk_button_new_from_icon_name("edit-clear", GTK_ICON_SIZE_BUTTON);
    gtk_button_set_relief(GTK_BUTTON(cb), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(cb, "Clear chat");
    g_signal_connect(cb, "clicked", G_CALLBACK(on_clear_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(top), cb, FALSE, FALSE, 2);

    GtkWidget *sb = gtk_button_new_from_icon_name("preferences-system", GTK_ICON_SIZE_BUTTON);
    gtk_button_set_relief(GTK_BUTTON(sb), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(sb, "Settings");
    g_signal_connect(sb, "clicked", G_CALLBACK(on_settings_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(top), sb, FALSE, FALSE, 2);

    /* WebView */
    webview = webkit_web_view_new();
    gtk_widget_set_vexpand(webview, TRUE);
    WebKitSettings *ws = webkit_web_view_get_settings(WEBKIT_WEB_VIEW(webview));
    webkit_settings_set_enable_javascript(ws, TRUE);
    webkit_settings_set_javascript_can_access_clipboard(ws, TRUE);
    webkit_settings_set_hardware_acceleration_policy(ws,
        WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
    gtk_box_pack_start(GTK_BOX(main_vbox), webview, TRUE, TRUE, 2);

    /* Load history */
    GList *saved = history_load();
    if (saved) { chat_history = saved; }

    if (!saved) {
        history_push("system",
            "AI Chat plugin (WebView) loaded.\n"
            "Press Enter to send, Shift+Enter for newline.\n"
            "Code blocks with syntax highlighting. Click Copy to copy.");
    }

    /* Delay the first render by one GTK idle cycle (g_idle_add),
       so WebView has real dimensions from GtkNotebook
       before loading HTML. Prevents rendering artifacts on ARM64. */
    g_idle_add(render_chat_idle, NULL);

    /* Bottom bar */
    GtkWidget *bh = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_box_pack_start(GTK_BOX(main_vbox), bh, FALSE, FALSE, 2);

    GtkWidget *es = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(es), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_widget_set_hexpand(es, TRUE);
    gtk_widget_set_size_request(es, -1, 80);

    chat_entry = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(chat_entry), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(chat_entry), FALSE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(chat_entry), 4);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(chat_entry), 2);
    g_signal_connect(chat_entry, "key-press-event", G_CALLBACK(on_entry_key_press), NULL);
    gtk_container_add(GTK_CONTAINER(es), chat_entry);
    gtk_box_pack_start(GTK_BOX(bh), es, TRUE, TRUE, 2);

    GtkWidget *bv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_widget_set_valign(bv, GTK_ALIGN_END);
    gtk_box_pack_start(GTK_BOX(bh), bv, FALSE, FALSE, 2);

    send_btn = gtk_button_new_from_icon_name("mail-send", GTK_ICON_SIZE_BUTTON);
    gtk_button_set_relief(GTK_BUTTON(send_btn), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(send_btn, "Send (Enter)");
    plugin_signal_connect(plugin, G_OBJECT(send_btn), "clicked", FALSE, G_CALLBACK(on_send_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(bv), send_btn, FALSE, FALSE, 2);

    context_btn = gtk_button_new_from_icon_name("insert-text", GTK_ICON_SIZE_BUTTON);
    gtk_button_set_relief(GTK_BUTTON(context_btn), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(context_btn, "Insert code as context");
    plugin_signal_connect(plugin, G_OBJECT(context_btn), "clicked", FALSE, G_CALLBACK(on_context_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(bv), context_btn, FALSE, FALSE, 2);

    status_label = gtk_label_new("Ready");
    gtk_widget_set_halign(status_label, GTK_ALIGN_START);
    gtk_widget_set_name(status_label, "ai-status-ready");
    gtk_box_pack_start(GTK_BOX(main_vbox), status_label, FALSE, FALSE, 0);
    /* Apply colour CSS for status label */
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css,
        "#ai-status-ready { color: #7ecb8e; font-weight: bold; }\n"
        "#ai-status-wait  { color: #e6db74; font-weight: bold; }\n"
        "#ai-status-ok    { color: #a6e22e; font-weight: bold; }\n"
        "#ai-status-err   { color: #f92672; font-weight: bold; }\n",
        -1, NULL);
    gtk_style_context_add_provider(gtk_widget_get_style_context(status_label),
        GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkWidget *tab_label = gtk_label_new("AI Chat");
    gtk_widget_show_all(main_vbox);
    gtk_notebook_append_page(GTK_NOTEBOOK(geany_data->main_widgets->sidebar_notebook), main_vbox, tab_label);
    gtk_widget_show_all(geany_data->main_widgets->sidebar_notebook);

    ai_settings_set_changed_callback(on_settings_changed, NULL);


    return TRUE;
}

/* -----------------------------------------------------------
 *  Cleanup
 * ----------------------------------------------------------- */
static void ai_chat_cleanup(GeanyPlugin *plugin, gpointer pdata) {
    (void)plugin; (void)pdata;
    if (status_timer) g_source_remove(status_timer);
    if (main_vbox && GTK_IS_WIDGET(main_vbox)) {
        gint p = gtk_notebook_page_num(GTK_NOTEBOOK(geany_data->main_widgets->sidebar_notebook), main_vbox);
        if (p >= 0) gtk_notebook_remove_page(GTK_NOTEBOOK(geany_data->main_widgets->sidebar_notebook), p);
    }
    g_list_free_full(chat_history, chat_message_free);
    chat_history = NULL;
    ai_settings_cleanup();
    curl_global_cleanup();
}

/* -----------------------------------------------------------
 *  Entry
 * ----------------------------------------------------------- */
G_MODULE_EXPORT
void geany_load_module(GeanyPlugin *plugin) {
    plugin->info->name = "AI Chat Assistant";
    plugin->info->description = "Chat panel for local AI models (WebView + highlight.js)";
    plugin->info->version = "3.0";
    plugin->info->author = "Windik";
    plugin->funcs->init = ai_chat_init;
    plugin->funcs->cleanup = ai_chat_cleanup;
    GEANY_PLUGIN_REGISTER(plugin, 247);
}