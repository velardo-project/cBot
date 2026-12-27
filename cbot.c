#define CBOT_NAME "cBot"
#define CBOT_VERSION "1.0.0"

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <errno.h>
#include <time.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <poll.h>
#include <termios.h>
#include <curl/curl.h>
#include <cJSON.h>

/* Uses the OpenRouter Chat Completions API (https://openrouter.ai/docs), so any model that
 * OpenRouter serves can be chosen with /model (ids look like "vendor/model").
 * Set OPENROUTER_API_KEY. OPENROUTER_BASE_URL overrides the endpoint (proxy / compatible server). */
#define DEFAULT_BASE_URL "https://openrouter.ai/api/v1"
#define DEFAULT_MODEL    "deepseek/deepseek-v4.1-flash-1214"
#define DEFAULT_EFFORT   "low"
#define MAX_ERR_BODY     (64 * 1024)
#define MAX_HISTORY_MSGS 20   // non-system messages kept in context
#define MAX_SOURCES      32

/* ------------------------------------------------------------------ */
/*  Terminal colours (disabled automatically when not on a TTY)        */
/* ------------------------------------------------------------------ */
#define RESET  "\033[0m"
#define BOLD   "\033[1m"
#define DIM    "\033[2m"
#define RED    "\033[31m"
#define GREEN  "\033[32m"
#define YELLOW "\033[33m"
#define CYAN   "\033[36m"
#define COL(x) (g_ui ? (x) : "")

// Shortcuts for /model <number>. Any other OpenRouter model id can be typed in full.
static const char *PRESETS[] = {
    "deepseek/deepseek-v4.1-flash-1214", "openai/gpt-6-luna", "openai/gpt-6.1-terra", "openai/gpt-6.2-sol", "anthropic/claude-sonnet-5.5", "anthropic/claude-opus-5.5", "google/gemini-4-neon"
};
#define NPRESETS ((int)(sizeof PRESETS / sizeof PRESETS[0]))

// Used by "/scope papers": web search is restricted to these sites (subdomains included)
static const char *PAPER_DOMAINS[] = {
    "arxiv.org", "openreview.net", "aclanthology.org", "semanticscholar.org",
    "ncbi.nlm.nih.gov", "biorxiv.org", "medrxiv.org", "ssrn.com", "nber.org",
    "nature.com", "science.org", "cell.com", "thelancet.com", "nejm.org",
    "sciencedirect.com", "springer.com", "wiley.com", "plos.org", "mdpi.com",
    "frontiersin.org", "jstor.org", "ieee.org", "acm.org", "aaai.org",
    "neurips.cc", "iclr.cc", "mlr.press", "doi.org", "scholar.google.com",
    "researchgate.net", "academia.edu", "elsevier.com"
};
#define NPAPER_DOMAINS ((int)(sizeof PAPER_DOMAINS / sizeof PAPER_DOMAINS[0]))

/* ------------------------------------------------------------------ */
/*  Global state                                                       */
/* ------------------------------------------------------------------ */
static volatile sig_atomic_t g_interrupted = 0;
static volatile sig_atomic_t g_resized = 0;
static int  g_ui = 0;                   // 1 = fancy terminal UI active
static int  g_rows = 24, g_cols = 80;
static int  g_repaint = 0;               // resized: rebuild the screen at the next prompt
static char g_url[512];
static int  g_show_details = 0;          // Ctrl+O: show thinking and web search results (dim)
static unsigned char g_pending[4096];    // keys typed while a reply streamed, for the next prompt
static size_t g_pend_head, g_pend_len;
static CURLM *g_multi;                   // kept between requests so connections are reused

typedef enum { ST_READY, ST_THINKING, ST_SEARCHING, ST_STREAMING, ST_ERROR, ST_STOPPED } State;
enum { SEARCH_OFF = 0, SEARCH_AUTO = 1, SEARCH_ALWAYS = 2 };
enum { SCOPE_WEB = 0, SCOPE_PAPERS = 1 };

static struct {
    char   model[96];
    char   effort[16];
    State  state;
    int    search_mode, scope;
    int    msgs;                        // non-system messages in context
    int    n_search;                    // searches in the current request
    long   last_in, last_out;
    long   session_total;
    double t_start;                     // current request start
    double last_draw;
    int    spin;
    char   cur_name[64];                // name of the saved/loaded conversation
    int    saved_len;                   // transcript length at the last save/load
} app = { DEFAULT_MODEL, DEFAULT_EFFORT, ST_READY, SEARCH_OFF, SCOPE_WEB,
          0, 0, 0, 0, 0, 0, 0, 0, "", 0 };

// Full conversation, never trimmed. Assistant entries may carry a "sources" array.
// (The trimmed copy that is actually sent to the API lives in main() as "messages".)
static cJSON *g_transcript;
static char   g_cur_cmd[300], g_prev_cmd[300];   // lets destructive commands be confirmed by repeating them

#define MAX_SYS 4000
static char g_sys_default[640];    // built in main() (includes today's date)
static int  g_sys_custom;          // 1 when the user replaced the system prompt
static int  g_use_editor;          // 1 when the interactive line editor is available
static int  g_edit_no_history;     // 1 while editing something that is not a chat message

static int transcript_dirty(void) {
    return g_transcript && cJSON_GetArraySize(g_transcript) != app.saved_len;
}

static void on_sigint(int sig)   { (void)sig; g_interrupted = 1; }
static void on_sigwinch(int sig) { (void)sig; g_resized = 1; }

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

// Effort actually sent, as OpenRouter's unified "reasoning.effort": OpenRouter translates it for
// each provider and ignores it for models without reasoning. OpenAI web search does not work with
// "minimal", so it is raised to "low" while search is on. Returns NULL to omit the parameter.
static const char *effective_effort(void) {
    if (!strcmp(app.effort, "off")) return NULL;
    if (!strcmp(app.effort, "minimal") && app.search_mode != SEARCH_OFF) return "low";
    return app.effort;
}

static int streq(const char *a, const char *b) { return a && b && strcmp(a, b) == 0; }

/* ------------------------------------------------------------------ */
/*  Terminal UI: scroll region + status bar on the last row            */
/* ------------------------------------------------------------------ */
static void ui_query_size(void) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 3 && ws.ws_col > 20) {
        g_rows = ws.ws_row;
        g_cols = ws.ws_col;
    }
}

static void draw_status(void) {
    if (!g_ui) return;
    static const char spin[] = "|/-\\";
    char left[512], right[64], srch[32];
    const char *sgr;
    double el = app.t_start > 0 ? now_s() - app.t_start : 0;
    char sp = spin[app.spin & 3];

    switch (app.state) {
    case ST_THINKING:
        snprintf(right, sizeof right, " %c Thinking... %.0fs ", sp, el);
        sgr = "43;30"; break;
    case ST_SEARCHING:
        snprintf(right, sizeof right, " %c Searching web #%d %.0fs ", sp, app.n_search, el);
        sgr = "44;97"; break;
    case ST_STREAMING:
        snprintf(right, sizeof right, " %c Streaming %.0fs ", sp, el);
        sgr = "46;30"; break;
    case ST_ERROR:
        snprintf(right, sizeof right, " ! Error ");
        sgr = "41;97"; break;
    case ST_STOPPED:
        snprintf(right, sizeof right, " x Stopped ");
        sgr = "45;97"; break;
    default:
        snprintf(right, sizeof right, " * Ready ");
        sgr = "42;30"; break;
    }

    if (app.search_mode == SEARCH_OFF) snprintf(srch, sizeof srch, "off");
    else snprintf(srch, sizeof srch, "%s/%s",
                  app.search_mode == SEARCH_ALWAYS ? "always" : "auto",
                  app.scope == SCOPE_PAPERS ? "papers" : "web");

    const char *eff = effective_effort();
    const char *cn = app.cur_name[0] ? app.cur_name : "unsaved";
    // Most important items first: on a narrow terminal the end of the bar is what gets cut
    snprintf(left, sizeof left,
             " model: %s | search: %s | details: %s | effort: %s%s | chat: %s%s | msgs: %d | tok in/out: %ld/%ld (session %ld) ",
             app.model, srch, g_show_details ? "on" : "off",
             eff ? eff : "off",
             g_sys_custom ? " | system: custom" : "",
             cn, (app.cur_name[0] && transcript_dirty()) ? "*" : "",
             app.msgs, app.last_in, app.last_out, app.session_total);

    int rl = (int)strlen(right), ll = (int)strlen(left);
    if (ll + rl > g_cols) ll = g_cols - rl;
    if (ll < 0) ll = 0;
    int pad = g_cols - ll - rl;
    if (pad < 0) pad = 0;

    // save cursor, jump to last row, draw, restore cursor
    printf("\0337\033[%d;1H\033[48;5;236;97m%.*s%*s\033[0m\033[%sm%s\033[0m\0338",
           g_rows, ll, left, pad, "", sgr, right);
    fflush(stdout);
    app.last_draw = now_s();
}

static void ui_apply_layout(void) {
    if (!g_ui) return;
    printf("\0337\033[1;%dr\0338", g_rows - 1);   // scroll region = all but last row
    draw_status();
}

static void ui_handle_resize(void) {
    g_resized = 0;
    if (!g_ui) return;
    printf("\0337\033[%d;1H\033[2K\0338", g_rows);  // erase old bar row
    ui_query_size();
    ui_apply_layout();
    g_repaint = 1;      // the terminal may have rewrapped old bar/banner copies into the text
}

static void ui_clear_screen(void) {
    if (g_ui) printf("\033[2J\033[H");
    fflush(stdout);
}

/* Terminal modes: normal while replies stream, raw only while a line is being edited */
static struct termios g_orig_tio;
static int g_have_tio = 0;
typedef enum { TM_COOKED, TM_QUIET, TM_RAW } TermMode;

static void term_set(TermMode m) {
    if (!g_have_tio) return;
    struct termios t = g_orig_tio;
    if (m == TM_QUIET) {                // no echo, keys readable at once (Ctrl+O); Ctrl+C still works
        t.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN);   // IEXTEN off: macOS uses Ctrl+O itself
        t.c_cc[VMIN] = 0;
        t.c_cc[VTIME] = 0;
    } else if (m == TM_RAW) {
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
        t.c_iflag &= ~(tcflag_t)(IXON | ICRNL);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
    }
    tcsetattr(STDIN_FILENO, TCSADRAIN, &t);
}

