# cBot
Terminal chatbot written in C for running inference on models available through OpenRouter using your API key.

<img width="1124" height="864" alt="cBot-screenshot" src="https://github.com/user-attachments/assets/ab1414de-6484-4249-94cc-a06310aaf8a5" />

cBot is a single-file streaming terminal chatbot in C for the [OpenRouter](https://openrouter.ai/) Chat Completions API, with built-in web search, academic paper scoping, a custom raw-mode line editor, and conversation persistence.

Its only external dependencies are **libcurl** and **libcjson** (no readline required).

## Features
- **Streaming SSE responses** with live status bar (model, search mode, reasoning effort, chat name, token counts, cost, and tok/s).
- **Web search** (`/search off | auto | always`) and academic **paper scoping** (`/scope web | papers` covering 32 scholarly domains including arXiv, PubMed, Nature, IEEE, ACM, and Semantic Scholar).
- **Reasoning / search trace toggle**: press `Ctrl+O` (even while streaming) to show or hide thinking and search citations in dim text.
- **Model switching**: preset shortcuts or any OpenRouter `vendor/model` ID.
- **Custom UTF-8 line editor**: arrow keys, word jumps (`Ctrl+Left/Right` or `Alt+B/F`), `Ctrl+A/E`, `Ctrl+W`, `Ctrl+U`, `Ctrl+K`, `Ctrl+L`, and persistent input history.
- **Save, load, export & download**: atomic JSON saves in `~/.chatbot` (or `$CHAT_DIR`), Markdown/text export, and `/download <url> [file]`.
- **Custom system prompts** via `/system`, `/system edit`, and `/system reset`.

## Dependencies
- `gcc` (or compatible C compiler)
- `pkg-config`
- `libcurl`
- `libcjson`

### Install dependencies

#### Linux
- **Debian / Ubuntu:**
  ```bash
  sudo apt update && sudo apt install -y build-essential pkg-config libcurl4-openssl-dev libcjson-dev
  ```
- **Fedora:**
  ```bash
  sudo dnf install -y gcc pkg-config libcurl-devel cjson-devel
  ```
- **Arch Linux:**
  ```bash
  sudo pacman -S --needed base-devel pkgconf curl cjson
  ```

#### macOS (Homebrew)
```bash
brew install curl cjson pkg-config
```

#### Windows (WSL or MSYS2)
Because `cbot.c` uses POSIX terminal APIs (`termios.h`, `sys/ioctl.h`, `poll.h`), it cannot be compiled directly with native MSVC without a POSIX compatibility layer. Use one of the following:

- **Option 1: WSL (Recommended)**
  Install Windows Subsystem for Linux (Ubuntu), then follow the **Debian / Ubuntu** instructions above. Everything (colors, raw-mode line editor, resize handling, and `~/.bashrc`) works identically to native Linux.

- **Option 2: MSYS2**
  1. Install [MSYS2](https://www.msys2.org/) and open the **MSYS2 MSYS** terminal.
  2. Install the compiler and libraries:
     ```bash
     pacman -S --needed gcc make pkgconf libcurl-devel libcjson-devel
     ```
  3. Build using `make` or `gcc` as shown below.

## Build
Using `make`:
```bash
make
```

Or directly with `gcc` (`pkg-config` is recommended so `cJSON.h` include paths are found automatically):
```bash
gcc -O2 -Wall -Wextra cbot.c -o cBot $(pkg-config --cflags --libs libcurl libcjson)
```

## Setup: OpenRouter API Key (Required)
`cBot` requires an [OpenRouter](https://openrouter.ai/keys) API key stored in the `OPENROUTER_API_KEY` environment variable. Never hardcode your API key in the source code.

### Temporary (current terminal session only)
- **Linux / macOS / WSL / MSYS2:**
  ```bash
  export OPENROUTER_API_KEY="your-api-key-here"
  ```
- **Windows PowerShell:**
  ```powershell
  $env:OPENROUTER_API_KEY="your-api-key-here"
  ```

### Permanent (recommended: save in `~/.bashrc`)
On Linux, WSL, or MSYS2 using Bash:
1. Open `~/.bashrc` in a text editor (or append directly):
   ```bash
   echo 'export OPENROUTER_API_KEY="your-api-key-here"' >> ~/.bashrc
   ```
2. Reload your shell configuration:
   ```bash
   source ~/.bashrc
   ```
3. Verify it is set (without printing the full key in shared terminals):
   ```bash
   test -n "$OPENROUTER_API_KEY" && echo "OK" || echo "NOT SET"
   ```

*(If you use Zsh on macOS or Linux, use `~/.zshrc` instead of `~/.bashrc`.)*

## Usage
Run the chatbot:
```bash
./cBot
```

You can also pass a model ID on startup:
```bash
./cBot openai/gpt-6-luna
```

### Environment Variables
| Variable | Required | Description |
| :--- | :---: | :--- |
| `OPENROUTER_API_KEY` | Yes | Your OpenRouter API key. |
| `OPENROUTER_BASE_URL` | No | Override the API base URL (default: `https://openrouter.ai/api/v1`) for proxies or compatible servers. |
| `CHAT_DIR` | No | Directory for saved chats and history (default: `~/.chatbot`). |
| `CHAT_NO_HISTORY` | No | Set to disable persistent input history. |
| `SSL_CERT_FILE` | No | Custom CA certificate bundle path for `libcurl`. |

## Commands
| Command | Description |
| :--- | :--- |
| `/help`, `/?` | Show help and keybindings |
| `/search [off\|auto\|always]` | Control web search |
| `/scope [web\|papers]` | Search the full web or only academic sites |
| `/model [name\|#]` | List presets or switch OpenRouter model |
| `/effort [minimal\|low\|medium\|high\|off]` | Set reasoning effort |
| `/system [text\|edit\|reset]` | View, replace, edit, or reset the system prompt |
| `/save [name]` | Save the current conversation |
| `/load [name\|#]` | List or load a saved conversation |
| `/export [md\|txt] [file]` | Export transcript to Markdown or plain text |
| `/download <url> [file]` | Download a file to the current directory |
| `/clear` | Clear screen and conversation context |
| `/exit`, `/quit` | Exit the chatbot |

## Keybindings
- `Ctrl+O` — toggle thinking and web search details (works while streaming)
- `Ctrl+C` — stop the current reply or cancel the current line
- `Ctrl+D` — exit on an empty line
- `Up` / `Down` — navigate input history
- `Left` / `Right`, `Home` / `End` (`Ctrl+A` / `Ctrl+E`), `Ctrl+Left` / `Ctrl+Right` — move cursor
- `Ctrl+W`, `Ctrl+U`, `Ctrl+K` — delete previous word / to start / to end
- `Ctrl+L` — redraw screen

## Acknowledgments
Built and iterated with assistance from Claude (Opus 5.5 / 5.6) via Claude.ai, then compiled, reviewed, and tested locally.

## License
[MIT](LICENSE)

The MIT license applies to this repository's source code only; usage of the OpenRouter API and any models accessed through it is subject to OpenRouter's and the respective providers' terms.
…/ChatProj/GitRelease ❯ vim readme.md 

…/ChatProj/GitRelease ❯ vim readme.md 

…/ChatProj/GitRelease ❯ cat readme.md 
# cBot (`v1.0.0`)

A single-file streaming terminal chatbot in C for the [OpenRouter](https://openrouter.ai/) Chat Completions API, with built-in web search, academic paper scoping, a custom raw-mode line editor, and conversation persistence.

Its only external dependencies are **libcurl** and **libcjson** (no readline required).

## Features
- **Streaming SSE responses** with live status bar (model, search mode, reasoning effort, chat name, token counts, cost, and tok/s).
- **Web search** (`/search off | auto | always`) and academic **paper scoping** (`/scope web | papers` covering 32 scholarly domains including arXiv, PubMed, Nature, IEEE, ACM, and Semantic Scholar).
- **Reasoning / search trace toggle**: press `Ctrl+O` (even while streaming) to show or hide thinking and search citations in dim text.
- **Model switching**: preset shortcuts or any OpenRouter `vendor/model` ID.
- **Custom UTF-8 line editor**: arrow keys, word jumps (`Ctrl+Left/Right` or `Alt+B/F`), `Ctrl+A/E`, `Ctrl+W`, `Ctrl+U`, `Ctrl+K`, `Ctrl+L`, and persistent input history.
- **Save, load, export & download**: atomic JSON saves in `~/.chatbot` (or `$CHAT_DIR`), Markdown/text export, and `/download <url> [file]`.
- **Custom system prompts** via `/system`, `/system edit`, and `/system reset`.

## Dependencies
- `gcc` (or compatible C compiler)
- `pkg-config`
- `libcurl`
- `libcjson`

### Install dependencies

#### Linux
- **Debian / Ubuntu:**
  ```bash
  sudo apt update && sudo apt install -y build-essential pkg-config libcurl4-openssl-dev libcjson-dev
  ```
- **Fedora:**
  ```bash
  sudo dnf install -y gcc pkg-config libcurl-devel cjson-devel
  ```
- **Arch Linux:**
  ```bash
  sudo pacman -S --needed base-devel pkgconf curl cjson
  ```

#### macOS (Homebrew)
```bash
brew install curl cjson pkg-config
```

#### Windows (WSL or MSYS2)
Because `cbot.c` uses POSIX terminal APIs (`termios.h`, `sys/ioctl.h`, `poll.h`), it cannot be compiled directly with native MSVC without a POSIX compatibility layer. Use one of the following:

- **Option 1: WSL (Recommended)**
  Install Windows Subsystem for Linux (Ubuntu), then follow the **Debian / Ubuntu** instructions above. Everything (colors, raw-mode line editor, resize handling, and `~/.bashrc`) works identically to native Linux.

- **Option 2: MSYS2**
  1. Install [MSYS2](https://www.msys2.org/) and open the **MSYS2 MSYS** terminal.
  2. Install the compiler and libraries:
     ```bash
     pacman -S --needed gcc make pkgconf libcurl-devel libcjson-devel
     ```
  3. Build using `make` or `gcc` as shown below.

## Build
Using `make`:
```bash
make
```

Or directly with `gcc` (`pkg-config` is recommended so `cJSON.h` include paths are found automatically):
```bash
gcc -O2 -Wall -Wextra cbot.c -o cBot $(pkg-config --cflags --libs libcurl libcjson)
```

## Setup: OpenRouter API Key (Required)
`cBot` requires an [OpenRouter](https://openrouter.ai/keys) API key stored in the `OPENROUTER_API_KEY` environment variable. Never hardcode your API key in the source code.

### Temporary (current terminal session only)
- **Linux / macOS / WSL / MSYS2:**
  ```bash
  export OPENROUTER_API_KEY="your-api-key-here"
  ```
- **Windows PowerShell:**
  ```powershell
  $env:OPENROUTER_API_KEY="your-api-key-here"
  ```

### Permanent (recommended: save in `~/.bashrc`)
On Linux, WSL, or MSYS2 using Bash:
1. Open `~/.bashrc` in a text editor (or append directly):
   ```bash
   echo 'export OPENROUTER_API_KEY="your-api-key-here"' >> ~/.bashrc
   ```
2. Reload your shell configuration:
   ```bash
   source ~/.bashrc
   ```
3. Verify it is set (without printing the full key in shared terminals):
   ```bash
   test -n "$OPENROUTER_API_KEY" && echo "OK" || echo "NOT SET"
   ```

*(If you use Zsh on macOS or Linux, use `~/.zshrc` instead of `~/.bashrc`.)*

## Usage
Run the chatbot:
```bash
./cBot
```

You can also pass a model ID on startup:
```bash
./cBot openai/gpt-6-luna
```

### Environment Variables
| Variable | Required | Description |
| :--- | :---: | :--- |
| `OPENROUTER_API_KEY` | Yes | Your OpenRouter API key. |
| `OPENROUTER_BASE_URL` | No | Override the API base URL (default: `https://openrouter.ai/api/v1`) for proxies or compatible servers. |
| `CHAT_DIR` | No | Directory for saved chats and history (default: `~/.chatbot`). |
| `CHAT_NO_HISTORY` | No | Set to disable persistent input history. |
| `SSL_CERT_FILE` | No | Custom CA certificate bundle path for `libcurl`. |

## Commands
| Command | Description |
| :--- | :--- |
| `/help`, `/?` | Show help and keybindings |
| `/search [off\|auto\|always]` | Control web search |
| `/scope [web\|papers]` | Search the full web or only academic sites |
| `/model [name\|#]` | List presets or switch OpenRouter model |
| `/effort [minimal\|low\|medium\|high\|off]` | Set reasoning effort |
| `/system [text\|edit\|reset]` | View, replace, edit, or reset the system prompt |
| `/save [name]` | Save the current conversation |
| `/load [name\|#]` | List or load a saved conversation |
| `/export [md\|txt] [file]` | Export transcript to Markdown or plain text |
| `/download <url> [file]` | Download a file to the current directory |
| `/clear` | Clear screen and conversation context |
| `/exit`, `/quit` | Exit the chatbot |

## Keybindings
- `Ctrl+O` — toggle thinking and web search details (works while streaming)
- `Ctrl+C` — stop the current reply or cancel the current line
- `Ctrl+D` — exit on an empty line
- `Up` / `Down` — navigate input history
- `Left` / `Right`, `Home` / `End` (`Ctrl+A` / `Ctrl+E`), `Ctrl+Left` / `Ctrl+Right` — move cursor
- `Ctrl+W`, `Ctrl+U`, `Ctrl+K` — delete previous word / to start / to end
- `Ctrl+L` — redraw screen

## Use of AI Declaration
This software is developed with strong assistance from Anthropic Opus 5.5 with human leading the ideas and testing. 

## License
[MIT](LICENSE)

The MIT license applies to this repository's source code only; usage of the OpenRouter API and any models accessed through it is subject to OpenRouter's and the respective providers' terms.

…/ChatProj/GitRelease ❯ vim readme.md 

…/ChatProj/GitRelease ❯ ls
Permissions Size User    Date Modified Name
.rwxr-xr-x   87k antonio 27 Dec 12:57  󰡯 cBot
.rw-r--r--   96k antonio 27 Dec 12:49   cbot.c
.rw-r--r--  1.1k antonio 27 Dec 12:53   LICENSE
.rw-r--r--   410 antonio 27 Dec 12:52   Makefile
.rw-r--r--  6.1k antonio 27 Dec 22:51   readme.md

…/ChatProj/GitRelease ❯ vim LICENSE 

…/ChatProj/GitRelease ❯ cat readme.md 
# cBot (`v1.0.0`)

A single-file streaming terminal chatbot in C for the [OpenRouter](https://openrouter.ai/) Chat Completions API, with built-in web search, academic paper scoping, a custom raw-mode line editor, and conversation persistence.

Its only external dependencies are **libcurl** and **libcjson** (no readline required).

## Features
- **Streaming SSE responses** with live status bar (model, search mode, reasoning effort, chat name, token counts, cost, and tok/s).
- **Web search** (`/search off | auto | always`) and academic **paper scoping** (`/scope web | papers` covering 32 scholarly domains including arXiv, PubMed, Nature, IEEE, ACM, and Semantic Scholar).
- **Reasoning / search trace toggle**: press `Ctrl+O` (even while streaming) to show or hide thinking and search citations in dim text.
- **Model switching**: preset shortcuts or any OpenRouter `vendor/model` ID.
- **Custom UTF-8 line editor**: arrow keys, word jumps (`Ctrl+Left/Right` or `Alt+B/F`), `Ctrl+A/E`, `Ctrl+W`, `Ctrl+U`, `Ctrl+K`, `Ctrl+L`, and persistent input history.
- **Save, load, export & download**: atomic JSON saves in `~/.chatbot` (or `$CHAT_DIR`), Markdown/text export, and `/download <url> [file]`.
- **Custom system prompts** via `/system`, `/system edit`, and `/system reset`.

## Dependencies
- `gcc` (or compatible C compiler)
- `pkg-config`
- `libcurl`
- `libcjson`

### Install dependencies

#### Linux
- **Debian / Ubuntu:**
  ```bash
  sudo apt update && sudo apt install -y build-essential pkg-config libcurl4-openssl-dev libcjson-dev
  ```
- **Fedora:**
  ```bash
  sudo dnf install -y gcc pkg-config libcurl-devel cjson-devel
  ```
- **Arch Linux:**
  ```bash
  sudo pacman -S --needed base-devel pkgconf curl cjson
  ```

#### macOS (Homebrew)
```bash
brew install curl cjson pkg-config
```

#### Windows (WSL or MSYS2)
Because `cbot.c` uses POSIX terminal APIs (`termios.h`, `sys/ioctl.h`, `poll.h`), it cannot be compiled directly with native MSVC without a POSIX compatibility layer. Use one of the following:

- **Option 1: WSL (Recommended)**
  Install Windows Subsystem for Linux (Ubuntu), then follow the **Debian / Ubuntu** instructions above. Everything (colors, raw-mode line editor, resize handling, and `~/.bashrc`) works identically to native Linux.

- **Option 2: MSYS2**
  1. Install [MSYS2](https://www.msys2.org/) and open the **MSYS2 MSYS** terminal.
  2. Install the compiler and libraries:
     ```bash
     pacman -S --needed gcc make pkgconf libcurl-devel libcjson-devel
     ```
  3. Build using `make` or `gcc` as shown below.

## Build
Using `make`:
```bash
make
```

Or directly with `gcc` (`pkg-config` is recommended so `cJSON.h` include paths are found automatically):
```bash
gcc -O2 -Wall -Wextra cbot.c -o cBot $(pkg-config --cflags --libs libcurl libcjson)
```

## Setup: OpenRouter API Key (Required)
`cBot` requires an [OpenRouter](https://openrouter.ai/keys) API key stored in the `OPENROUTER_API_KEY` environment variable. Never hardcode your API key in the source code.

### Temporary (current terminal session only)
- **Linux / macOS / WSL / MSYS2:**
  ```bash
  export OPENROUTER_API_KEY="your-api-key-here"
  ```
- **Windows PowerShell:**
  ```powershell
  $env:OPENROUTER_API_KEY="your-api-key-here"
  ```

### Permanent (recommended: save in `~/.bashrc`)
On Linux, WSL, or MSYS2 using Bash:
1. Open `~/.bashrc` in a text editor (or append directly):
   ```bash
   echo 'export OPENROUTER_API_KEY="your-api-key-here"' >> ~/.bashrc
   ```
2. Reload your shell configuration:
   ```bash
   source ~/.bashrc
   ```
3. Verify it is set (without printing the full key in shared terminals):
   ```bash
   test -n "$OPENROUTER_API_KEY" && echo "OK" || echo "NOT SET"
   ```

*(If you use Zsh on macOS or Linux, use `~/.zshrc` instead of `~/.bashrc`.)*

## Usage
Run the chatbot:
```bash
./cBot
```

You can also pass a model ID on startup:
```bash
./cBot openai/gpt-6-luna
```

### Environment Variables
| Variable | Required | Description |
| :--- | :---: | :--- |
| `OPENROUTER_API_KEY` | Yes | Your OpenRouter API key. |
| `OPENROUTER_BASE_URL` | No | Override the API base URL (default: `https://openrouter.ai/api/v1`) for proxies or compatible servers. |
| `CHAT_DIR` | No | Directory for saved chats and history (default: `~/.chatbot`). |
| `CHAT_NO_HISTORY` | No | Set to disable persistent input history. |
| `SSL_CERT_FILE` | No | Custom CA certificate bundle path for `libcurl`. |

## Commands
| Command | Description |
| :--- | :--- |
| `/help`, `/?` | Show help and keybindings |
| `/search [off\|auto\|always]` | Control web search |
| `/scope [web\|papers]` | Search the full web or only academic sites |
| `/model [name\|#]` | List presets or switch OpenRouter model |
| `/effort [minimal\|low\|medium\|high\|off]` | Set reasoning effort |
| `/system [text\|edit\|reset]` | View, replace, edit, or reset the system prompt |
| `/save [name]` | Save the current conversation |
| `/load [name\|#]` | List or load a saved conversation |
| `/export [md\|txt] [file]` | Export transcript to Markdown or plain text |
| `/download <url> [file]` | Download a file to the current directory |
| `/clear` | Clear screen and conversation context |
| `/exit`, `/quit` | Exit the chatbot |

## Keybindings
- `Ctrl+O` — toggle thinking and web search details (works while streaming)
- `Ctrl+C` — stop the current reply or cancel the current line
- `Ctrl+D` — exit on an empty line
- `Up` / `Down` — navigate input history
- `Left` / `Right`, `Home` / `End` (`Ctrl+A` / `Ctrl+E`), `Ctrl+Left` / `Ctrl+Right` — move cursor
- `Ctrl+W`, `Ctrl+U`, `Ctrl+K` — delete previous word / to start / to end
- `Ctrl+L` — redraw screen

## Use of AI Declaration
This software was developed with significant assistance from Anthropic Opus 5.5, with the human developer leading the architecture, ideas, and testing.

## License
[MIT](LICENSE)

The MIT license applies to this repository's source code only; usage of the OpenRouter API and any models accessed through it is subject to OpenRouter's and the respective providers' terms.
