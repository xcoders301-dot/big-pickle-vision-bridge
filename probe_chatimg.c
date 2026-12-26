/* probe_chatimg - native aarch64 helper: extract base64 chat images from
 * opencode's SQLite DB, write them as image files, and optionally run readimg.
 *
 * Build: gcc -O2 -Wall -Wextra -o probe-chatimg probe_chatimg.c -ldl
 */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/wait.h>
#include <dlfcn.h>

#define DB_PATH "/root/.local/share/opencode/opencode.db"
#define OUT_DIR "/tmp/opencode"

typedef struct sqlite3 sqlite3;
typedef struct sqlite3_stmt sqlite3_stmt;
typedef int (*sqlite3_open_v2_t)(const char *, sqlite3 **, int, const char *);
typedef int (*sqlite3_prepare_v2_t)(sqlite3 *, const char *, int, sqlite3_stmt **, const char **);
typedef int (*sqlite3_step_t)(sqlite3_stmt *);
typedef const unsigned char *(*sqlite3_column_text_t)(sqlite3_stmt *, int);
typedef int (*sqlite3_column_bytes_t)(sqlite3_stmt *, int);
typedef int (*sqlite3_finalize_t)(sqlite3_stmt *);
typedef int (*sqlite3_close_t)(sqlite3 *);
typedef const char *(*sqlite3_errmsg_t)(sqlite3 *);

#define SQLITE_OPEN_READONLY 0x00000001
#define SQLITE_ROW 100
#define SQLITE_DONE 101

static sqlite3_open_v2_t s_open;
static sqlite3_prepare_v2_t s_prepare;
static sqlite3_step_t s_step;
static sqlite3_column_text_t s_col_text;
static sqlite3_column_bytes_t s_col_bytes;
static sqlite3_finalize_t s_finalize;
static sqlite3_close_t s_close;
static sqlite3_errmsg_t s_errmsg;

static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    exit(1);
}

/* Parse a JSON string starting at *pp (which points to '"'). */
static char *parse_json_string(const char **pp, const char *end) {
    if (*pp >= end || **pp != '"') return NULL;
    (*pp)++;
    size_t cap = 64, n = 0;
    char *out = malloc(cap);
    if (!out) die("out of memory");
    while (*pp < end && **pp != '"') {
        char c = *(*pp)++;
        if (c == '\\' && *pp < end) {
            c = *(*pp)++;
            if (c == 'u') { /* skip 4 hex digits */
                for (int i = 0; i < 4 && *pp < end; i++) (*pp)++;
                c = '?';
            } else if (c == 'n') c = '\n';
            else if (c == 't') c = '\t';
            else if (c == 'r') c = '\r';
        }
        if (n + 2 > cap) { cap *= 2; out = realloc(out, cap); if (!out) die("out of memory"); }
        out[n++] = c;
    }
    if (*pp < end && **pp == '"') (*pp)++;
    out[n] = '\0';
    return out;
}