// On SIGTERM/SIGHUP never leave the user's terminal in raw mode
static void on_fatal(int sig) {
    if (g_have_tio) tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_tio);
    if (g_ui) {
        static const char reset[] = "\033[r";
        ssize_t r = write(STDOUT_FILENO, reset, sizeof reset - 1);
        (void)r;
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static void ui_shutdown(void) {
    term_set(TM_COOKED);
    if (!g_ui) return;
    g_ui = 0;
    printf("\0337\033[%d;1H\033[2K\033[r\0338", g_rows);  // wipe bar, reset region
    fflush(stdout);
}

static void print_banner(void) {
    printf("%s %s v%s - C Streaming Chatbot (OpenRouter) with web search %s\n", COL(BOLD CYAN), CBOT_NAME, CBOT_VERSION, COL(RESET));
    printf("%s Type /help for commands. Ctrl+O shows thinking/searches, Ctrl+C stops a reply, Ctrl+D exits.%s\n\n",
           COL(DIM), COL(RESET));
}

static void print_help(void) {
    printf("\n%sCommands%s\n", COL(BOLD), COL(RESET));
    printf("  %s/help%s              Show this help\n", COL(CYAN), COL(RESET));
    printf("  %s/search%s [mode]     Web search: auto (model decides), always, or off\n", COL(CYAN), COL(RESET));
    printf("  %s/download%s <url> [file]   Download a file to the current folder\n", COL(CYAN), COL(RESET));
    printf("  %s/scope%s [web|papers] Search the whole web, or only academic sites\n", COL(CYAN), COL(RESET));
    printf("                     (arXiv, PubMed, Nature, IEEE, ACM, Semantic Scholar...)\n");
    printf("  %s/model%s [name|#]    Show presets, or switch to a preset number / any OpenRouter model id\n", COL(CYAN), COL(RESET));
    printf("  %s/effort%s [level]    Reasoning effort (where the model supports it): minimal, low, medium, high, off\n", COL(CYAN), COL(RESET));
    printf("  %s/system%s [text]     Show or replace the system prompt (it is kept by /clear and /save)\n"
           "                     /system edit  edits it in place;  /system reset  restores the default\n", COL(CYAN), COL(RESET));
    printf("  %s/save%s [name]       Save this conversation (to ~/.chatbot, or $CHAT_DIR)\n", COL(CYAN), COL(RESET));
    printf("  %s/load%s [name|#]     List saved conversations, or load one and continue it\n", COL(CYAN), COL(RESET));
    printf("  %s/export%s [md|txt] [file]  Write a readable transcript to the current folder\n", COL(CYAN), COL(RESET));
    printf("  %s/clear%s             Clear the screen and the conversation context\n", COL(CYAN), COL(RESET));
    printf("  %s/exit%s, %s/quit%s       Leave the chat\n\n", COL(CYAN), COL(RESET), COL(CYAN), COL(RESET));
    printf("%sKeys while typing: Up/Down = earlier/later messages, Left/Right = move cursor,\n"
           "  Home/End or Ctrl+A/Ctrl+E = start/end, Ctrl+Left/Right = by word,\n"
           "  Ctrl+W = delete word, Ctrl+U / Ctrl+K = delete to start / end, Ctrl+L = redraw.\n"
           "Ctrl+O shows or hides (in dim text) the model's thinking and web search results,\n"
           "also while a reply is streaming.\n"
           "Ctrl+C stops a reply (or cancels the line you are typing), Ctrl+D exits.%s\n\n", COL(DIM), COL(RESET));
}

/* ------------------------------------------------------------------ */
/*  Buffers, sanitising helpers                                        */
/* ------------------------------------------------------------------ */
typedef struct { char *p; size_t len, cap; } Buf;
typedef struct { char *url; char *title; } Source;
typedef struct { long prompt, completion, reasoning, total; double cost; } Usage;

typedef struct {
    CURL  *curl;
    Buf    sse, reply, err;
    long   status;
    Usage  usage;
    int    has_usage;
    double t_start, ttft;
    int    got_first, stream_error, incomplete;
    int    label_printed;
    char   last_char;
    int    n_search;
    Source src[MAX_SOURCES];
    int    nsrc;
    Buf    trace;                       // thinking + search results of this reply
    size_t trace_shown;                 // how much of it is already on screen
    int    trace_kind, in_trace;        // last section added; dim block is being printed
    int    got_reasoning, reasoning_index;
} StreamState;

static int buf_append(Buf *b, const char *src, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->len + n + 1) cap *= 2;
        char *g = realloc(b->p, cap);
        if (!g) return 0;
        b->p = g;
        b->cap = cap;
    }
    memcpy(b->p + b->len, src, n);
    b->len += n;
    b->p[b->len] = '\0';
    return 1;
}

static long json_long(const cJSON *obj, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(v) ? (long)v->valuedouble : 0;
}

static const char *jstr(const cJSON *obj, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static inline int is_ctl(unsigned char c) {
    return c == 0x1b || c == 0x7f || (c < 0x20 && c != '\n' && c != '\t');
}

// Writes s[0..n) without control characters, one fwrite per clean run.
// Web content is untrusted: it must never inject terminal escape sequences.
static void write_clean(FILE *f, const char *s, size_t n, char *last) {
    size_t start = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i == n || is_ctl((unsigned char)s[i])) {
            if (i > start) {
                fwrite(s + start, 1, i - start, f);
                if (last) *last = s[i - 1];
            }
            start = i + 1;
        }
    }
}

static void print_clean(StreamState *st, const char *s, size_t n) {
    write_clean(stdout, s, n, &st->last_char);
    fflush(stdout);
}

// Copy with control characters replaced by spaces, truncated on a UTF-8 boundary
static void sanitize_line(char *dst, size_t cap, const char *src) {
    size_t n = 0;
    for (; *src && n + 1 < cap; src++) {
        unsigned char c = (unsigned char)*src;
        dst[n++] = (c < 0x20 || c == 0x7f) ? ' ' : (char)c;
    }
    if (*src) {
        while (n > 0 && ((unsigned char)dst[n - 1] & 0xC0) == 0x80) n--;
        if (n > 0 && ((unsigned char)dst[n - 1] & 0xC0) == 0xC0) n--;
    }
    dst[n] = '\0';
}

static int url_ok(const char *url) {
    if (!url) return 0;
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return 0;
    for (const unsigned char *p = (const unsigned char *)url; *p; p++)
        if (*p <= 0x20 || *p == 0x7f) return 0;
    return 1;
}

// Write text to a stream, dropping escape sequences and other control characters
static void fput_clean(FILE *f, const char *s) {
    write_clean(f, s, strlen(s), NULL);
}

static void add_source(StreamState *st, const char *url, const char *title) {
    if (!url || st->nsrc >= MAX_SOURCES) return;
    if (!url_ok(url)) return;

    char *u = strdup(url);
    if (!u) return;
    char *q = strstr(u, "utm_source=openai");   // tidy the tracking parameter
    if (q && q > u && q[17] == '\0') q[-1] = '\0';

    for (int i = 0; i < st->nsrc; i++)
        if (!strcmp(st->src[i].url, u)) { free(u); return; }

    char tbuf[160];
    sanitize_line(tbuf, sizeof tbuf, (title && *title) ? title : u);
    char *t = strdup(tbuf);
    if (!t) { free(u); return; }
    st->src[st->nsrc].url = u;
    st->src[st->nsrc].title = t;
    st->nsrc++;
}

static void end_line(StreamState *st) {
    if (st->last_char && st->last_char != '\n') { putchar('\n'); st->last_char = '\n'; }
}

/* ---- Thinking / search details (toggled with Ctrl+O) ---- */
enum { TR_NONE = 0, TR_THINK, TR_SEARCH };

// Prints whatever part of the trace is not on screen yet, if details are switched on
static void trace_flush(StreamState *st) {
    if (!g_show_details || st->trace.len <= st->trace_shown) return;
    if (!st->in_trace) {
        end_line(st);
        st->in_trace = 1;
        st->label_printed = 0;          // the answer gets a fresh label afterwards
    }
    fputs(COL(DIM), stdout);
    print_clean(st, st->trace.p + st->trace_shown, st->trace.len - st->trace_shown);
    fputs(COL(RESET), stdout);
    fflush(stdout);
    st->trace_shown = st->trace.len;
}

static void trace_close(StreamState *st) {
    if (!st->in_trace) return;
    end_line(st);
    st->in_trace = 0;
}

static void trace_add(StreamState *st, int kind, const char *s) {
    if (st->trace_kind != kind) {
        const char *head = kind == TR_THINK ? "[thinking]\n" : "[web search]\n";
        if (st->trace.len && st->trace.p[st->trace.len - 1] != '\n') buf_append(&st->trace, "\n", 1);
        buf_append(&st->trace, head, strlen(head));
        st->trace_kind = kind;
    }
    buf_append(&st->trace, s, strlen(s));
}

// Reads keys pressed during a reply: Ctrl+O toggles details, the rest is saved for the prompt.
// Returns 0 when stdin should no longer be watched.
static int poll_keys(StreamState *st) {
    if (!g_have_tio) return 0;
    while (g_pend_len < sizeof g_pending) {
        struct pollfd p = { STDIN_FILENO, POLLIN, 0 };
        if (poll(&p, 1, 0) <= 0) return 1;
        unsigned char c;
        if (read(STDIN_FILENO, &c, 1) != 1) return 0;
        if (c == 15) {                              // Ctrl+O
            g_show_details = !g_show_details;
            if (g_show_details) trace_flush(st);
            else trace_close(st);
            draw_status();
        } else {
            g_pending[g_pend_len++] = c;
        }
    }
    return 0;                                       // full: leave the rest in the terminal
}

static void ensure_label(StreamState *st) {
    if (st->label_printed) return;
    st->label_printed = 1;
    printf("%sAssistant:%s ", COL(BOLD CYAN), COL(RESET));
    st->last_char = ' ';
}

/* ------------------------------------------------------------------ */
/*  SSE parsing (OpenRouter chat.completion.chunk events)              */
/* ------------------------------------------------------------------ */
static void add_citation(StreamState *st, const cJSON *a) {
    if (!a || !streq(jstr(a, "type"), "url_citation")) return;
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(a, "url_citation");
    if (!cJSON_IsObject(c)) c = a;          // tolerate a flat {"url":..,"title":..} form
    int before = st->nsrc;
    add_source(st, jstr(c, "url"), jstr(c, "title"));
    if (st->nsrc == before) return;                 // duplicate or rejected

    const Source *s = &st->src[before];
    trace_add(st, TR_SEARCH, "found: ");
    trace_add(st, TR_SEARCH, s->title);
    trace_add(st, TR_SEARCH, "\n  ");
    trace_add(st, TR_SEARCH, s->url);
    trace_add(st, TR_SEARCH, "\n");
    const char *text = jstr(c, "content");
    if (text && *text) {
        char snip[240];
        sanitize_line(snip, sizeof snip, text);
        trace_add(st, TR_SEARCH, "  ");
        trace_add(st, TR_SEARCH, snip);
        trace_add(st, TR_SEARCH, "\n");
    }
    if (!st->got_first) trace_flush(st);            // don't cut into an answer already streaming
}

// OpenRouter sends thinking as "reasoning_details" (text or summary), some providers as a string
static void collect_reasoning(StreamState *st, const cJSON *delta) {
    int found = 0;
    const cJSON *d;
    cJSON_ArrayForEach(d, cJSON_GetObjectItemCaseSensitive(delta, "reasoning_details")) {
        const char *t = jstr(d, "text");
        if (!t) t = jstr(d, "summary");
        if (!t || !*t) continue;                    // encrypted blocks have nothing readable
        int index = (int)json_long(d, "index");
        if (st->got_reasoning && index != st->reasoning_index) trace_add(st, TR_THINK, "\n\n");
        st->reasoning_index = index;
        trace_add(st, TR_THINK, t);
        st->got_reasoning = found = 1;
    }
    if (!found) {
        const char *t = jstr(delta, "reasoning");
        if (!t) t = jstr(delta, "reasoning_content");
        if (t && *t) {
            trace_add(st, TR_THINK, t);
            st->got_reasoning = found = 1;
        }
    }
    if (found) trace_flush(st);
}

static void collect_usage(StreamState *st, const cJSON *usage) {
    long in  = json_long(usage, "prompt_tokens");
    long out = json_long(usage, "completion_tokens");
    if (!in)  in  = json_long(usage, "input_tokens");
    if (!out) out = json_long(usage, "output_tokens");
    long total = json_long(usage, "total_tokens");
    if (!total) total = in + out;
    st->usage.prompt = in;
    st->usage.completion = out;
    st->usage.total = total;

    const cJSON *det = cJSON_GetObjectItemCaseSensitive(usage, "completion_tokens_details");
    if (!cJSON_IsObject(det)) det = cJSON_GetObjectItemCaseSensitive(usage, "output_tokens_details");
    st->usage.reasoning = cJSON_IsObject(det) ? json_long(det, "reasoning_tokens") : 0;

    const cJSON *cost = cJSON_GetObjectItemCaseSensitive(usage, "cost");   // credits (USD) OpenRouter charged
    st->usage.cost = cJSON_IsNumber(cost) ? cost->valuedouble : 0.0;

    // Searches are run by OpenRouter, so the stream has no per-search events: the count is only
    // reported here, in the final usage block.
    const cJSON *stu = cJSON_GetObjectItemCaseSensitive(usage, "server_tool_use");
    if (!cJSON_IsObject(stu)) stu = cJSON_GetObjectItemCaseSensitive(usage, "server_tool_use_details");
    long searches = cJSON_IsObject(stu) ? json_long(stu, "web_search_requests") : 0;
    if (searches > st->n_search) st->n_search = (int)searches;
    st->has_usage = 1;
}

static void report_stream_error(StreamState *st, const char *msg) {
    end_line(st);
    fprintf(stderr, "%s[API error]: ", COL(RED));
    fput_clean(stderr, msg ? msg : "unknown error");
    fprintf(stderr, "%s\n", COL(RESET));
    st->stream_error = 1;
}

