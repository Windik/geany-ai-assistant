# Geany AI Assistant

[![License: GPL v3](https://img.shields.io/badge/License-GPL%20v3-blue.svg)](LICENSE)
![Geany Plugin](https://img.shields.io/badge/Geany-Plugin-blue)

A sleek, native AI chat panel for the [Geany](https://www.geany.org/) editor.  
Connect to local AI models (Ollama, llama.cpp, or any OpenAI-compatible API) directly from your IDE sidebar.

**Built with:** C, GTK3, WebKit2GTK, libcurl, json-glib, highlight.js

---

## Features

- **🤖 Local AI models** — connect to Ollama, llama.cpp, or any OpenAI-compatible API
- **💬 Chat panel** — native sidebar UI with Enter-to-send workflow
- **📝 Markdown rendering** — headings, bold, inline code, fenced code blocks
- **✨ Syntax highlighting** — fenced code blocks automatically highlighted via [highlight.js](https://highlightjs.org/)
- **📋 One-click copy** — every code block has a "Copy" button
- **📜 Chat history** — persisted to disk (`~/.config/geany/plugins/ai_chat/history.json`), survives restarts
- **📎 Context injection** — insert current file or selection as context for the AI
- **🧩 Multiple model support** — add any number of models with custom names and API endpoints
- **🎨 Themed UI** — dark theme matching Geany's sidebar, with coloured status indicators
- **📊 Request logging** — raw API responses saved to `raw_responses.log` for debugging

---

## Requirements

- **Geany** ≥ 1.38 (tested with 2.x)
- **GTK+ 3.0**
- **libcurl**
- **json-glib 1.0**
- **WebKit2GTK 4.1**
- A running instance of **Ollama** (or any OpenAI-compatible API server)

### Install dependencies (Debian / Ubuntu / Raspberry Pi OS)

```bash
sudo apt install geany libgtk-3-dev libcurl4-openssl-dev \
                 libjson-glib-dev libwebkit2gtk-4.1-dev
```

### Install dependencies (Arch Linux)

```bash
sudo pacman -S geany gtk3 curl json-glib webkit2gtk
```

---

## Build & Install

```bash
# Clone the repository
git clone https://github.com/Windik/geany-ai-assistant.git
cd geany-ai-assistant

# Generate embedded resources (highlight.js, CSS)
python3 gen_resources.py

# Build the plugin
make

# Install to Geany's plugin directory
make install
```

**Restart Geany** (or reload plugins via *Tools → Plugin Manager*), then enable **AI Chat Assistant** in the plugin list.

---

## Configuration

### Adding models

1. Open the plugin settings: click the ⚙️ gear icon in the top-right of the chat panel
2. Enter a **Model name** (e.g. `deepseek-coder:33b`) and its **API URL**
3. Click **Add**, then **Save**

**Default models** (if no config file exists):

| Model | Port |
|-------|------|
| `deepseek-coder:33b` | 11434 |
| `mentor-deepseek-33b:latest` | 11434 |
| `mentor-llama3-70b:latest` | 11434 |
| `deepseek-coder:6.7b` | 11435 |

Config file: `~/.config/geany/plugins/ai_chat/ai_chat.conf`

### Supported API formats

The plugin sends requests in OpenAI Chat Completions format and parses the standard response.  
This works out of the box with:

- [Ollama](https://ollama.ai/) — `http://localhost:11434/api/chat`
- [llama.cpp](https://github.com/ggerganov/llama.cpp) server
- Any OpenAI-compatible proxy or endpoint

---

## Usage

| Action | Shortcut |
|--------|----------|
| Focus chat input | Click the entry box |
| Send message | `Enter` |
| Newline in message | `Shift` + `Enter` |
| Insert file/selection as context | Click 📎 **Context** button |
| Clear chat history | Click 🗑️ **Clear** button |
| Open settings | Click ⚙️ **Settings** button |
| Copy code block | Click **Copy** on any code block |

---

## Project structure

```
.
├── ai_chat.c               # Main plugin: UI, HTTP requests, Markdown rendering
├── ai_settings.c           # Settings: load/save config, dialog window
├── ai_settings.h           # Settings header: ModelInfo, API declarations
├── gen_resources.py        # Script to embed highlight.js + CSS as C headers
├── Makefile                # Build system
├── resources.h             # Generated: embedded resources (auto-created)
├── html_bundle/
│   ├── highlight.min.js         # highlight.js library
│   └── atom-one-dark.min.css    # Syntax highlighting theme
└── .gitignore
```

### Key technical details

- **Thread-safe HTTP:** API calls run in a separate `GThread` so the UI never blocks
- **No timeout for slow models:** response wait time is unlimited (`CURLOPT_TIMEOUT = 0L`); only connection timeout is set (10 seconds)
- **History persistence:** chat is saved as JSON to `~/.config/geany/plugins/ai_chat/history.json`
- **Auto-prune:** chat history is limited to 20 messages (oldest are dropped)

---

## Troubleshooting

| Problem | Cause / Fix |
|---------|-------------|
| `CURL: couldn't connect to host` | Ollama not running. Start it: `ollama serve` |
| No models in dropdown | Add models in Settings (⚙️) |
| Chat history lost after restart | History file is at `~/.config/geany/plugins/ai_chat/history.json` |
| Blank WebView | Ensure WebKit2GTK 4.1 is installed |
| Plugins not showing after install | Restart Geany entirely |

---

## License

This project is licensed under the GNU General Public License v3.0.

---

## Credits

- [Windik](https://github.com/Windik) — author
- [highlight.js](https://highlightjs.org/) — syntax highlighting library
- Built with the [Geany Plugin API](https://www.geany.org/api/)