/* Find value of "key" inside [start, end). Returns pointer to first byte of value. */
static const char *find_key(const char *start, const char *end, const char *key) {
    size_t klen = strlen(key);
    for (const char *p = start; p + klen + 3 <= end; p++) {
        if (*p != '"') continue;
        if (strncmp(p + 1, key, klen) != 0 || p[1 + klen] != '"') continue;
        const char *q = p + klen + 2;
        while (q < end && (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r')) q++;
        if (q < end && *q == ':') {
            q++;
            while (q < end && (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r')) q++;
            return q;
        }
    }
    return NULL;
}

static const char *skip_ws(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

static const char *find_matching(const char *p, const char *end, char open, char close) {
    if (p >= end || *p != open) return NULL;
    int depth = 0;
    int in_str = 0;
    for (; p < end; p++) {
        if (in_str) {
            if (*p == '\\') { p++; continue; }
            if (*p == '"') in_str = 0;
            continue;
        }
        if (*p == '"') in_str = 1;
        else if (*p == open) depth++;
        else if (*p == close && --depth == 0) return p;
    }
    return NULL;
}

static int b64val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static unsigned char *b64decode(const char *src, size_t len, size_t *outlen) {
    unsigned char *out = malloc(len * 3 / 4 + 4);
    if (!out) die("out of memory");
    size_t n = 0;
    int acc = 0, bits = 0;
    for (size_t i = 0; i < len; i++) {
        char c = src[i];
        if (c == '=' || c == '\r' || c == '\n' || c == ' ' || c == '\t') continue;
        int v = b64val(c);
        if (v < 0) continue;
        acc = (acc << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[n++] = (unsigned char)((acc >> bits) & 0xff);
        }
    }
    *outlen = n;
    return out;
}

typedef struct {
    char *seq;
    char *mime;
    char *data;
    size_t idx;
} img_t;

static void collect(const char *json, size_t len, img_t **arr, size_t *cnt, size_t *cap) {
    const char *end = json + len;
    const char *files = find_key(json, end, "files");
    if (!files || files >= end || *files != '[') return;
    const char *arr_end = find_matching(files, end, '[', ']');
    if (!arr_end) return;
    const char *p = files + 1;
    while (p < arr_end) {
        p = skip_ws(p, arr_end);
        if (*p != '{') { p++; continue; }
        const char *obj_end = find_matching(p, arr_end, '{', '}');
        if (!obj_end) break;
        const char *dv = find_key(p + 1, obj_end, "data");
        const char *mv = find_key(p + 1, obj_end, "mime");
        if (dv && mv && *dv == '"' && *mv == '"') {
            char *data = parse_json_string(&dv, obj_end);
            char *mime = parse_json_string(&mv, obj_end);
            if (data && mime && strncmp(mime, "image/", 6) == 0) {
                if (*cnt == *cap) {
                    *cap = *cap ? *cap * 2 : 8;
                    *arr = realloc(*arr, *cap * sizeof(img_t));
                    if (!*arr) die("out of memory");
                }
                (*arr)[*cnt].data = data;
                (*arr)[*cnt].mime = mime;
                (*arr)[*cnt].seq = NULL;
                (*arr)[*cnt].idx = 0;
                (*cnt)++;
            } else {
                free(data); free(mime);
            }
        }
        p = obj_end + 1;
    }
}

static char *write_image(const char *seq, size_t idx, const char *mime, const char *b64, size_t b64len) {
    size_t rawlen = 0;
    unsigned char *raw = b64decode(b64, b64len, &rawlen);
    const char *ext = "jpg";
    if (rawlen >= 8 && memcmp(raw, "\x89PNG\r\n\x1a\n", 8) == 0) ext = "png";
    else if (rawlen >= 3 && raw[0] == 0xff && raw[1] == 0xd8 && raw[2] == 0xff) ext = "jpg";
    else if (strstr(mime, "webp")) ext = "webp";
    char path[512];
    snprintf(path, sizeof(path), "%s/chat_img_seq%s_%zu.%s", OUT_DIR, seq, idx, ext);
    FILE *f = fopen(path, "wb");
    if (!f) die("cannot write %s", path);
    fwrite(raw, 1, rawlen, f);
    fclose(f);
    free(raw);
    return strdup(path);
}

int main(int argc, char **argv) {
    int all = 0, no_read = 0;
    const char *prompt = "Deskripsikan isi gambar ini secara singkat.";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--all") == 0) all = 1;
        else if (strcmp(argv[i], "--no-read") == 0) no_read = 1;
        else if (argv[i][0] != '-') prompt = argv[i];
    }

    void *lh = dlopen("libsqlite3.so.0", RTLD_NOW);
    if (!lh) die("cannot load libsqlite3.so.0: %s", dlerror());
    s_open = (sqlite3_open_v2_t)dlsym(lh, "sqlite3_open_v2");
    s_prepare = (sqlite3_prepare_v2_t)dlsym(lh, "sqlite3_prepare_v2");
    s_step = (sqlite3_step_t)dlsym(lh, "sqlite3_step");
    s_col_text = (sqlite3_column_text_t)dlsym(lh, "sqlite3_column_text");
    s_col_bytes = (sqlite3_column_bytes_t)dlsym(lh, "sqlite3_column_bytes");
    s_finalize = (sqlite3_finalize_t)dlsym(lh, "sqlite3_finalize");
    s_close = (sqlite3_close_t)dlsym(lh, "sqlite3_close");
    s_errmsg = (sqlite3_errmsg_t)dlsym(lh, "sqlite3_errmsg");
    if (!s_open || !s_prepare || !s_step || !s_col_text || !s_col_bytes || !s_finalize || !s_close)
        die("missing sqlite3 symbols");

    sqlite3 *db = NULL;
    if (s_open(DB_PATH, &db, SQLITE_OPEN_READONLY, NULL) != 0)
        die("cannot open %s: %s", DB_PATH, db ? s_errmsg(db) : "?");

    const char *sid = getenv("OPENCODE_SESSION_ID");
    const char *sql = "select seq, data from session_message where type='user'";
    sqlite3_stmt *stmt = NULL;
    if (sid && *sid) {
        char *q = NULL;
        if (asprintf(&q, "%s and session_id='%s' order by cast(seq as integer)", sql, sid) < 0)
            die("out of memory");
        if (s_prepare(db, q, -1, &stmt, NULL) != 0) die("sqlite prepare: %s", s_errmsg(db));
        free(q);
    } else {
        char q[512];
        snprintf(q, sizeof(q), "%s order by cast(seq as integer)", sql);
        if (s_prepare(db, q, -1, &stmt, NULL) != 0) die("sqlite prepare: %s", s_errmsg(db));
    }

    img_t *imgs = NULL;
    size_t cnt = 0, cap = 0;
    while (s_step(stmt) == SQLITE_ROW) {
        const unsigned char *st = s_col_text(stmt, 0);
        const unsigned char *dt = s_col_text(stmt, 1);
        int dlen = s_col_bytes(stmt, 1);
        if (!st || !dt || dlen <= 0) continue;
        size_t before = cnt;
        collect((const char *)dt, (size_t)dlen, &imgs, &cnt, &cap);
        for (size_t i = before; i < cnt; i++) {
            imgs[i].seq = strdup((const char *)st);
            imgs[i].idx = i - before;
        }
    }
    s_finalize(stmt);
    s_close(db);

    if (cnt == 0) {
        fprintf(stderr, "Tidak ada gambar base64 di sesi ini.\n");
        return 1;
    }

    size_t start = all ? 0 : cnt - 1;
    int rc = 0;
    for (size_t i = start; i < cnt; i++) {
        char *path = write_image(imgs[i].seq, imgs[i].idx, imgs[i].mime, imgs[i].data, strlen(imgs[i].data));
        printf("seq=%s -> %s\n", imgs[i].seq, path);
        fflush(stdout);
        if (!no_read) {
            pid_t pid = fork();
            if (pid == 0) {
                char *args[] = { "readimg", path, (char *)prompt, NULL };
                execvp("readimg", args);
                _exit(127);
            } else if (pid > 0) {
                int status = 0;
                waitpid(pid, &status, 0);
                if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) rc = 1;
            } else die("fork failed");
        }
        free(path);
    }
    for (size_t i = 0; i < cnt; i++) { free(imgs[i].seq); free(imgs[i].mime); free(imgs[i].data); }
    free(imgs);
    return rc;
}