static void handle_sse_line(StreamState *st, const char *line, size_t n) {
    // Only "data:" lines matter. Comment lines (": OPENROUTER PROCESSING") are keep-alives.
    if (n < 5 || memcmp(line, "data:", 5) != 0) return;
    line += 5; n -= 5;
    if (n && *line == ' ') { line++; n--; }
    if (n == 6 && memcmp(line, "[DONE]", 6) == 0) return;

    cJSON *root = cJSON_ParseWithLength(line, n);
    if (!root) return;

    // Errors can arrive mid-stream as a normal chunk carrying an "error" object
    const cJSON *err = cJSON_GetObjectItemCaseSensitive(root, "error");
    if (cJSON_IsObject(err))        report_stream_error(st, jstr(err, "message"));
    else if (cJSON_IsString(err))   report_stream_error(st, err->valuestring);

    const cJSON *choice = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(root, "choices"), 0);
    if (choice) {
        const cJSON *delta = cJSON_GetObjectItemCaseSensitive(choice, "delta");
        if (!cJSON_IsObject(delta)) delta = cJSON_GetObjectItemCaseSensitive(choice, "message");
        if (cJSON_IsObject(delta)) {
            collect_reasoning(st, delta);
            const char *d = jstr(delta, "content");
            if (d && *d) {
                if (!st->got_first) {
                    st->got_first = 1;
                    st->ttft = now_s() - st->t_start;
                    app.state = ST_STREAMING;
                    draw_status();
                }
                trace_close(st);
                ensure_label(st);
                print_clean(st, d, strlen(d));
                buf_append(&st->reply, d, strlen(d));
            }
            const cJSON *a;
            cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(delta, "annotations"))
                add_citation(st, a);
        }
        if (streq(jstr(choice, "finish_reason"), "length")) st->incomplete = 1;
    }

    const cJSON *usage = cJSON_GetObjectItemCaseSensitive(root, "usage");
    if (cJSON_IsObject(usage)) collect_usage(st, usage);
    cJSON_Delete(root);
}

static void process_sse(StreamState *st) {
    size_t pos = 0;
    char *nl;
    while ((nl = memchr(st->sse.p + pos, '\n', st->sse.len - pos)) != NULL) {
        const char *line = st->sse.p + pos;
        size_t n = (size_t)(nl - line);
        pos = (size_t)(nl - st->sse.p) + 1;
        if (n && line[n - 1] == '\r') n--;
        handle_sse_line(st, line, n);
    }
    if (pos) {
        st->sse.len -= pos;
        memmove(st->sse.p, st->sse.p + pos, st->sse.len + 1);
    }
}

static size_t on_curl_write(void *ptr, size_t size, size_t nmemb, void *userdata) {
    size_t total = size * nmemb;
    StreamState *st = userdata;

    if (g_interrupted) return 0;

    if (st->status == 0)
        curl_easy_getinfo(st->curl, CURLINFO_RESPONSE_CODE, &st->status);

    if (st->status >= 400) {
        if (st->err.len < MAX_ERR_BODY && !buf_append(&st->err, ptr, total)) return 0;
        return total;
    }

    if (!buf_append(&st->sse, ptr, total)) return 0;
    process_sse(st);
    return total;
}

// Runs several times a second: refreshes the spinner/timer, handles resize, Ctrl+C
static int on_curl_progress(void *clientp, curl_off_t dt, curl_off_t dn,
                            curl_off_t ut, curl_off_t un) {
    (void)clientp; (void)dt; (void)dn; (void)ut; (void)un;
    if (g_resized) ui_handle_resize();
    if (g_ui && now_s() - app.last_draw >= 0.2) {
        app.spin++;
        draw_status();
    }
    return g_interrupted ? 1 : 0;
}

static void trim_history(cJSON *messages, int max_msgs) {
    while (cJSON_GetArraySize(messages) - 1 > max_msgs)
        cJSON_DeleteItemFromArray(messages, 1);

    while (cJSON_GetArraySize(messages) > 1) {
        cJSON *m    = cJSON_GetArrayItem(messages, 1);
        cJSON *role = cJSON_GetObjectItemCaseSensitive(m, "role");
        if (cJSON_IsString(role) && strcmp(role->valuestring, "user") == 0) break;
        cJSON_DeleteItemFromArray(messages, 1);
    }
}

static char *build_request_body(cJSON *messages) {
    cJSON *req = cJSON_CreateObject();
    if (!req) return NULL;
    cJSON_AddStringToObject(req, "model", app.model);
    cJSON_AddBoolToObject(req, "stream", 1);

    if (app.search_mode == SEARCH_ALWAYS) {
        // OpenRouter's server tools have no dependable "tool_choice: required", so "always" asks for
        // a search in words, on a copy of the newest user message (the saved history is untouched).
        static const char suffix[] = "\n\n(Search the web before answering this, and cite your sources.)";
        cJSON *arr = cJSON_AddArrayToObject(req, "messages");
        int n = cJSON_GetArraySize(messages), i = 0;
        const cJSON *m;
        cJSON_ArrayForEach(m, messages) {
            const char *role = jstr(m, "role"), *content = jstr(m, "content");
            if (arr && ++i == n && streq(role, "user") && content) {
                size_t len = strlen(content) + sizeof suffix;
                char *txt = malloc(len);
                cJSON *u = cJSON_CreateObject();
                if (txt && u) {
                    snprintf(txt, len, "%s%s", content, suffix);
                    cJSON_AddStringToObject(u, "role", "user");
                    cJSON_AddStringToObject(u, "content", txt);
                    cJSON_AddItemToArray(arr, u);
                } else {
                    cJSON_Delete(u);
                    cJSON_AddItemReferenceToArray(arr, (cJSON *)m);
                }
                free(txt);
            } else if (arr) {
                cJSON_AddItemReferenceToArray(arr, (cJSON *)m);
            }
        }
    } else {
        cJSON_AddItemReferenceToObject(req, "messages", messages);
    }

    const char *eff = effective_effort();
    if (eff) {
        cJSON *r = cJSON_AddObjectToObject(req, "reasoning");
        if (r) {
            cJSON_AddStringToObject(r, "effort", eff);
            cJSON_AddStringToObject(r, "summary", "auto");   // OpenAI models only return readable summaries
        }
    }

    if (app.search_mode != SEARCH_OFF) {
        cJSON *tools = cJSON_AddArrayToObject(req, "tools");
        cJSON *ws = cJSON_CreateObject();
        if (tools && ws) {
            cJSON_AddStringToObject(ws, "type", "openrouter:web_search");
            if (app.scope == SCOPE_PAPERS) {
                cJSON *p  = cJSON_AddObjectToObject(ws, "parameters");
                cJSON *ad = p ? cJSON_AddArrayToObject(p, "allowed_domains") : NULL;
                for (int i = 0; ad && i < NPAPER_DOMAINS; i++)
                    cJSON_AddItemToArray(ad, cJSON_CreateString(PAPER_DOMAINS[i]));
            }
            cJSON_AddItemToArray(tools, ws);
        } else {
            cJSON_Delete(ws);
        }
    }

    char *body = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    return body;
}

static void print_source_list(const cJSON *srcs) {
    printf("\n%sSources%s\n", COL(BOLD), COL(RESET));
    int i = 0;
    const cJSON *src;
    cJSON_ArrayForEach(src, srcs) {
        const char *url = jstr(src, "url"), *title = jstr(src, "title");
        if (!url_ok(url)) continue;
        char tb[160];
        sanitize_line(tb, sizeof tb, (title && *title) ? title : url);
        i++;
        if (g_ui)   // OSC 8 hyperlink: clickable title in most modern terminals
            printf("  %s[%d]%s \033]8;;%s\033\\%s\033]8;;\033\\\n", COL(CYAN), i, COL(RESET), url, tb);
        else
            printf("  [%d] %s\n", i, tb);
        printf("      %s%s%s\n", COL(DIM), url, COL(RESET));
    }
}

// OpenRouter errors are JSON: {"error":{"code":..,"message":".."}}
static void report_http_error(long status, const char *body) {
    cJSON *j = (body && *body) ? cJSON_Parse(body) : NULL;
    const cJSON *e = j ? cJSON_GetObjectItemCaseSensitive(j, "error") : NULL;
    const char *msg = cJSON_IsObject(e) ? jstr(e, "message") : cJSON_IsString(e) ? e->valuestring : NULL;
    if (!msg) msg = (body && *body) ? body : "(empty response)";

    fprintf(stderr, "%s[API error HTTP %ld]: ", COL(RED), status);
    fput_clean(stderr, msg);
    fprintf(stderr, "%s\n", COL(RESET));
    if (status == 401)      fprintf(stderr, "%s  Check that OPENROUTER_API_KEY is valid.%s\n", COL(DIM), COL(RESET));
    else if (status == 402) fprintf(stderr, "%s  Out of credits? See https://openrouter.ai/settings/credits%s\n", COL(DIM), COL(RESET));
    else if (status == 404) fprintf(stderr, "%s  Model not found or not available to you: see /model and https://openrouter.ai/models%s\n", COL(DIM), COL(RESET));
    else if (status == 429) fprintf(stderr, "%s  Rate limited: wait a moment and try again.%s\n", COL(DIM), COL(RESET));
    cJSON_Delete(j);
}

// Like curl_easy_perform(), but wakes up as soon as a key is pressed
static CURLcode perform_with_keys(CURL *curl, StreamState *st) {
    if (!g_multi) g_multi = curl_multi_init();
    if (!g_multi || curl_multi_add_handle(g_multi, curl) != CURLM_OK)
        return curl_easy_perform(curl);

    CURLcode result = CURLE_RECV_ERROR;
    int running = 1, watch = 1;
    while (running) {
        if (curl_multi_perform(g_multi, &running) != CURLM_OK) break;
        if (watch) watch = poll_keys(st);
        if (!running) break;
        struct curl_waitfd key = { STDIN_FILENO, CURL_WAIT_POLLIN, 0 };
        if (curl_multi_poll(g_multi, watch ? &key : NULL, watch ? 1 : 0, 100, NULL) != CURLM_OK) break;
    }
    CURLMsg *msg;
    int left;
    while ((msg = curl_multi_info_read(g_multi, &left)) != NULL)
        if (msg->msg == CURLMSG_DONE) result = msg->data.result;
    curl_multi_remove_handle(g_multi, curl);
    return result;
}

static int send_streaming_turn(CURL *curl, cJSON *messages, char **out_reply, cJSON **out_sources) {
    *out_reply = NULL;
    *out_sources = NULL;

    char *body = build_request_body(messages);
    if (!body) return 0;

    StreamState st = { .curl = curl, .t_start = now_s() };
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(body));
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &st);

    app.state = ST_THINKING;
    app.t_start = st.t_start;
    app.n_search = 0;
    app.spin = 0;
    draw_status();

    CURLcode res = perform_with_keys(curl, &st);
    if (st.n_search) {
        char note[96];
        snprintf(note, sizeof note, "searches run: %d (query text is not sent by OpenRouter)\n", st.n_search);
        trace_add(&st, TR_SEARCH, note);
    }
    trace_flush(&st);
    trace_close(&st);
    end_line(&st);
    if (g_show_details && !st.got_reasoning && st.usage.reasoning)
        printf("%s  (the model did not send readable thinking)%s\n", COL(DIM), COL(RESET));

    double total_s = now_s() - st.t_start;
    int ok = 0;

    if (res != CURLE_OK) {
        if (g_interrupted) {
            g_interrupted = 0;
            app.state = ST_STOPPED;
            if (st.reply.len) {             // keep what the user actually saw
                *out_reply = st.reply.p;
                st.reply.p = NULL;
                ok = 1;
            }
        } else {
            app.state = ST_ERROR;
            fprintf(stderr, "%s[Network error: %s]%s\n",
                    COL(RED), curl_easy_strerror(res), COL(RESET));
        }
    } else if (st.status >= 400) {
        app.state = ST_ERROR;
        report_http_error(st.status, st.err.len ? st.err.p : NULL);
    } else if (st.reply.len) {
        app.state = st.stream_error ? ST_ERROR : ST_READY;
        *out_reply = st.reply.p;
        st.reply.p = NULL;
        ok = 1;
    } else {
        app.state = ST_ERROR;
        if (!st.stream_error)
            fprintf(stderr, "%s[Empty response from the model]%s\n", COL(RED), COL(RESET));
    }

    if (st.has_usage) {
        app.last_in = st.usage.prompt;
        app.last_out = st.usage.completion;
        app.session_total += st.usage.total;
    }
    if (ok && st.nsrc) {
        cJSON *js = cJSON_CreateArray();
        for (int i = 0; js && i < st.nsrc; i++) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "url", st.src[i].url);
            cJSON_AddStringToObject(o, "title", st.src[i].title);
            cJSON_AddItemToArray(js, o);
        }
        if (js) { print_source_list(js); *out_sources = js; }
    }
    if (ok || st.got_first) {
        printf("%s  [first token %.2fs · total %.1fs", COL(DIM), st.got_first ? st.ttft : 0.0, total_s);
        if (st.n_search) printf(" · %d search%s", st.n_search, st.n_search == 1 ? "" : "es");
        if (st.has_usage) {
            printf(" · in %ld · out %ld", st.usage.prompt, st.usage.completion);
            if (st.usage.reasoning) printf(" (reasoning %ld)", st.usage.reasoning);
            if (st.usage.cost > 0.0) printf(" · $%.4f", st.usage.cost);
			if (st.usage.completion > 0 && total_s > 0.0) {
                double tps = (double)st.usage.completion / total_s;
                printf(" · %.1f tok/s", tps);
            }
        }
        printf("]%s\n", COL(RESET));
        if (st.incomplete)
            printf("%s  [response was cut short by the model's output limit]%s\n", COL(YELLOW), COL(RESET));
    }
    app.t_start = 0;

    for (int i = 0; i < st.nsrc; i++) { free(st.src[i].url); free(st.src[i].title); }
    free(st.sse.p);
    free(st.reply.p);
    free(st.err.p);
    free(st.trace.p);
    free(body);
    return ok;
}

/* ------------------------------------------------------------------ */
/*  Slash commands                                                     */
/* ------------------------------------------------------------------ */
static void reset_context(cJSON *messages) {
    while (cJSON_GetArraySize(messages) > 1)
        cJSON_DeleteItemFromArray(messages, 1);
    app.msgs = 0;
    app.last_in = app.last_out = 0;
    app.state = ST_READY;
}

static int valid_model_name(const char *s) {
    size_t n = strlen(s);
    if (n == 0 || n >= sizeof app.model) return 0;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && !strchr("-._:/", *s)) return 0;
    return 1;
}

// Sets app.model. OpenRouter ids look like "vendor/model"; a bare name (an older saved chat, or
// "gpt-6-luna" typed by habit) is taken to be an OpenAI model.
static int set_model(const char *name) {
    char tmp[sizeof app.model];
    if (!valid_model_name(name)) return 0;
    if (strchr(name, '/')) snprintf(tmp, sizeof tmp, "%s", name);
    else if (snprintf(tmp, sizeof tmp, "openai/%s", name) >= (int)sizeof tmp) return 0;
    snprintf(app.model, sizeof app.model, "%s", tmp);
    return 1;
}

static const char *search_mode_name(void) {
    return app.search_mode == SEARCH_OFF ? "off" : app.search_mode == SEARCH_ALWAYS ? "always" : "auto";
}

/* ------------------------------------------------------------------ */
/*  Save / load / export                                               */
/* ------------------------------------------------------------------ */
static const char *EFFORTS[] = { "minimal", "low", "medium", "high", "off" };
#define NEFFORTS ((int)(sizeof EFFORTS / sizeof EFFORTS[0]))
#define MAX_LIST 200

static void array_add_msg(cJSON *arr, const char *role, const char *content, cJSON *sources) {
    cJSON *m = cJSON_CreateObject();
    if (!m) { cJSON_Delete(sources); return; }
    cJSON_AddStringToObject(m, "role", role);
    cJSON_AddStringToObject(m, "content", content);
    if (sources && cJSON_GetArraySize(sources) > 0) cJSON_AddItemToObject(m, "sources", sources);
    else cJSON_Delete(sources);
    cJSON_AddItemToArray(arr, m);
}

static void transcript_add(const char *role, const char *content, cJSON *sources) {
    array_add_msg(g_transcript, role, content, sources);
}

static void new_transcript(void) {
    cJSON_Delete(g_transcript);
    g_transcript = cJSON_CreateArray();
    app.saved_len = 0;
    app.cur_name[0] = '\0';
}

// Destructive commands (/clear, /load, /exit) on an unsaved conversation must be repeated to confirm
static int confirm_discard(void) {
    if (!transcript_dirty()) return 1;
    if (strcmp(g_prev_cmd, g_cur_cmd) == 0) return 1;
    printf("%sThis conversation has unsaved messages (%d). Use /save first, or repeat the command to discard them.%s\n\n",
           COL(YELLOW), cJSON_GetArraySize(g_transcript), COL(RESET));
    return 0;
}

static int chat_dir(char *out, size_t cap) {
    char tmp[480];
    const char *d = getenv("CHAT_DIR");
    if (!d || !*d) {
        const char *h = getenv("HOME");
        snprintf(tmp, sizeof tmp, "%s/.chatbot", (h && *h) ? h : ".");
        d = tmp;
    }
    if (mkdir(d, 0700) != 0 && errno != EEXIST) return 0;
    snprintf(out, cap, "%s", d);
    return 1;
}

static void strip_json_ext(char *s) {
    size_t n = strlen(s);
    if (n > 5 && !strcmp(s + n - 5, ".json")) s[n - 5] = '\0';
}

static int valid_chat_name(const char *s) {
    size_t n = strlen(s);
    if (n == 0 || n > 63 || s[0] == '.') return 0;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && !strchr("-_.", *s)) return 0;
    return 1;
}

static void default_name(char *out, size_t cap) {
    time_t t = time(NULL);
    strftime(out, cap, "chat-%Y%m%d-%H%M%S", localtime(&t));
}

static int chat_path(const char *dir, const char *name, char *out, size_t cap) {
    int n = snprintf(out, cap, "%s/%s.json", dir, name);
    return n > 0 && (size_t)n < cap;
}

static char *read_file(const char *path, size_t max) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    if (sz < 0 || (size_t)sz > max) { fclose(f); return NULL; }
    char *b = malloc((size_t)sz + 1);
    if (!b) { fclose(f); return NULL; }
    size_t got = fread(b, 1, (size_t)sz, f);
    fclose(f);
    b[got] = '\0';
    return b;
}

// Write to a temp file (private permissions), then rename: a crash never leaves a half-written save
static int write_file_atomic(const char *path, const char *data) {
    char tmp[700];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return 0;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return 0;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); return 0; }
    int ok = fputs(data, f) >= 0 && fputc('\n', f) != EOF;
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, path) != 0) { unlink(tmp); return 0; }
    return 1;
}

typedef struct { char name[64]; time_t mtime; int nmsgs; char preview[64]; } ChatEntry;

static int cmp_entry(const void *a, const void *b) {
    time_t x = ((const ChatEntry *)a)->mtime, y = ((const ChatEntry *)b)->mtime;
    return (x < y) - (x > y);   // newest first
}

// Pass with_meta=0 when only names are needed (e.g. /load <number>): no file is opened.
static int list_chats(const char *dir, ChatEntry *out, int max, int with_meta) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *de;
    while (n < max && (de = readdir(d)) != NULL) {
        char base[300], path[640];
        snprintf(base, sizeof base, "%s", de->d_name);
        size_t l = strlen(base);
        if (l <= 5 || strcmp(base + l - 5, ".json") != 0) continue;
        base[l - 5] = '\0';
        if (!valid_chat_name(base) || !chat_path(dir, base, path, sizeof path)) continue;
        struct stat sb;
        if (stat(path, &sb) != 0 || !S_ISREG(sb.st_mode)) continue;

        ChatEntry *e = &out[n++];
        memset(e, 0, sizeof *e);
        snprintf(e->name, sizeof e->name, "%s", base);
        e->mtime = sb.st_mtime;
        e->nmsgs = -1;                      // -1 = not read / not a valid conversation
    }
    closedir(d);
    qsort(out, (size_t)n, sizeof *out, cmp_entry);
    if (!with_meta) return n;

    for (int i = 0; i < n; i++) {
        char path[640];
        ChatEntry *e = &out[i];
        char *txt = chat_path(dir, e->name, path, sizeof path) ? read_file(path, 64u << 20) : NULL;
        cJSON *root = txt ? cJSON_Parse(txt) : NULL;
        free(txt);
        const cJSON *msgs = root ? cJSON_GetObjectItemCaseSensitive(root, "messages") : NULL;
        if (cJSON_IsArray(msgs)) {
            e->nmsgs = cJSON_GetArraySize(msgs);
            const cJSON *m;
            cJSON_ArrayForEach(m, msgs)
                if (streq(jstr(m, "role"), "user") && jstr(m, "content")) {
                    sanitize_line(e->preview, sizeof e->preview, jstr(m, "content"));
                    break;
                }
        }
        cJSON_Delete(root);
    }
    return n;
}

static void print_chat_list(const char *dir, const ChatEntry *e, int n) {
    if (n == 0) {
        printf("No saved conversations in %s.\nUse /save [name] to create one.\n\n", dir);
        return;
    }
    printf("\n%sSaved conversations%s %s(%s)%s\n", COL(BOLD), COL(RESET), COL(DIM), dir, COL(RESET));
    for (int i = 0; i < n; i++) {
        char when[24];
        strftime(when, sizeof when, "%Y-%m-%d %H:%M", localtime(&e[i].mtime));
        if (e[i].nmsgs < 0)
            printf("  %s%2d)%s %-24s %s%s  (not a valid conversation file)%s\n", COL(CYAN), i + 1, COL(RESET),
                   e[i].name, COL(DIM), when, COL(RESET));
        else
            printf("  %s%2d)%s %-24s %s%s  %3d msgs  \"%s\"%s\n", COL(CYAN), i + 1, COL(RESET),
                   e[i].name, COL(DIM), when, e[i].nmsgs, e[i].preview, COL(RESET));
    }
    printf("%sUse /load <number> or /load <name>.%s\n\n", COL(DIM), COL(RESET));
}

static void print_transcript(void) {
    const cJSON *m;
    cJSON_ArrayForEach(m, g_transcript) {
        const char *role = jstr(m, "role"), *content = jstr(m, "content");
        if (!role || !content) continue;
        if (streq(role, "user")) {
            printf("%sYou:%s ", COL(BOLD GREEN), COL(RESET));
            fput_clean(stdout, content);
            printf("\n\n");
        } else {
            printf("%sAssistant:%s ", COL(BOLD CYAN), COL(RESET));
            fput_clean(stdout, content);
            printf("\n");
            const cJSON *srcs = cJSON_GetObjectItemCaseSensitive(m, "sources");
            if (cJSON_IsArray(srcs) && cJSON_GetArraySize(srcs) > 0) print_source_list(srcs);
            printf("\n");
        }
    }
}

// Rebuilds the screen after a resize. Terminals rewrap and shift what is already printed, so
// erasing single rows cannot work: wipe screen and scrollback, then print the conversation again.
static void ui_repaint(void) {
    do {                                    // wait until the window stops changing size
        g_resized = 0;
        struct timespec d = { 0, 150 * 1000 * 1000 };
        nanosleep(&d, NULL);
    } while (g_resized);
    g_repaint = 0;
    ui_query_size();
    fputs("\033[r\033[H\033[2J\033[3J", stdout);     // reset region, clear screen and scrollback
    ui_apply_layout();
    print_banner();
    print_transcript();
    fflush(stdout);
}

/* ------------------------------------------------------------------ */
/*  System prompt                                                      */
/* ------------------------------------------------------------------ */
static char *edit_line_init(const char *prompt, int plen, const char *initial);   // defined with the line editor

static const char *get_system_prompt(const cJSON *messages) {
    return jstr(cJSON_GetArrayItem(messages, 0), "content");
}

// The system prompt is always messages[0]; trimming the history never removes it
static int set_system(cJSON *messages, const char *text) {
    cJSON *m0 = cJSON_GetArrayItem(messages, 0);
    cJSON *n = cJSON_CreateString(text);
    if (!m0 || !n) { cJSON_Delete(n); return 0; }
    cJSON_ReplaceItemInObjectCaseSensitive(m0, "content", n);
    g_sys_custom = strcmp(text, g_sys_default) != 0;
    return 1;
}

static void apply_system(cJSON *messages, char *text) {
    while (*text == ' ' || *text == '\t') text++;
    size_t n = strlen(text);
    while (n > 0 && (text[n - 1] == ' ' || text[n - 1] == '\t')) text[--n] = '\0';
    if (n == 0) {
        printf("Unchanged. (An empty prompt is ignored; use /system reset for the default.)\n\n");
        return;
    }
    if (n > MAX_SYS) {
        printf("%sToo long: %zu characters (maximum %d).%s\n\n", COL(RED), n, MAX_SYS, COL(RESET));
        return;
    }
    for (char *p = text; *p; p++)
        if ((unsigned char)*p < 0x20 || *p == 0x7f) *p = ' ';
    if (!set_system(messages, text)) {
        printf("%sCould not update the system prompt.%s\n\n", COL(RED), COL(RESET));
        return;
    }
    printf("%sSystem prompt updated (%zu characters). It applies from your next message;%s\n"
           "%sthe conversation so far is kept.%s\n\n", COL(GREEN), n, COL(RESET), COL(GREEN), COL(RESET));
}

static void cmd_system(const char *arg_in, cJSON *messages) {
    if (strlen(arg_in) > MAX_SYS) {
        printf("%sToo long: maximum %d characters.%s\n\n", COL(RED), MAX_SYS, COL(RESET));
        return;
    }
    char arg[MAX_SYS + 1];
    snprintf(arg, sizeof arg, "%s", arg_in);
    size_t n = strlen(arg);
    while (n > 0 && (arg[n - 1] == ' ' || arg[n - 1] == '\t')) arg[--n] = '\0';

    if (!*arg) {
        const char *cur = get_system_prompt(messages);
        printf("\n%sSystem prompt%s %s(%s, %zu characters)%s\n", COL(BOLD), COL(RESET), COL(DIM),
               g_sys_custom ? "custom" : "default", cur ? strlen(cur) : (size_t)0, COL(RESET));
        if (cur) fput_clean(stdout, cur);
        printf("\n\n%s/system <text> replaces it, /system edit edits it, /system reset restores the default.%s\n\n",
               COL(DIM), COL(RESET));
    } else if (!strcmp(arg, "reset")) {
        set_system(messages, g_sys_default);
        printf("%sSystem prompt reset to the default.%s\n\n", COL(GREEN), COL(RESET));
    } else if (!strcmp(arg, "edit")) {
        if (!g_use_editor) {
            printf("%sEditing needs an interactive terminal. Use /system <text> instead.%s\n\n", COL(RED), COL(RESET));
            return;
        }
        char prompt[64];
        snprintf(prompt, sizeof prompt, "%sSystem:%s ", COL(BOLD YELLOW), COL(RESET));
        printf("%sEdit the system prompt: Enter saves, Ctrl+C cancels.%s\n", COL(DIM), COL(RESET));
        g_edit_no_history = 1;                    // Up/Down should not recall chat messages here
        char *r = edit_line_init(prompt, 8, get_system_prompt(messages));
        g_edit_no_history = 0;
        if (!r) { printf("Unchanged.\n\n"); return; }
        apply_system(messages, r);
        free(r);
    } else {
        apply_system(messages, arg);
    }
}

static void cmd_save(const char *arg, const cJSON *messages) {
    if (cJSON_GetArraySize(g_transcript) == 0) {
        printf("Nothing to save yet.\n\n");
        return;
    }
    char name[96], dir[512], path[640];
    if (arg) snprintf(name, sizeof name, "%s", arg);
    else if (app.cur_name[0]) snprintf(name, sizeof name, "%s", app.cur_name);
    else default_name(name, sizeof name);
    strip_json_ext(name);

    if (!valid_chat_name(name)) {
        printf("%sInvalid name. Use letters, digits, - _ . (max 63 characters).%s\n\n", COL(RED), COL(RESET));
        return;
    }
    if (!chat_dir(dir, sizeof dir) || !chat_path(dir, name, path, sizeof path)) {
        printf("%sCannot use the conversations folder.%s\n\n", COL(RED), COL(RESET));
        return;
    }
    if (strcmp(name, app.cur_name) != 0 && access(path, F_OK) == 0 && strcmp(g_prev_cmd, g_cur_cmd) != 0) {
        printf("%sA conversation named \"%s\" already exists. Repeat the command to overwrite it.%s\n\n",
               COL(YELLOW), name, COL(RESET));
        return;
    }

    char ts[32];
    time_t t = time(NULL);
    strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%S", localtime(&t));
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "format", "chat.c/1");
    cJSON_AddStringToObject(root, "saved", ts);
    cJSON_AddStringToObject(root, "model", app.model);
    cJSON_AddStringToObject(root, "effort", app.effort);
    cJSON_AddStringToObject(root, "search", search_mode_name());
    cJSON_AddStringToObject(root, "scope", app.scope == SCOPE_PAPERS ? "papers" : "web");
    if (g_sys_custom) {
        const char *sp = get_system_prompt(messages);
        if (sp) cJSON_AddStringToObject(root, "system", sp);
    }
    cJSON_AddItemReferenceToObject(root, "messages", g_transcript);   // no deep copy; root is freed before g_transcript
    char *txt = cJSON_Print(root);
    cJSON_Delete(root);

    if (!txt || !write_file_atomic(path, txt)) {
        printf("%sCould not write %s: %s%s\n\n", COL(RED), path, strerror(errno), COL(RESET));
        free(txt);
        return;
    }
    free(txt);
    snprintf(app.cur_name, sizeof app.cur_name, "%s", name);
    app.saved_len = cJSON_GetArraySize(g_transcript);
    printf("%sSaved %d messages to %s%s\n\n", COL(GREEN), app.saved_len, path, COL(RESET));
}

// Keep only well-formed sources from a loaded file
static cJSON *clean_sources(const cJSON *src) {
    if (!cJSON_IsArray(src)) return NULL;
    cJSON *out = cJSON_CreateArray();
    const cJSON *s;
    cJSON_ArrayForEach(s, src) {
        const char *u = jstr(s, "url"), *t = jstr(s, "title");
        if (!url_ok(u)) continue;
        char tb[160];
        sanitize_line(tb, sizeof tb, (t && *t) ? t : u);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "url", u);
        cJSON_AddStringToObject(o, "title", tb);
        cJSON_AddItemToArray(out, o);
        if (cJSON_GetArraySize(out) >= MAX_SOURCES) break;
    }
    return out;
}

static void cmd_load(const char *arg, cJSON *messages) {
    char dir[512], path[640], name[96] = "";
    if (!chat_dir(dir, sizeof dir)) {
        printf("%sCannot open the conversations folder.%s\n\n", COL(RED), COL(RESET));
        return;
    }
    ChatEntry entries[MAX_LIST];

    if (!arg) {
        print_chat_list(dir, entries, list_chats(dir, entries, MAX_LIST, 1));
        return;
    }

    char *end;
    long idx = strtol(arg, &end, 10);
    if (end != arg && *end == '\0') {
        int n = list_chats(dir, entries, MAX_LIST, 0);
        if (idx < 1 || idx > n) {
            printf("%sNo conversation #%ld. Use /load to list them.%s\n\n", COL(RED), idx, COL(RESET));
            return;
        }
        snprintf(name, sizeof name, "%s", entries[idx - 1].name);
    } else {
        snprintf(name, sizeof name, "%s", arg);
        strip_json_ext(name);
        if (!valid_chat_name(name)) {
            printf("%sInvalid name.%s\n\n", COL(RED), COL(RESET));
            return;
        }
    }
    if (!confirm_discard()) return;

    char *txt = chat_path(dir, name, path, sizeof path) ? read_file(path, 64u << 20) : NULL;
    if (!txt) {
        printf("%sNo saved conversation named \"%s\". Use /load to list them.%s\n\n", COL(RED), name, COL(RESET));
        return;
    }
    cJSON *root = cJSON_Parse(txt);
    free(txt);
    const cJSON *msgs = root ? cJSON_GetObjectItemCaseSensitive(root, "messages") : NULL;
    if (!cJSON_IsArray(msgs)) {
        printf("%s\"%s\" is not a valid conversation file.%s\n\n", COL(RED), name, COL(RESET));
        cJSON_Delete(root);
        return;
    }

    cJSON *tr = cJSON_CreateArray();
    const cJSON *m;
    cJSON_ArrayForEach(m, msgs) {
        const char *role = jstr(m, "role"), *content = jstr(m, "content");
        if (!content || !(streq(role, "user") || streq(role, "assistant"))) continue;
        array_add_msg(tr, role, content,
                      clean_sources(cJSON_GetObjectItemCaseSensitive(m, "sources")));
    }
    if (cJSON_GetArraySize(tr) == 0) {
        printf("%s\"%s\" contains no messages.%s\n\n", COL(RED), name, COL(RESET));
        cJSON_Delete(tr);
        cJSON_Delete(root);
        return;
    }

    // Replace the live context with the loaded conversation
    reset_context(messages);
    int total = cJSON_GetArraySize(tr), skip_n = total > MAX_HISTORY_MSGS ? total - MAX_HISTORY_MSGS : 0, k = 0;
    cJSON_ArrayForEach(m, tr)
        if (k++ >= skip_n) array_add_msg(messages, jstr(m, "role"), jstr(m, "content"), NULL);
    trim_history(messages, MAX_HISTORY_MSGS);
    cJSON_Delete(g_transcript);
    g_transcript = tr;
    app.saved_len = cJSON_GetArraySize(tr);
    snprintf(app.cur_name, sizeof app.cur_name, "%s", name);
    app.msgs = cJSON_GetArraySize(messages) - 1;

    // Restore the settings it was saved with (each one validated)
    const char *v;
    if ((v = jstr(root, "model"))) set_model(v);
    if ((v = jstr(root, "effort")))
        for (int i = 0; i < NEFFORTS; i++)
            if (!strcmp(v, EFFORTS[i])) snprintf(app.effort, sizeof app.effort, "%s", v);
    if ((v = jstr(root, "search"))) {
        if (!strcmp(v, "off")) app.search_mode = SEARCH_OFF;
        else if (!strcmp(v, "always")) app.search_mode = SEARCH_ALWAYS;
        else if (!strcmp(v, "auto")) app.search_mode = SEARCH_AUTO;
    }
    if ((v = jstr(root, "scope"))) {
        if (!strcmp(v, "papers")) app.scope = SCOPE_PAPERS;
        else if (!strcmp(v, "web")) app.scope = SCOPE_WEB;
    }
    const char *sys = jstr(root, "system");
    if (sys && *sys && strlen(sys) <= MAX_SYS) {
        char clean[MAX_SYS + 1];
        size_t i = 0;
        for (; sys[i]; i++) clean[i] = ((unsigned char)sys[i] < 0x20 || sys[i] == 0x7f) ? ' ' : sys[i];
        clean[i] = '\0';
        set_system(messages, clean);
    } else {
        set_system(messages, g_sys_default);
    }
    cJSON_Delete(root);

    ui_clear_screen();
    print_banner();
    print_transcript();
    printf("%sLoaded \"%s\": %d messages. Continue the conversation below.%s\n", COL(GREEN), name,
           app.saved_len, COL(RESET));
    printf("%sSettings: model %s, search %s/%s, effort %s%s%s\n\n", COL(DIM), app.model, search_mode_name(),
           app.scope == SCOPE_PAPERS ? "papers" : "web", app.effort,
           g_sys_custom ? ", custom system prompt (see /system)" : "", COL(RESET));
}

// Links in Markdown: keep brackets/parentheses from breaking the syntax
static void md_text(FILE *f, const char *s) {
    for (; *s; s++) fputc((*s == '[' || *s == ']') ? '|' : *s, f);
}
static void md_url(FILE *f, const char *s) {
    for (; *s; s++) {
        if (*s == '(') fputs("%28", f);
        else if (*s == ')') fputs("%29", f);
        else fputc(*s, f);
    }
}

static void write_export(FILE *f, int md) {
    char ts[32];
    time_t t = time(NULL);
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M", localtime(&t));
    int n = cJSON_GetArraySize(g_transcript);

    if (md) fprintf(f, "# Chat conversation\n\n*Exported %s · model: %s · %d messages*\n\n", ts, app.model, n);
    else    fprintf(f, "Chat conversation\nExported %s | model: %s | %d messages\n"
                       "==========================================================\n", ts, app.model, n);

    const cJSON *m;
    cJSON_ArrayForEach(m, g_transcript) {
        const char *role = jstr(m, "role"), *content = jstr(m, "content");
        if (!role || !content) continue;
        int is_user = streq(role, "user");

        if (md) fprintf(f, "---\n\n### %s\n\n", is_user ? "You" : "Assistant");
        else    fprintf(f, "\n%s:\n", is_user ? "You" : "Assistant");
        fput_clean(f, content);
        fputs(md ? "\n\n" : "\n", f);

        const cJSON *srcs = cJSON_GetObjectItemCaseSensitive(m, "sources");
        if (is_user || !cJSON_IsArray(srcs)) continue;
        if (md) fputs("**Sources**\n\n", f);
        else    fputs("\nSources:\n", f);
        int i = 0;
        const cJSON *s;
        cJSON_ArrayForEach(s, srcs) {
            const char *url = jstr(s, "url"), *title = jstr(s, "title");
            if (!url_ok(url)) continue;
            i++;
            if (md) {
                fprintf(f, "%d. [", i);
                md_text(f, (title && *title) ? title : url);
                fputs("](", f);
                md_url(f, url);
                fputs(")\n", f);
            } else {
                fprintf(f, "  [%d] %s\n      %s\n", i, (title && *title) ? title : url, url);
            }
        }
        if (md) fputc('\n', f);
    }
}

static int ends_with(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && !strcmp(s + a - b, suffix);
}

static void cmd_export(const char *a1, const char *a2) {
    if (cJSON_GetArraySize(g_transcript) == 0) {
        printf("Nothing to export yet.\n\n");
        return;
    }
    int md = 1;
    const char *file = NULL;
    if (a1 && (!strcmp(a1, "md") || !strcmp(a1, "markdown"))) { md = 1; file = a2; }
    else if (a1 && !strcmp(a1, "txt"))                        { md = 0; file = a2; }
    else                                                      { file = a1; }

    char path[512];
    if (file) {
        if (ends_with(file, ".md")) md = 1;
        else if (ends_with(file, ".txt")) md = 0;
        snprintf(path, sizeof path, "%s%s", file,
                 (ends_with(file, ".md") || ends_with(file, ".txt")) ? "" : (md ? ".md" : ".txt"));
    } else {
        char base[96];
        if (app.cur_name[0]) snprintf(base, sizeof base, "%s", app.cur_name);
        else default_name(base, sizeof base);
        snprintf(path, sizeof path, "%s.%s", base, md ? "md" : "txt");
    }
    for (const unsigned char *p = (const unsigned char *)path; *p; p++)
        if (*p < 0x20 || *p == 0x7f) {
            printf("%sInvalid file name.%s\n\n", COL(RED), COL(RESET));
            return;
        }

    FILE *f = fopen(path, "wx");     // never overwrite an existing file
    if (!f) {
        if (errno == EEXIST)
            printf("%s%s already exists. Pick another name: /export %s <file>%s\n\n", COL(RED), path,
                   md ? "md" : "txt", COL(RESET));
        else
            printf("%sCannot write %s: %s%s\n\n", COL(RED), path, strerror(errno), COL(RESET));
        return;
    }
    write_export(f, md);
    if (fclose(f) != 0) {
        printf("%sError while writing %s: %s%s\n\n", COL(RED), path, strerror(errno), COL(RESET));
        return;
    }
    char full[PATH_MAX];
    printf("%sExported %s to %s%s\n\n", COL(GREEN), md ? "Markdown" : "text",
           realpath(path, full) ? full : path, COL(RESET));
}

// Download helper
static size_t on_file_write(void *ptr, size_t size, size_t nmemb, void *userdata) {
    if (g_interrupted) return 0;
    return fwrite(ptr, size, nmemb, (FILE *)userdata);
}

static int on_dl_progress(void *clientp, curl_off_t dt, curl_off_t dn,
                          curl_off_t ut, curl_off_t un) {
    (void)clientp; (void)dt; (void)dn; (void)ut; (void)un;
    if (g_resized) ui_handle_resize();
    return g_interrupted ? 1 : 0;
}

static void derive_download_name(const char *url, char *out, size_t cap) {
    const char *p = strstr(url, "://");
    const char *path = p ? strchr(p + 3, '/') : NULL;
    const char *base = "download.bin";

    if (path && path[1]) {
        const char *end = path + strcspn(path, "?#");
        const char *slash = end;
        while (slash > path && slash[-1] != '/') slash--;
        if (slash < end) {
            size_t len = (size_t)(end - slash);
            if (len >= cap) len = cap - 1;
            memcpy(out, slash, len);
            out[len] = '\0';
            for (char *c = out; *c; c++)
                if ((unsigned char)*c < 0x20 || *c == 0x7f || *c == '/') *c = '_';
            if (strcmp(out, ".") != 0 && strcmp(out, "..") != 0) return;
        }
    }
    snprintf(out, cap, "%s", base);
}

static void cmd_download(const char *url, const char *out_name) {
    if (!url || !url_ok(url)) {
        printf("%sUse: /download <http(s)://url> [filename]%s\n\n", COL(RED), COL(RESET));
        return;
    }

    char path[512];
    if (out_name && *out_name) {
        if (strchr(out_name, '/') || strstr(out_name, "..")) {
            printf("%sInvalid filename (no '/' or '..' allowed).%s\n\n", COL(RED), COL(RESET));
            return;
        }
        for (const unsigned char *p = (const unsigned char *)out_name; *p; p++) {
            if (*p < 0x20 || *p == 0x7f) {
                printf("%sInvalid filename.%s\n\n", COL(RED), COL(RESET));
                return;
            }
        }
        snprintf(path, sizeof path, "%s", out_name);
    } else {
        derive_download_name(url, path, sizeof path);
    }

    FILE *f = fopen(path, "wbx");   // never overwrite an existing file
    if (!f) {
        if (errno == EEXIST)
            printf("%s%s already exists. Pick another name: /download <url> <file>%s\n\n",
                   COL(RED), path, COL(RESET));
        else
            printf("%sCannot create %s: %s%s\n\n", COL(RED), path, strerror(errno), COL(RESET));
        return;
    }

    CURL *dl = curl_easy_init();
    if (!dl) {
        fclose(f);
        unlink(path);
        printf("%sFailed to initialize curl for download.%s\n\n", COL(RED), COL(RESET));
        return;
    }

    curl_easy_setopt(dl, CURLOPT_URL, url);
	curl_easy_setopt(dl, CURLOPT_USERAGENT, "Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0");
    curl_easy_setopt(dl, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(dl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(dl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(dl, CURLOPT_WRITEFUNCTION, on_file_write);
    curl_easy_setopt(dl, CURLOPT_WRITEDATA, f);
    curl_easy_setopt(dl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(dl, CURLOPT_XFERINFOFUNCTION, on_dl_progress);
    curl_easy_setopt(dl, CURLOPT_NOSIGNAL, 1L);
    const char *ca_file = getenv("SSL_CERT_FILE");
    if (ca_file && *ca_file) curl_easy_setopt(dl, CURLOPT_CAINFO, ca_file);

    g_interrupted = 0;
    printf("%sDownloading %s -> %s ...%s\n", COL(DIM), url, path, COL(RESET));
    CURLcode res = curl_easy_perform(dl);
    long status = 0;
    curl_easy_getinfo(dl, CURLINFO_RESPONSE_CODE, &status);
    curl_off_t bytes = 0;
    curl_easy_getinfo(dl, CURLINFO_SIZE_DOWNLOAD_T, &bytes);
    curl_easy_cleanup(dl);

    if (fclose(f) != 0 || res != CURLE_OK || status >= 400) {
        unlink(path);
        if (g_interrupted) {
            g_interrupted = 0;
            printf("%sDownload cancelled.%s\n\n", COL(YELLOW), COL(RESET));
        } else if (res != CURLE_OK) {
            printf("%sDownload failed: %s%s\n\n", COL(RED), curl_easy_strerror(res), COL(RESET));
        } else {
            printf("%sDownload failed: HTTP %ld%s\n\n", COL(RED), status, COL(RESET));
        }
        return;
    }

    printf("%sSaved %lld bytes to %s%s\n\n", COL(GREEN), (long long)bytes, path, COL(RESET));
}

// Returns 1 if the line was a command (handled), sets *quit on /exit
static int handle_command(char *line, cJSON *messages, int *quit) {
    if (line[0] != '/') return 0;
    if (!strncmp(line, "/system", 7) && (line[7] == '\0' || line[7] == ' ' || line[7] == '\t')) {
        cmd_system(line + 7 + strspn(line + 7, " \t"), messages);
        draw_status();
        return 1;
    }

    char *cmd = strtok(line, " \t");
    char *arg = strtok(NULL, " \t");

    if (!strcmp(cmd, "/help") || !strcmp(cmd, "/?")) {
        print_help();
    } else if (!strcmp(cmd, "/exit") || !strcmp(cmd, "/quit")) {
        if (confirm_discard()) *quit = 1;
    } else if (!strcmp(cmd, "/clear")) {
        if (confirm_discard()) {
            reset_context(messages);
            new_transcript();
            ui_clear_screen();
            print_banner();
            printf("%sContext cleared.%s\n\n", COL(GREEN), COL(RESET));
        }
    } else if (!strcmp(cmd, "/save")) {
        cmd_save(arg, messages);
    } else if (!strcmp(cmd, "/load")) {
        cmd_load(arg, messages);
    } else if (!strcmp(cmd, "/export")) {
        char *arg2 = strtok(NULL, " \t");
        cmd_export(arg, arg2);
	} else if (!strcmp(cmd, "/download")) {
        char *arg2 = strtok(NULL, " \t");
        cmd_download(arg, arg2);	
    } else if (!strcmp(cmd, "/search")) {
        if (!arg) {
            printf("Web search: %s%s%s, scope: %s%s%s  %s(off | auto | always)%s\n\n",
                   COL(BOLD), search_mode_name(), COL(RESET),
                   COL(BOLD), app.scope == SCOPE_PAPERS ? "papers" : "web", COL(RESET),
                   COL(DIM), COL(RESET));
        } else if (!strcmp(arg, "off") || !strcmp(arg, "auto") || !strcmp(arg, "on") || !strcmp(arg, "always")) {
            app.search_mode = !strcmp(arg, "off") ? SEARCH_OFF :
                              !strcmp(arg, "always") ? SEARCH_ALWAYS : SEARCH_AUTO;
            printf("%sWeb search: %s%s\n", COL(GREEN), search_mode_name(), COL(RESET));
            if (app.search_mode != SEARCH_OFF && !strcmp(app.effort, "minimal"))
                printf("%s(effort \"minimal\" is raised to \"low\" while search is on)%s\n", COL(DIM), COL(RESET));
            printf("\n");
        } else {
            printf("%sUse: /search off | auto | always%s\n\n", COL(RED), COL(RESET));
        }
    } else if (!strcmp(cmd, "/scope")) {
        if (!arg) {
            printf("Search scope: %s%s%s  %s(web | papers)%s\n\n", COL(BOLD),
                   app.scope == SCOPE_PAPERS ? "papers" : "web", COL(RESET), COL(DIM), COL(RESET));
        } else if (!strcmp(arg, "web") || !strcmp(arg, "papers")) {
            app.scope = !strcmp(arg, "papers") ? SCOPE_PAPERS : SCOPE_WEB;
            printf("%sSearch scope: %s%s\n", COL(GREEN), arg, COL(RESET));
            if (app.scope == SCOPE_PAPERS)
                printf("%s(only %d academic sites such as arXiv, PubMed, Nature, IEEE, ACM)%s\n",
                       COL(DIM), NPAPER_DOMAINS, COL(RESET));
            if (app.search_mode == SEARCH_OFF)
                printf("%s(search is off: use /search auto to enable it)%s\n", COL(YELLOW), COL(RESET));
            printf("\n");
        } else {
            printf("%sUse: /scope web | papers%s\n\n", COL(RED), COL(RESET));
        }
    } else if (!strcmp(cmd, "/model")) {
        if (!arg) {
            printf("\n%sCurrent model:%s %s\n", COL(BOLD), COL(RESET), app.model);
            for (int i = 0; i < NPRESETS; i++)
                printf("  %s%d)%s %s%s\n", COL(CYAN), i + 1, COL(RESET), PRESETS[i],
                       strcmp(PRESETS[i], app.model) == 0 ? "  *" : "");
            printf("%sUse /model <number> or /model <vendor/model-id> (see openrouter.ai/models).%s\n\n", COL(DIM), COL(RESET));
        } else {
            char *end;
            long idx = strtol(arg, &end, 10);
            const char *name = (*end == '\0' && idx >= 1 && idx <= NPRESETS) ? PRESETS[idx - 1] : arg;
            if (!set_model(name)) {
                printf("%sInvalid model name.%s\n\n", COL(RED), COL(RESET));
            } else {
                printf("%sModel set to %s%s%s\n", COL(GREEN), COL(BOLD), app.model, COL(RESET));
                if (!strchr(name, '/'))
                    printf("%s(no vendor given, so \"openai/\" was added; OpenRouter ids look like vendor/model)%s\n",
                           COL(DIM), COL(RESET));
                printf("\n");
            }
        }
    } else if (!strcmp(cmd, "/effort")) {
        int found = 0;
        if (arg)
            for (int i = 0; i < NEFFORTS; i++)
                if (!strcmp(arg, EFFORTS[i])) found = 1;
        if (!arg) {
            printf("Effort: %s%s%s  %s(minimal | low | medium | high | off)%s\n\n",
                   COL(BOLD), app.effort, COL(RESET), COL(DIM), COL(RESET));
        } else if (!found) {
            printf("%sUnknown level. Use: minimal, low, medium, high, off.%s\n\n", COL(RED), COL(RESET));
        } else {
            snprintf(app.effort, sizeof app.effort, "%s", arg);
            printf("%sEffort set to %s%s\n", COL(GREEN), app.effort, COL(RESET));
            if (!strcmp(arg, "minimal") && app.search_mode != SEARCH_OFF)
                printf("%s(raised to \"low\" while web search is on)%s\n", COL(DIM), COL(RESET));
            printf("\n");
        }
    } else {
        printf("%sUnknown command: %s. Type /help.%s\n\n", COL(RED), cmd, COL(RESET));
    }
    draw_status();
    return 1;
}

/* ------------------------------------------------------------------ */
/*  Line editor: arrows, history, cursor movement (no readline needed) */
/* ------------------------------------------------------------------ */
#define MAX_LINE    65536
#define MAX_HISTORY 500

static char **g_hist;
static int    g_hist_n;

static void hist_push(const char *s) {
    if (!*s) return;
    if (g_hist_n > 0 && !strcmp(g_hist[g_hist_n - 1], s)) return;   // no consecutive duplicates
    char *copy = strdup(s);
    if (!copy) return;
    if (g_hist_n == MAX_HISTORY) {
        free(g_hist[0]);
        memmove(g_hist, g_hist + 1, (MAX_HISTORY - 1) * sizeof *g_hist);
        g_hist_n--;
    }
    char **g = realloc(g_hist, (size_t)(g_hist_n + 1) * sizeof *g_hist);
    if (!g) { free(copy); return; }
    g_hist = g;
    g_hist[g_hist_n++] = copy;
}

static int hist_path(char *out, size_t cap) {      // resolved once (avoids a mkdir per message)
    static char cached[600];
    static int state = -1;
    if (state < 0) {
        char dir[512];
        state = 0;
        if (!getenv("CHAT_NO_HISTORY") && chat_dir(dir, sizeof dir)) {
            int n = snprintf(cached, sizeof cached, "%s/history", dir);
            state = n > 0 && (size_t)n < sizeof cached;
        }
    }
    if (!state || strlen(cached) >= cap) return 0;
    strcpy(out, cached);
    return 1;
}

static void hist_load(void) {
    char path[600];
    if (!hist_path(path, sizeof path)) return;
    char *txt = read_file(path, 4u << 20);
    if (!txt) return;
    for (char *p = strtok(txt, "\n"); p; p = strtok(NULL, "\n")) {
        char *w = p;                                   // drop control characters in place
        for (char *r = p; *r; r++)
            if ((unsigned char)*r >= 0x20 && *r != 0x7f) *w++ = *r;
        *w = '\0';
        hist_push(p);
    }
    free(txt);
}

static void hist_save(void) {
    char path[600];
    if (!hist_path(path, sizeof path)) return;
    Buf b = {0};
    for (int i = 0; i < g_hist_n; i++) {
        buf_append(&b, g_hist[i], strlen(g_hist[i]));
        buf_append(&b, "\n", 1);
    }
    write_file_atomic(path, b.p ? b.p : "");
    free(b.p);
}

// O(1) per message: append the new line. The file is compacted by hist_save() on exit.
static void hist_add(const char *s) {
    if (!*s || (g_hist_n > 0 && !strcmp(g_hist[g_hist_n - 1], s))) return;
    hist_push(s);
    char path[600];
    if (!hist_path(path, sizeof path)) return;
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "a");
    if (!f) { close(fd); return; }
    fputs(s, f);
    fputc('\n', f);
    fclose(f);
}

/* ---- UTF-8 helpers: the cursor moves by character, not by byte ---- */
static size_t u8_prev(const char *b, size_t pos) {
    if (pos == 0) return 0;
    pos--;
    while (pos > 0 && ((unsigned char)b[pos] & 0xC0) == 0x80) pos--;
    return pos;
}

static size_t u8_next(const char *b, size_t len, size_t pos) {
    if (pos >= len) return len;
    pos++;
    while (pos < len && ((unsigned char)b[pos] & 0xC0) == 0x80) pos++;
    return pos;
}

static size_t u8_decode(const char *s, size_t n, uint32_t *cp) {
    unsigned char c = (unsigned char)s[0];
    size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (len > n) len = 1;
    if (len == 1) { *cp = c; return 1; }
    uint32_t v = c & (0xFFu >> (len + 1));
    for (size_t i = 1; i < len; i++) v = (v << 6) | ((unsigned char)s[i] & 0x3F);
    *cp = v;
    return len;
}

// Terminal columns taken by one character (wide CJK/emoji = 2, combining marks = 0)
static int cp_width(uint32_t c) {
    if (c < 0x300) return 1;
    if ((c >= 0x300 && c <= 0x36F) || (c >= 0x200B && c <= 0x200F) ||
        (c >= 0xFE00 && c <= 0xFE0F) || c == 0xFEFF) return 0;
    if ((c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) ||
        (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE6F) || (c >= 0xFF00 && c <= 0xFF60) ||
        (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1F64F) ||
        (c >= 0x1F900 && c <= 0x1F9FF) || (c >= 0x20000 && c <= 0x3FFFD)) return 2;
    return 1;
}

static int text_width(const char *b, size_t n) {
    int w = 0;
    for (size_t i = 0; i < n;) {
        uint32_t cp;
        size_t l = u8_decode(b + i, n - i, &cp);
        w += cp_width(cp);
        i += l;
    }
    return w;
}

/* ---- Editing state and redraw ---- */
typedef struct {
    char       *buf;
    size_t      len, cap, pos;      // bytes; pos = cursor
    const char *prompt;
    int         plen;               // visible width of the prompt
    int         old_pos_w, old_rows;
} Edit;

#define APPEND(b, s) buf_append((b), (s), strlen(s))

// Redraws the whole input (it may wrap over several rows) without ever touching the status bar row
static void edit_refresh(Edit *E) {
    int cols = g_cols > 1 ? g_cols : 80;
    int len_w = text_width(E->buf, E->len);
    int pos_w = text_width(E->buf, E->pos);
    int rows = (E->plen + len_w + cols - 1) / cols;
    if (rows < 1) rows = 1;
    int rpos = (E->plen + E->old_pos_w + cols) / cols;   // row the cursor was on
    int old_rows = E->old_rows;
    E->old_rows = rows;

    Buf o = {0};
    char tmp[48];
    if (old_rows - rpos > 0) {
        snprintf(tmp, sizeof tmp, "\033[%dB", old_rows - rpos);
        APPEND(&o, tmp);
    }
    for (int j = 0; j < old_rows - 1; j++) APPEND(&o, "\r\033[0K\033[1A");
    APPEND(&o, "\r\033[0K");
    APPEND(&o, E->prompt);
    buf_append(&o, E->buf, E->len);

    // Cursor at the very end of a completely full row: force the wrap to the next row
    if (E->pos > 0 && E->pos == E->len && (E->plen + len_w) % cols == 0) {
        APPEND(&o, "\n\r");
        rows++;
        if (rows > E->old_rows) E->old_rows = rows;
    }
    int rpos2 = (E->plen + pos_w + cols) / cols;
    if (rows - rpos2 > 0) {
        snprintf(tmp, sizeof tmp, "\033[%dA", rows - rpos2);
        APPEND(&o, tmp);
    }
    int col = (E->plen + pos_w) % cols;
    if (col) {
        snprintf(tmp, sizeof tmp, "\r\033[%dC", col);
        APPEND(&o, tmp);
    } else {
        APPEND(&o, "\r");
    }
    E->old_pos_w = pos_w;

    if (o.p) fwrite(o.p, 1, o.len, stdout);
    fflush(stdout);
    free(o.p);
}

static void edit_insert(Edit *E, const char *s, size_t n) {
    if (E->len + n >= MAX_LINE) return;
    if (E->len + n + 1 > E->cap) {
        size_t cap = E->cap * 2;
        while (cap < E->len + n + 1) cap *= 2;
        char *g = realloc(E->buf, cap);
        if (!g) return;
        E->buf = g;
        E->cap = cap;
    }
    memmove(E->buf + E->pos + n, E->buf + E->pos, E->len - E->pos);
    memcpy(E->buf + E->pos, s, n);
    E->len += n;
    E->pos += n;
    E->buf[E->len] = '\0';
}

static void edit_delete(Edit *E, size_t a, size_t b) {     // remove bytes [a, b), cursor goes to a
    if (a >= b) return;
    memmove(E->buf + a, E->buf + b, E->len - b);
    E->len -= b - a;
    E->buf[E->len] = '\0';
    E->pos = a;
}

static void edit_set(Edit *E, const char *s) {
    E->len = E->pos = 0;
    E->buf[0] = '\0';
    edit_insert(E, s, strlen(s));
}

static size_t word_left(const Edit *E) {
    size_t p = E->pos;
    while (p > 0 && isspace((unsigned char)E->buf[p - 1])) p--;
    while (p > 0 && !isspace((unsigned char)E->buf[p - 1])) p--;
    return p;
}

static size_t word_right(const Edit *E) {
    size_t p = E->pos;
    while (p < E->len && isspace((unsigned char)E->buf[p])) p++;
    while (p < E->len && !isspace((unsigned char)E->buf[p])) p++;
    return p;
}

/* ---- Keyboard input ---- */
enum { K_NONE = 0, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_DEL, K_WLEFT, K_WRIGHT, K_WBACK };

// Returns a byte (0-255), -1 on EOF/error, -2 on timeout, -3 if interrupted by a signal
static int read_byte(int timeout_ms) {
    if (g_pend_head < g_pend_len) {                 // typed while the last reply streamed
        unsigned char k = g_pending[g_pend_head++];
        if (g_pend_head == g_pend_len) g_pend_head = g_pend_len = 0;
        return k;
    }
    if (timeout_ms >= 0) {
        struct pollfd p = { STDIN_FILENO, POLLIN, 0 };
        int r = poll(&p, 1, timeout_ms);
        if (r == 0) return -2;
        if (r < 0) return errno == EINTR ? -3 : -1;
    }
    unsigned char c;
    ssize_t n = read(STDIN_FILENO, &c, 1);
    if (n == 1) return c;
    if (n < 0 && errno == EINTR) return -3;
    return -1;
}

// Called right after an ESC byte; decodes arrow/Home/End/Delete/word-jump sequences
static int read_escape(void) {
    int c = read_byte(40);
    if (c < 0) return K_NONE;                       // a lone ESC key press
    if (c == 'b') return K_WLEFT;                   // Alt+B / Alt+F
    if (c == 'f') return K_WRIGHT;
    if (c == 0x7f || c == 0x08) return K_WBACK;     // Alt+Backspace
    if (c != '[' && c != 'O') return K_NONE;

    char seq[16];
    int n = 0;
    for (;;) {
        c = read_byte(40);
        if (c < 0) return K_NONE;
        if (n < 15) seq[n++] = (char)c;
        if (c >= 0x40 && c <= 0x7e) break;          // final byte of the sequence
    }
    seq[n] = '\0';

    if (!strcmp(seq, "A")) return K_UP;
    if (!strcmp(seq, "B")) return K_DOWN;
    if (!strcmp(seq, "C")) return K_RIGHT;
    if (!strcmp(seq, "D")) return K_LEFT;
    if (!strcmp(seq, "H") || !strcmp(seq, "1~") || !strcmp(seq, "7~")) return K_HOME;
    if (!strcmp(seq, "F") || !strcmp(seq, "4~") || !strcmp(seq, "8~")) return K_END;
    if (!strcmp(seq, "3~")) return K_DEL;
    if (!strcmp(seq, "1;5C") || !strcmp(seq, "1;3C") || !strcmp(seq, "5C")) return K_WRIGHT;
    if (!strcmp(seq, "1;5D") || !strcmp(seq, "1;3D") || !strcmp(seq, "5D")) return K_WLEFT;
    return K_NONE;
}

static void hist_nav(Edit *E, int dir, int *hidx, char **draft) {
    if (g_edit_no_history) return;
    if (dir < 0) {
        if (*hidx == 0) return;
        if (*hidx == g_hist_n) { free(*draft); *draft = strdup(E->buf); }   // remember what was being typed
        (*hidx)--;
        edit_set(E, g_hist[*hidx]);
    } else {
        if (*hidx >= g_hist_n) return;
        (*hidx)++;
        edit_set(E, *hidx == g_hist_n ? (*draft ? *draft : "") : g_hist[*hidx]);
    }
}

// Reads one line with full editing. Returns NULL on Ctrl+D with an empty line.
// Ctrl+C cancels the current line (returns an empty string).
static char *edit_line_init(const char *prompt, int plen, const char *initial) {
    Edit E = { .cap = 256, .prompt = prompt, .plen = plen };
    E.buf = malloc(E.cap);
    if (!E.buf) return NULL;
    E.buf[0] = '\0';
    if (initial && *initial) edit_insert(&E, initial, strlen(initial));

    char *draft = NULL, *result = NULL;
    int hidx = g_hist_n, done = 0;

    term_set(TM_RAW);
    if (g_resized) ui_handle_resize();
    if (g_repaint) ui_repaint();            // resized while a reply was streaming
    edit_refresh(&E);

    while (!done) {
        int c = read_byte(-1);
        if (c == -3) {                               // signal: window resized
            if (g_resized) ui_handle_resize();
            if (g_repaint) {
                ui_repaint();
                E.old_rows = 0;             // the input line is no longer on screen
                E.old_pos_w = 0;
            }
            edit_refresh(&E);
            continue;
        }
        if (c == -1) { done = 1; break; }            // input closed

        int key = K_NONE;
        if (c == 0x1b) key = read_escape();

        if (c == '\r' || c == '\n') {
            E.pos = E.len;
            edit_refresh(&E);
            fputc('\n', stdout);
            fflush(stdout);
            result = E.buf;
            E.buf = NULL;
            done = 1;
            continue;
        } else if (c == 3) {                          // Ctrl+C: cancel this line
            E.pos = E.len;
            edit_refresh(&E);
            fputs("^C\n", stdout);
            fflush(stdout);
            result = strdup("");
            done = 1;
            continue;
        } else if (c == 4) {                          // Ctrl+D: quit on an empty line, else delete
            if (E.len == 0) { done = 1; continue; }
            edit_delete(&E, E.pos, u8_next(E.buf, E.len, E.pos));
        } else if (c == 1 || key == K_HOME) {
            E.pos = 0;
        } else if (c == 5 || key == K_END) {
            E.pos = E.len;
        } else if (c == 2 || key == K_LEFT) {
            E.pos = u8_prev(E.buf, E.pos);
        } else if (c == 6 || key == K_RIGHT) {
            E.pos = u8_next(E.buf, E.len, E.pos);
        } else if (key == K_WLEFT) {
            E.pos = word_left(&E);
        } else if (key == K_WRIGHT) {
            E.pos = word_right(&E);
        } else if (c == 16 || key == K_UP) {
            hist_nav(&E, -1, &hidx, &draft);
        } else if (c == 14 || key == K_DOWN) {
            hist_nav(&E, +1, &hidx, &draft);
        } else if (key == K_DEL) {
            edit_delete(&E, E.pos, u8_next(E.buf, E.len, E.pos));
        } else if (c == 127 || c == 8) {              // Backspace
            edit_delete(&E, u8_prev(E.buf, E.pos), E.pos);
        } else if (key == K_WBACK || c == 23) {       // Ctrl+W / Alt+Backspace: delete previous word
            edit_delete(&E, word_left(&E), E.pos);
        } else if (c == 11) {                         // Ctrl+K: delete to end of line
            edit_delete(&E, E.pos, E.len);
        } else if (c == 21) {                         // Ctrl+U: delete to start of line
            edit_delete(&E, 0, E.pos);
        } else if (c == 15) {                         // Ctrl+O: thinking / search details
            g_show_details = !g_show_details;
            draw_status();
        } else if (c == 12) {                         // Ctrl+L: clear the screen, keep the line
            ui_clear_screen();
            draw_status();
            E.old_rows = 0;
            E.old_pos_w = 0;
        } else if (c == '\t') {
            edit_insert(&E, " ", 1);
        } else if (c >= 0x20 && c != 0x1b) {          // printable, possibly multi-byte UTF-8
            char ch[4];
            size_t n = 0;
            ch[n++] = (char)c;
            size_t need = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 :
                          (c >= 0xE0 && c <= 0xEF) ? 3 : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
            for (; need && n < need; n++) {
                int d = read_byte(50);
                if (d < 0 || (d & 0xC0) != 0x80) break;
                ch[n] = (char)d;
            }
            if (need && n == need) edit_insert(&E, ch, n);
        }

        // While a paste is still arriving, redraw once at the end instead of per character
        struct pollfd pf = { STDIN_FILENO, POLLIN, 0 };
        if (poll(&pf, 1, 0) <= 0) edit_refresh(&E);
    }

    term_set(TM_COOKED);
    free(draft);
    free(E.buf);
    return result;
}

static char *edit_line(const char *prompt, int plen) {
    return edit_line_init(prompt, plen, NULL);
}

/* ------------------------------------------------------------------ */
/*  main                                                               */
/* ------------------------------------------------------------------ */
int main(int argc, char **argv) {
    const char *api_key = getenv("OPENROUTER_API_KEY");
    if (!api_key || !*api_key) {
        fprintf(stderr, "Error: Please set the OPENROUTER_API_KEY environment variable.\n"
                        "       (create a key at https://openrouter.ai/keys)\n");
        return 1;
    }
    if (argc > 1 && !set_model(argv[1]))
        fprintf(stderr, "Warning: ignoring invalid model name \"%s\", using %s.\n", argv[1], app.model);

    const char *base = getenv("OPENROUTER_BASE_URL");
    if (!base || !*base) base = DEFAULT_BASE_URL;
    size_t bl = strlen(base);
    while (bl > 0 && base[bl - 1] == '/') bl--;
    snprintf(g_url, sizeof g_url, "%.*s/chat/completions", (int)bl, base);

    // Both handlers without SA_RESTART so getline() returns EINTR at the prompt
    struct sigaction sa = {0};
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_sigint;
    sigaction(SIGINT, &sa, NULL);
    sa.sa_handler = on_sigwinch;
    sigaction(SIGWINCH, &sa, NULL);
    sa.sa_handler = on_fatal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        fprintf(stderr, "Error: Failed to initialize libcurl.\n");
        return 1;
    }
    CURL *curl = curl_easy_init();
    if (!curl) {
        fprintf(stderr, "Error: Failed to create CURL handle.\n");
        curl_global_cleanup();
        return 1;
    }

    char auth_header[512];
    snprintf(auth_header, sizeof auth_header, "Authorization: Bearer %s", api_key);
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, auth_header);
    headers = curl_slist_append(headers, "Accept: text/event-stream");
    headers = curl_slist_append(headers, "Cache-Control: no-cache");
    headers = curl_slist_append(headers, "X-Title: C Streaming Chatbot");   // names the app on OpenRouter's dashboard

    curl_easy_setopt(curl, CURLOPT_URL, g_url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_curl_write);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, on_curl_progress);
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 1024L);
    curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    const char *ca_file = getenv("SSL_CERT_FILE");
    if (ca_file && *ca_file) curl_easy_setopt(curl, CURLOPT_CAINFO, ca_file);

    char today[16];
    time_t tnow = time(NULL);
    strftime(today, sizeof today, "%Y-%m-%d", localtime(&tnow));
    char sys_prompt[640];
    snprintf(sys_prompt, sizeof sys_prompt,
             "You are a helpful assistant. Today's date is %s. "
             "You can search the web. For questions about recent developments, current events, "
             "research or anything that may have changed lately, search first, prefer primary "
             "sources (papers, official pages), and cite them. When the topic is research, include "
             "the most relevant papers with titles and links where possible.", today);

    cJSON *messages = cJSON_CreateArray();
    cJSON *sys_msg = cJSON_CreateObject();
    cJSON_AddStringToObject(sys_msg, "role", "system");
    cJSON_AddStringToObject(sys_msg, "content", sys_prompt);
    snprintf(g_sys_default, sizeof g_sys_default, "%s", sys_prompt);
    cJSON_AddItemToArray(messages, sys_msg);
    g_transcript = cJSON_CreateArray();

    // ---- Terminal UI setup ----
    g_ui = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
    int use_editor = g_ui && tcgetattr(STDIN_FILENO, &g_orig_tio) == 0;
    g_use_editor = use_editor;
    g_have_tio = use_editor;
    if (use_editor) hist_load();
    if (g_ui) {
        ui_query_size();
        atexit(ui_shutdown);
        ui_clear_screen();
        ui_apply_layout();
        printf("\033[1;1H");
    }
    print_banner();

    char  *line = NULL;
    size_t cap = 0;
    int    show_prompt = 1, quit = 0;

    while (!quit) {
        if (g_resized) ui_handle_resize();
        ssize_t n;
        if (use_editor) {
            char prompt[64];
            snprintf(prompt, sizeof prompt, "%sYou:%s ", COL(BOLD GREEN), COL(RESET));
            char *l = edit_line(prompt, 5);
            if (!l) { printf("\nExiting.\n"); break; }        // Ctrl+D on an empty line
            size_t ll = strlen(l), need = ll + 1 < 16 ? 16 : ll + 1;
            if (need > cap) {
                char *g = realloc(line, need);
                if (!g) { free(l); break; }
                line = g;
                cap = need;
            }
            memcpy(line, l, ll + 1);
            free(l);
            n = (ssize_t)ll;
        } else {
            if (show_prompt) {
                printf("%sYou:%s ", COL(BOLD GREEN), COL(RESET));
                fflush(stdout);
            }
            show_prompt = 1;

            errno = 0;
            n = getline(&line, &cap, stdin);
            if (n < 0) {
                if (ferror(stdin) && errno == EINTR && !g_interrupted) {
                    clearerr(stdin);        // signal at the prompt: keep waiting
                    show_prompt = 0;
                    continue;
                }
                printf("\nExiting.\n");      // EOF or Ctrl+C at the prompt
                break;
            }
        }
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';

        if (!*line) continue;
        if (use_editor) hist_add(line);
        snprintf(g_cur_cmd, sizeof g_cur_cmd, "%s", line);
        if (!strcmp(line, "exit") || !strcmp(line, "quit")) strcpy(line, "/exit");
        int handled = handle_command(line, messages, &quit);
        snprintf(g_prev_cmd, sizeof g_prev_cmd, "%s", g_cur_cmd);
        if (handled) continue;

        cJSON *user_msg = cJSON_CreateObject();
        cJSON_AddStringToObject(user_msg, "role", "user");
        cJSON_AddStringToObject(user_msg, "content", line);
        cJSON_AddItemToArray(messages, user_msg);

        trim_history(messages, MAX_HISTORY_MSGS);
        app.msgs = cJSON_GetArraySize(messages) - 1;

        char *reply = NULL;
        cJSON *srcs = NULL;
        term_set(TM_QUIET);
        int sent = send_streaming_turn(curl, messages, &reply, &srcs);
        term_set(TM_COOKED);
        if (sent) {
            cJSON *asst = cJSON_CreateObject();
            cJSON_AddStringToObject(asst, "role", "assistant");
            cJSON_AddStringToObject(asst, "content", reply);
            cJSON_AddItemToArray(messages, asst);
            transcript_add("user", line, NULL);
            transcript_add("assistant", reply, srcs);
            free(reply);
        } else {
            cJSON_DeleteItemFromArray(messages, cJSON_GetArraySize(messages) - 1);
            g_repaint = 0;              // keep the error message on screen
        }
        app.msgs = cJSON_GetArraySize(messages) - 1;
        draw_status();
        putchar('\n');
    }

    if (use_editor) hist_save();        // compact the append-only history file
    free(line);
    cJSON_Delete(messages);
    cJSON_Delete(g_transcript);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (g_multi) curl_multi_cleanup(g_multi);
    curl_global_cleanup();
    return 0;
}
