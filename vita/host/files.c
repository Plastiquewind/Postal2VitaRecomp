/* Windows files over two folders: the player's copy of the game, which is only read, and a data folder that gets
 * every change and hides the game's file of the same name. The game sees one drive, C:\Postal2. Names keep their case:
 * the file systems this runs on (the Vita's, and Windows drives under WSL) ignore it. */
#include "shim.h"
#include "blocks.h"
#include "fast_save.h"
#include "sound_later.h"
#include "texts.h"
#include "gate.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __vita__
#include <psp2/kernel/sysmem.h>
#endif

#define ROOT "C:\\Postal2\\"
static char game_root[256], data_root[256];
char guest_directory[260] = ROOT "System\\";

/* A start straight into a level needs other files than one into the menu, so each kind has its own list for reading ahead.
 * The game takes a level only as the first word after its own name. */
static int starts_in_level(const char *line)
{
    const char *word = strchr(line, ' ');
    if (word) word += strspn(word, " ");
    return word && *word && *word != '-';
}

void files_init(const char *game, const char *data, const char *line)
{
    snprintf(game_root, sizeof game_root, "%s", game);
    snprintf(data_root, sizeof data_root, "%s", data);
    mkdir(data_root, 0777);
    texts_start(game_root, data_root);
    char list[300];
    snprintf(list, sizeof list, "%s/%s", data_root, starts_in_level(line) ? "level.list" : "start.list");
    blocks_start(game_root, list);
}

/* ---------------------------------------------------------------- folders */
/* The engine looks for each file in all of its folders, and asking the card takes about 2 ms. So folders are listed
 * once. Nothing but this program changes the data folder, and then its lists are made again. */
typedef struct { char *name; uint32_t size, stamp; int is_folder; } entry;      /* stamp: when it was changed */
typedef struct folder { struct folder *next; char *path; int in_data, count; entry *entries; } folder;
static folder *folders;

static int by_entry(const void *a, const void *b) { return strcasecmp(((const entry *)a)->name, ((const entry *)b)->name); }
static const folder *folder_of(const char *path)
{
    for (folder *f = folders; f; f = f->next) if (!strcasecmp(f->path, path)) return f;
    folder *f = calloc(1, sizeof *f);
    DIR *d = opendir(path);
    size_t n = strlen(data_root);
    int room = 0;
    f->path = strdup(path);
    f->in_data = !strncasecmp(path, data_root, n) && (!path[n] || path[n] == '/');
    f->next = folders;
    folders = f;
    if (!d) return f;
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (f->count == room) f->entries = realloc(f->entries, (size_t)(room = room ? 2 * room : 32) * sizeof *f->entries);
        entry *one = &f->entries[f->count];
#ifdef __vita__
        one->is_folder = SCE_S_ISDIR(e->d_stat.st_mode);
        one->size = (uint32_t)e->d_stat.st_size;
        const SceDateTime *t = &e->d_stat.st_mtime;
        one->stamp = ((((t->year * 12u + t->month) * 31u + t->day) * 24u + t->hour) * 60u + t->minute) * 60u + t->second;
#else
        char whole[900];
        struct stat s;
        snprintf(whole, sizeof whole, "%s/%s", path, e->d_name);
        if (stat(whole, &s)) continue;
        one->is_folder = S_ISDIR(s.st_mode);
        one->size = (uint32_t)s.st_size;
        one->stamp = (uint32_t)s.st_mtime;
#endif
        one->name = strdup(e->d_name);
        ++f->count;
    }
    closedir(d);
    if (f->count) qsort(f->entries, (size_t)f->count, sizeof *f->entries, by_entry);
    return f;
}
static void forget_data_folders(void)
{
    for (folder **at = &folders; *at;) {
        folder *f = *at;
        if (!f->in_data) { at = &f->next; continue; }
        *at = f->next;
        for (int i = 0; i < f->count; ++i) free(f->entries[i].name);
        free(f->entries);
        free(f->path);
        free(f);
    }
}
/* What is at this path of ours; NULL when nothing is. */
static const entry *entry_at(const char *path)
{
    static const entry itself = {(char *)"", 0, 0, 1};
    char parent[900];
    const char *slash = strrchr(path, '/');
    if (!slash || slash - path >= (int)sizeof parent) return NULL;
    if (!slash[1]) return &itself;
    snprintf(parent, sizeof parent, "%.*s", (int)(slash - path), path);
    const folder *f = folder_of(parent);
    const entry key = {(char *)(uintptr_t)(slash + 1), 0, 0, 0};
    return f->count ? bsearch(&key, f->entries, (size_t)f->count, sizeof key, by_entry) : NULL;
}

int files_stamp(const char *path, uint32_t *size, uint32_t *stamp)
{
    const entry *e = entry_at(path);
    if (!e || e->is_folder) return 0;
    *size = e->size;
    *stamp = e->stamp;
    return 1;
}

/* The full Windows path: from the current directory, without "." and "..". */
static void full_path(char *out, size_t size, const char *path)
{
    char joined[900];
    if (path[0] && path[1] == ':') snprintf(joined, sizeof joined, "%s", path);
    else if (path[0] == '\\' || path[0] == '/') snprintf(joined, sizeof joined, "C:%s", path);
    else snprintf(joined, sizeof joined, "%s%s", guest_directory, path);
    size_t n = 0;
    for (char *part = joined; *part;) {
        size_t length = strcspn(part, "\\/");
        if (length == 2 && part[0] == '.' && part[1] == '.') {
            if (n > 3) { --n; while (n > 0 && out[n - 1] != '\\') --n; }
        } else if (length && !(length == 1 && part[0] == '.') && n + length + 2 < size) {
            memcpy(out + n, part, length);
            n += length;
            if (part[length]) out[n++] = '\\';
        }
        part += length;
        if (*part) ++part;
    }
    out[n] = 0;
}

/* The part below the game's folder with '/' between names, or NULL for a path outside it. */
static char *relative(char *full, size_t size, const char *path)
{
    size_t n = strlen(ROOT);
    char *part;
    full_path(full, size, path);
    if (!strncasecmp(full, ROOT, n)) part = full + n;
    else if (!strncasecmp(full, ROOT, n - 1) && !full[n - 1]) part = full + n - 1;
    else return NULL;
    for (char *p = part; *p; ++p) if (*p == '\\') *p = '/';
    size_t length = strlen(part);
    if (length && part[length - 1] == '/') part[length - 1] = 0;
    return part;
}

static void make_folders(char *path)
{
    for (char *p = path + strlen(data_root) + 1; (p = strchr(p, '/')); ++p) { *p = 0; mkdir(path, 0777); *p = '/'; }
}

static int copy_file(const char *from, const char *to)
{
    static char buffer[0x10000];
    int in = open(from, O_RDONLY), out = in < 0 ? -1 : open(to, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    ssize_t n = -1;
    if (out >= 0)
        while ((n = read(in, buffer, sizeof buffer)) > 0)
            if (write(out, buffer, (size_t)n) != n) { n = -1; break; }
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    return n == 0 ? 0 : -1;
}

/* The game loads a save from a copy, LoadMe_0.usa, so that the next save can take the place of the file while the level still
 * reads from the old one. Copying 14 MB took 3.7 s on the Vita. So the copy is only noted: `stand_in` is its path and `lent`
 * the save's, and who reads the first gets the second. Before the save itself is written over, moved or deleted, it gets the
 * copy's name, which is quick, and those who read it go on there. */
static char stand_in[900], lent[900];
static void follow_save(const char *from, const char *to, int leave);     /* below, with the handles */
static void lend_ends(int save_changes, int keep)       /* or the copy is written to, moved or deleted; keep: its contents matter */
{
    char from[900], to[900];
    snprintf(from, sizeof from, "%s", lent);
    snprintf(to, sizeof to, "%s", stand_in);
    lent[0] = stand_in[0] = 0;
    int fine = 1;
    if (save_changes) {
        blocks_save_ends(from);
        unlink(to);
        follow_save(from, to, 1);
        fine = !rename(from, to) || !copy_file(from, to);
        follow_save(from, fine ? to : from, 0);
        if (fine && keep) fine = !copy_file(to, from);
    } else if (keep) fine = !copy_file(from, to);
    forget_data_folders();
    host_log("files: %s %s%s\n", from, save_changes ? "is now " : "stays, and has no more stand-in ", save_changes ? to : "");
    if (!fine) host_log("files: that failed, error %d\n", errno);
}

static int find_path(char *out, size_t size, const char *windows_path, int writing, int keep)
{
    char full[520], original[900];
    const char *name = relative(full, sizeof full, windows_path);
    if (!name) { host_log("path outside the game's folder: %s\n", windows_path); return 0; }
    snprintf(out, size, "%s/%s", data_root, name);
    if (lent[0]) {
        const int copy = !strcasecmp(out, stand_in);
        if (copy && !writing) { snprintf(out, size, "%s", lent); return 1; }
        if (writing && (copy || !strcasecmp(out, lent))) lend_ends(!copy, keep);
    }
    int changed = entry_at(out) != NULL;
    if (writing) {
        blocks_save_ends(out);
        make_folders(out);
        snprintf(original, sizeof original, "%s/%s", game_root, name);
        const entry *e = keep && !changed ? entry_at(original) : NULL;
        if (e && !e->is_folder) copy_file(original, out);
        forget_data_folders();              /* the caller makes the file */
        return 1;
    }
    if (changed) return 1;
    snprintf(out, size, "%s/%s", game_root, name);
    return entry_at(out) != NULL;
}

static uint32_t looks;
static uint64_t look_us;
int file_path(char *out, size_t size, const char *windows_path, int writing, int keep)
{
    uint64_t began = host_ticks_us();
    int found = find_path(out, size, windows_path, writing, keep);
    look_us += host_ticks_us() - began;
    ++looks;
    return found;
}

static int in_data(const char *path) { size_t n = strlen(data_root); return !strncmp(path, data_root, n) && path[n] == '/' && path[n + 1]; }

/* ------------------------------------------------------------------ handles */
enum { UNUSED, A_FILE, A_SEARCH, OTHER };
typedef struct { char name[256]; uint32_t size, attributes; uint64_t time; } found_file;
typedef struct {
    int kind, fd, next, count;
    found_file *found;
    int64_t at;             /* a file's position */
    uint32_t cached;        /* names the file in the cache; 0 when it can change */
    char *path;             /* those in the cache may be closed (fd -1) in between, and others follow a save (follow_save) */
    uint32_t used, error;   /* error: of a write that failed */
    int64_t size;
} handle;
#define HANDLES 256
static handle handles[HANDLES];
/* Those who read the save: leave closes their file, for the renaming, and then they open it where it is. */
static void follow_save(const char *from, const char *to, int leave)
{
    for (int i = 0; i < HANDLES; ++i) {
        handle *h = &handles[i];
        if (h->kind != A_FILE || h->cached || !h->path || strcasecmp(h->path, from)) continue;
        if (leave) { if (h->fd >= 0) close(h->fd); h->fd = -1; continue; }
        h->fd = open(to, O_RDONLY);
        if (h->fd < 0) host_log("files: cannot open %s again: error %d\n", to, errno);
        char *path = strdup(to);
        free(h->path);
        h->path = path;
    }
}
#define NO_HANDLE 0xFFFFFFFFu

static handle *new_handle(int kind, uint32_t *value)
{
    for (uint32_t i = 0; i < HANDLES; ++i)
        if (handles[i].kind == UNUSED) {
            memset(&handles[i], 0, sizeof handles[i]);
            handles[i].kind = kind;
            *value = 0x100u + 4u * i;
            return &handles[i];
        }
    void_lift_trap(0, "too many open handles");
}

static handle *get_handle(uint32_t value, int kind)
{
    uint32_t i = (value - 0x100u) / 4u;
    if (value >= 0x100u && value % 4 == 0 && i < HANDLES && handles[i].kind == kind) return &handles[i];
    guest_last_error = 6;
    return NULL;
}

/* The Vita lets an app have about 64 files open, and the engine keeps each of its packages open. So only a few of the
 * game's own files really are; the others open again when they are read. */
#define OPEN_FILES 16
/* What the card had to do since the start, for the log. */
static struct { uint32_t opens, blocks, large, bytes_kb, writes; uint64_t open_us, read_us; } work;
uint32_t files_progress(void) { return looks + work.opens + work.blocks + work.large + work.writes + blocks_progress(); }
void files_line(const char *when)
{
    host_log("%s: %u s; %u looks for files %u ms, %u opened %u ms, %u blocks and %u large pieces, %u KB, read %u ms\n", when, (unsigned)(host_ticks_us() / 1000000u),
             (unsigned)looks, (unsigned)(look_us / 1000), (unsigned)work.opens, (unsigned)(work.open_us / 1000), (unsigned)work.blocks,
             (unsigned)work.large, (unsigned)work.bytes_kb, (unsigned)(work.read_us / 1000));
    blocks_line();
}
static ssize_t timed_read(int fd, void *to, uint32_t size, int64_t at)
{
    uint64_t began = host_ticks_us();
    ssize_t n = pread(fd, to, size, (off_t)at);
    work.read_us += host_ticks_us() - began;
    if (n > 0) work.bytes_kb += (uint32_t)n >> 10;
    return n;
}
static uint32_t error_of(int e)
{
    return e == ENOENT ? 2 : e == ENOTDIR ? 3 : e == EACCES || e == EROFS ? 5 : e == EEXIST ? 80 : e == ENOSPC ? 112 : 31;
}

static int file_of(handle *h)
{
    static uint32_t clock;
    handle *oldest = NULL;
    int count = 0;
    h->used = ++clock;
    if (h->fd >= 0) return h->fd;
    for (int i = 0; i < HANDLES; ++i) {
        if (handles[i].kind != A_FILE || !handles[i].cached || handles[i].fd < 0) continue;
        ++count;
        if (!oldest || handles[i].used < oldest->used) oldest = &handles[i];
    }
    if (count >= OPEN_FILES) { close(oldest->fd); oldest->fd = -1; }
    uint64_t began = host_ticks_us();
    h->fd = open(h->path, O_RDONLY);
    work.open_us += host_ticks_us() - began;
    ++work.opens;
    if (h->fd < 0) host_log("cannot open %s again: error %d\n", h->path, errno);
    return h->fd;
}
/* A saved game has some 16 MB, which the engine writes 4 KB at a time. Each of those writes took the card about 12 ms, so
 * they are put together first. What waits here is written before anything reads, or asks for a size, and when the file closes.
 *
 * A full buffer goes to a second thread, and the game goes on with the next one while the card works. The game waits when all
 * are full. There are two; during a save there are more (files_save), as the engine at times makes bytes faster than the card
 * takes them. Only the game's side touches `gathered` and the counts; a buffer and its `given` belong to the thread from
 * gate_open(&to_write) until it opens `was_written` for them, both in the order of the buffers. A write that fails there is
 * told to the game when it next waits for that buffer, at the latest when the file closes. */
#define GATHER 0x40000
static struct { handle *h; int64_t at; uint32_t size; } gathered;
#define ALWAYS 2u
#define SAVE_BUFFERS 16u                    /* 4 MB; 8 MB were no faster */
#define MOST (ALWAYS + SAVE_BUFFERS)
static char gathered_data[ALWAYS][GATHER], *buffers[MOST] = {gathered_data[0], gathered_data[1]};
static uint32_t buffer_count = ALWAYS, filling;                 /* filling: the buffer the game fills */
static struct { handle *h; const char *from; uint32_t size, error; int64_t at; } given[MOST];     /* a ring */
static uint32_t given_count, on_the_way;    /* how many were given so far, and how many of them the game has not waited for */
static gate to_write, was_written;
static int writer;                          /* 0: not tried, 1: runs, -1: there is none, the game writes itself */
static struct { uint64_t card_us, wait_us; uint32_t kb; } writing;

static uint32_t write_all(int fd, const char *from, uint32_t size, int64_t at)     /* returns the error, 0 for none */
{
    const uint64_t began = host_ticks_us();
    uint32_t error = 0;
    writing.kb += size >> 10;
    while (size) {
        const ssize_t n = pwrite(fd, from, size, (off_t)at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { error = n < 0 ? error_of(errno) : 112; break; }       /* 112: the disk is full */
        from += n; size -= (uint32_t)n; at += n;
    }
    writing.card_us += host_ticks_us() - began;
    return error;
}
static void write_given(void)
{
    for (uint32_t i = 0;; i = (i + 1) % MOST) {
        gate_wait(&to_write);
        given[i].error = write_all(given[i].h->fd, given[i].from, given[i].size, given[i].at);
        gate_open(&was_written);
    }
}
#ifdef __vita__
static int run_writer(SceSize size, void *arguments) { (void)size; (void)arguments; write_given(); return 0; }
static int start_writer(void)               /* on the renderer's processor, which rests during a save; the third one has the sound */
{
    const SceUID thread = sceKernelCreateThread("writer", run_writer, 0x10000100 - 5, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    return thread >= 0 && sceKernelStartThread(thread, 0, NULL) >= 0;
}
#else
static void *run_writer(void *arguments) { write_given(); return arguments; }
static int start_writer(void) { pthread_t thread; return !pthread_create(&thread, NULL, run_writer, NULL) && !pthread_detach(thread); }
#endif

static void wait_for_oldest(void)
{
    const uint32_t i = (given_count + MOST - on_the_way) % MOST;
    const uint64_t began = host_ticks_us();
    gate_wait(&was_written);
    writing.wait_us += host_ticks_us() - began;
    if (given[i].error) given[i].h->error = given[i].error;
    --on_the_way;
}
static void give(void)                      /* what waits goes to the thread */
{
    if (!gathered.h) return;
    if (on_the_way == buffer_count - 1) wait_for_oldest();
    if (!writer) {
        gate_new(&to_write, 0);
        gate_new(&was_written, 0);
        writer = start_writer() ? 1 : -1;
        if (writer < 0) host_log("files: no thread for writing\n");
    }
    ++work.writes;
    if (writer < 0) {
        const uint64_t began = host_ticks_us();
        const uint32_t error = write_all(gathered.h->fd, buffers[filling], gathered.size, gathered.at);
        writing.wait_us += host_ticks_us() - began;
        if (error) gathered.h->error = error;
    } else {
        given[given_count].h = gathered.h;
        given[given_count].from = buffers[filling];
        given[given_count].size = gathered.size;
        given[given_count].at = gathered.at;
        given_count = (given_count + 1) % MOST;
        filling = (filling + 1) % buffer_count;
        ++on_the_way;
        gate_open(&to_write);
    }
    gathered.h = NULL;
}
static void write_gathered(void) { give(); while (on_the_way) wait_for_oldest(); }      /* all is with the system then */
static int was_whole(handle *h)             /* 0: something of the file could not be written */
{
    if (!h->error) return 1;
    guest_last_error = h->error;
    return 0;
}
static int write_through(handle *h, const char *from, uint32_t size)
{
    if (size >= GATHER) {
        write_gathered();
        ++work.writes;
        const uint32_t error = was_whole(h) ? write_all(h->fd, from, size, h->at) : 0;
        if (error) h->error = error;
        return was_whole(h);
    }
    if (gathered.h != h || h->at < gathered.at || h->at > gathered.at + gathered.size || h->at + size > gathered.at + GATHER) {
        give();
        if (!was_whole(h)) return 0;
        gathered.h = h;
        gathered.at = h->at;
        gathered.size = 0;
    }
    const uint32_t inside = (uint32_t)(h->at - gathered.at);
    memcpy(buffers[filling] + inside, from, size);
    if (inside + size > gathered.size) gathered.size = inside + size;
    return 1;
}
/* More buffers while the game saves, when there is memory for them. */
void files_save(int begins)
{
    static char *more;
#ifdef __vita__
    static SceUID block;
#endif
    write_gathered();
    if (begins && !more) {
#ifdef __vita__
        void *base = NULL;
        block = sceKernelAllocMemBlock("save", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, SAVE_BUFFERS * GATHER, NULL);
        if (block >= 0 && sceKernelGetMemBlockBase(block, &base) >= 0) more = base;
        else if (block >= 0) sceKernelFreeMemBlock(block);
#else
        void *base;
        if (!posix_memalign(&base, 4096, SAVE_BUFFERS * GATHER)) more = base;
#endif
        if (!more) host_log("files: no memory for more buffers\n");
        for (uint32_t i = 0; more && i < SAVE_BUFFERS; ++i) buffers[ALWAYS + i] = more + i * GATHER;
    }
    buffer_count = begins && more ? ALWAYS + SAVE_BUFFERS : ALWAYS;
    filling = 0;
    if (!begins && more) {
#ifdef __vita__
        sceKernelFreeMemBlock(block);
#else
        free(more);
#endif
        more = NULL;
    }
}
/* For the line about a save: the time the card needed, how long the game waited for it, and how much was written since the last call. */
void files_written(uint32_t *card_ms, uint32_t *wait_ms, uint32_t *kb)
{
    write_gathered();
    *card_ms = (uint32_t)(writing.card_us / 1000);
    *wait_ms = (uint32_t)(writing.wait_us / 1000);
    *kb = writing.kb;
    memset(&writing, 0, sizeof writing);
}
static void forget_pieces(const handle *h);
static int close_file(handle *h)
{
    if (gathered.h == h || on_the_way) write_gathered();
    const int whole = was_whole(h);
    forget_pieces(h);
    if (h->fd >= 0) close(h->fd);
    free(h->path);
    h->path = NULL;
    return whole;
}
void files_finish(void) { for (int i = 0; i < HANDLES; ++i) if (handles[i].kind == A_FILE) { close_file(&handles[i]); handles[i].kind = UNUSED; } }

uint32_t host_other_handle(void) { uint32_t value; new_handle(OTHER, &value); return value; }

enum { CREATE_NEW = 1, CREATE_ALWAYS, OPEN_EXISTING, OPEN_ALWAYS, TRUNCATE_EXISTING };

static uint32_t open_handle(const char *name, uint32_t access, uint32_t how)
{
    char path[900];
    int writing = (access & 0x50000000u) != 0, exists = file_path(path, sizeof path, name, 0, 0);
    const entry *there = exists ? entry_at(path) : NULL;
    uint32_t length = there ? there->size : 0;
    if (there && there->is_folder) { guest_last_error = 5; return NO_HANDLE; }
    if (how == CREATE_NEW && exists) { guest_last_error = 80; return NO_HANDLE; }
    if ((how == OPEN_EXISTING || how == TRUNCATE_EXISTING) && !exists) { guest_last_error = 2; return NO_HANDLE; }
    int truncate = how == CREATE_ALWAYS || how == TRUNCATE_EXISTING;
    if (!exists || truncate) writing = 1;
    if (writing && !file_path(path, sizeof path, name, 1, !truncate)) { guest_last_error = 3; return NO_HANDLE; }
    uint32_t value;
    handle *h = new_handle(A_FILE, &value);
    h->path = strdup(path);
    if (in_data(path)) h->fd = open(path, (writing ? O_RDWR | O_CREAT : O_RDONLY) | (truncate ? O_TRUNC : 0), 0666);
    else {
        h->fd = -1;
        h->cached = blocks_file(path);
        how_to_play_file(path, h->cached);
        h->size = length;                   /* it opens when it is read */
    }
    if (h->fd < 0 && !h->cached) {
        guest_last_error = error_of(errno);
        host_log("cannot open %s: error %d\n", path, errno);
        close_file(h);
        h->kind = UNUSED;
        return NO_HANDLE;
    }
    guest_last_error = exists && (how == CREATE_ALWAYS || how == OPEN_ALWAYS) ? 183 : 0;
    return value;
}
WINAPI_(CreateFileA, 7) { return open_handle(ARGP(char, 0), ARG(1), ARG(4)); }
WINAPI_(CreateFileW, 7) { NARROW(name, 0); return open_handle(name, ARG(1), ARG(4)); }

WINAPI_(CloseHandle, 1)
{
    uint32_t i = (ARG(0) - 0x100u) / 4u;
    if (ARG(0) < 0x100u || i >= HANDLES || handles[i].kind == UNUSED) { guest_last_error = 6; return 0; }
    const int whole = handles[i].kind != A_FILE || close_file(&handles[i]);
    handles[i].kind = UNUSED;
    return (uint32_t)whole;
}

/* The game reads its packages in very small pieces, jumping about: reading goes through blocks (blocks.c). Only files in
 * the game's folder: nothing changes those. */
static int32_t fill_block(void *who, char *to, uint32_t at)
{
    ++work.blocks;
    return (int32_t)timed_read(file_of(who), to, BLOCK, (int64_t)at * BLOCK);
}
static ssize_t read_block(handle *h, char *to, uint32_t size)
{
    uint32_t inside = (uint32_t)(h->at % BLOCK);
    int32_t there;
    if (size > BLOCK - inside) size = BLOCK - inside;
    const char *kept = blocks_piece(h->cached, (uint32_t)(h->at / BLOCK), inside, size);
    if (kept) {
#ifndef __vita__
        static uint32_t checked, wrong;         /* P2_VERIFY: compares the pieces with the file, as blocks.c does the blocks */
        static char again[BLOCK];
        if (getenv("P2_VERIFY")) {
            if (timed_read(file_of(h), again, size, h->at) != (ssize_t)size || memcmp(again, kept, size)) { ++wrong; host_log("VERIFY a piece of %s is wrong\n", h->path); }
            if (++checked % 5000 == 0) host_log("VERIFY %u pieces, %u wrong\n", (unsigned)checked, (unsigned)wrong);
        }
#endif
        memcpy(to, kept, size);
        return (ssize_t)size;
    }
    const char *from = blocks_get(h->cached, (uint32_t)(h->at / BLOCK), &there, fill_block, h);
    if (there < 0) return -1;
    if (inside >= (uint32_t)there) return 0;
    if (size > (uint32_t)there - inside) size = (uint32_t)there - inside;
    memcpy(to, from + inside, size);
    blocks_used(h->cached, (uint32_t)(h->at / BLOCK), inside, size, from);
    return (ssize_t)size;
}

/* A saved game is not in blocks (blocks.c), since it changes. It is read in tens of thousands of small pieces, jumping
 * between a few places, so a few buffers hold the pieces of it used last. Writing to any file empties them all, since
 * another handle may read the same file; closing a file empties its own. */
#define PIECE 0x4000
#define PIECES 16
static struct { const handle *h; int64_t at; int32_t size; uint32_t used; } piece[PIECES];
static char piece_data[PIECES][PIECE];
static void forget_pieces(const handle *h)
{
    for (int i = 0; i < PIECES; ++i) if (!h || piece[i].h == h) piece[i].h = NULL;
}
static ssize_t read_piece(handle *h, char *to, uint32_t size)
{
    static uint32_t clock;
    const int64_t at = h->at - h->at % PIECE;
    int found = -1, oldest = 0;
    for (int i = 0; i < PIECES && found < 0; ++i) {
        if (piece[i].h == h && piece[i].at == at) found = i;
        else if (!piece[i].h) { piece[i].used = 0; oldest = i; }
        else if (piece[i].used < piece[oldest].used) oldest = i;
    }
    if (found < 0) {
        found = oldest;
        piece[found].h = NULL;
        ++work.large;
        const ssize_t n = timed_read(file_of(h), piece_data[found], PIECE, at);
        if (n < 0) return n;
        piece[found].h = h;
        piece[found].at = at;
        piece[found].size = (int32_t)n;
    }
    piece[found].used = ++clock;
    const int32_t inside = (int32_t)(h->at - at), there = piece[found].size - inside;
    if (there <= 0) return 0;
    if (size > (uint32_t)there) size = (uint32_t)there;
    memcpy(to, piece_data[found] + inside, size);
    return (ssize_t)size;
}
/* A sound is read without its samples (sound_later.c). The engine reads a file through a buffer of its own, so the head may be there already when it asks for the
 * large rest; what follows the samples says whether the sound loops, and is read too. Returns how much of `size` the game now has or will not miss, 0 for no gap. */
#define GAP_LEAST 0x3000u
static files_gap gap;
static uint32_t gap_array;
static int gap_there;
void files_gap_allow(uint32_t array) { gap_array = array; gap_there = 0; }
files_gap *files_gap_left(void) { return gap_there ? &gap : NULL; }
uint32_t files_cached(const char *package, char path[900])
{
    const size_t n = strlen(package);
    for (int i = 0; i < HANDLES; ++i) {
        const handle *h = &handles[i];
        if (h->kind != A_FILE || !h->cached) continue;
        const char *slash = strrchr(h->path, '/'), *name = slash ? slash + 1 : h->path;
        if (strncasecmp(name, package, n) || name[n] != '.' || strchr(name + n + 1, '.')) continue;
        snprintf(path, 900, "%s", h->path);
        return h->cached;
    }
    return 0;
}
static int read_whole(handle *h, uint32_t to, uint32_t size, int64_t at) { return !size || sound_heads_get(h->cached, at, GPTR(to), size) || timed_read(file_of(h), GPTR(to), size, at) == (ssize_t)size; }
static uint32_t read_with_gap(handle *h, uint32_t to, uint32_t size)
{
    const uint32_t start = MEM32(gap_array), count = MEM32(gap_array + 4), end = start + count;
    if (gap_there || size < GAP_LEAST || to < start || to + size != end) return 0;
    const uint32_t ahead = sound_heads_from(h->cached, h->at), head = to - start + ahead >= 0x100 ? ahead : 0x800;
    if (head > size) return 0;
    if (!read_whole(h, to, head, h->at)) return 0;
    const uint32_t had = to - start + head;
    if (memcmp(GPTR(start), "RIFF", 4) || memcmp(GPTR(start + 8), "WAVE", 4)) return 0;
    uint32_t part = 12;
    while (part + 8 <= had && memcmp(GPTR(start + part), "data", 4)) {
        const uint32_t length = MEM32(start + part + 4);
        if (length > count) return 0;
        part += 8 + length + (length & 1);
    }
    if (part + 8 > had) return 0;
    const uint32_t length = MEM32(start + part + 4);
    if (length > count - part - 8) return 0;
    const uint32_t from = had, behind = part + 8 + length;
    if (behind < from + GAP_LEAST / 2 || count - behind > 0x4000) return 0;
    if (!read_whole(h, start + behind, count - behind, h->at + (start + behind - to))) return 0;
    gap.at = h->at + head;
    gap.to = start + from;
    gap.size = behind - from;
    gap.check = NULL;
    snprintf(gap.path, sizeof gap.path, "%s", h->path);
#ifdef P2_SCENE_CHECK_BUILD
    memset(GPTR(gap.to), 0xA5, gap.size);   /* sound.c looks for this in what it gets */
    gap.check = malloc(gap.size);
    if (gap.check && timed_read(file_of(h), gap.check, gap.size, gap.at) != (ssize_t)gap.size) return 0;
#endif
    gap_there = 1;
    return size;
}
WINAPI_(ReadFile, 5)
{
    handle *h = get_handle(ARG(0), A_FILE);
    uint32_t done = 0;
    if (gap_array && h && h->cached && (done = read_with_gap(h, ARG(1), ARG(2))) != 0) h->at += done;
    if (gap_array && h && h->cached && !done && sound_heads_get(h->cached, h->at, ARGP(char, 1), ARG(2))) { done = ARG(2); h->at += done; }
    if (h && !h->cached) write_gathered();
    if (h && !h->cached && ARG(2)) {
        const int32_t n = blocks_save(h->path, h->at, ARGP(char, 1), ARG(2));
        if (n >= 0) {
#ifndef __vita__
            static uint32_t checked, wrong;     /* P2_VERIFY: compares with the file */
            static char again[BLOCK];
            if (getenv("P2_VERIFY") && n <= (int32_t)BLOCK) {
                if (pread(file_of(h), again, ARG(2) < BLOCK ? ARG(2) : BLOCK, h->at) != n || memcmp(again, ARGP(char, 1), (size_t)n)) { ++wrong; host_log("VERIFY a part of the save is wrong\n"); }
                if (++checked % 5000 == 0) host_log("VERIFY %u parts of the save, %u wrong\n", (unsigned)checked, (unsigned)wrong);
            }
#endif
            h->at += n;
            if (ARG(3)) MEM32(ARG(3)) = (uint32_t)n;
            return 1;
        }
    }
    while (h && done < ARG(2)) {
        char *to = ARGP(char, 1) + done;
        uint32_t size = ARG(2) - done;
        ssize_t n = h->cached && size < 4 * BLOCK ? read_block(h, to, size) : !h->cached && size < PIECE ? read_piece(h, to, size) : (++work.large, timed_read(file_of(h), to, size, h->at));
        if (n < 0) { guest_last_error = error_of(errno); h = NULL; }
        if (n <= 0) break;
        done += (uint32_t)n;
        h->at += n;
    }
    if (h && h->cached && done) how_to_play_read(h->cached, h->at - done, ARGP(uint8_t, 1), done);
    if (ARG(3)) MEM32(ARG(3)) = done;
    return h != NULL;
}

WINAPI_(WriteFile, 5)
{
    handle *h = get_handle(ARG(0), A_FILE);
    forget_pieces(NULL);
    const int fine = h && write_through(h, ARGP(char, 1), ARG(2));
    if (fine) h->at += ARG(2);
    if (ARG(3)) MEM32(ARG(3)) = fine ? ARG(2) : 0;
    return (uint32_t)fine;
}

static int64_t size_of(const handle *h)
{
    struct stat s;
    if (gathered.h == h || on_the_way) write_gathered();
    return h->cached ? h->size : fstat(h->fd, &s) ? -1 : (int64_t)s.st_size;
}

WINAPI_(SetFilePointer, 4)
{
    handle *h = get_handle(ARG(0), A_FILE);
    if (!h) return NO_HANDLE;
    int64_t at = (int32_t)ARG(1);
    if (ARG(3) == 1) at += h->at;
    else if (ARG(3) == 2) at += size_of(h) < 0 ? 0 : size_of(h);
    if (at < 0) { guest_last_error = 131; return NO_HANDLE; }
    h->at = at;
    if (ARG(2)) MEM32(ARG(2)) = 0;
    guest_last_error = 0;
    return (uint32_t)at;
}

WINAPI_(GetFileSize, 2)
{
    handle *h = get_handle(ARG(0), A_FILE);
    if (ARG(1)) MEM32(ARG(1)) = 0;
    return h ? (uint32_t)size_of(h) : NO_HANDLE;
}

static uint64_t filetime_of(time_t t) { return ((uint64_t)t + 11644473600ull) * 10000000ull; }

WINAPI_(GetFileTime, 4)
{
    handle *h = get_handle(ARG(0), A_FILE);
    struct stat s;
    if (!h || (h->cached ? stat(h->path, &s) : fstat(h->fd, &s))) return 0;
    for (int i = 1; i < 4; ++i) if (ARG(i)) MEM64(ARG(i)) = filetime_of(s.st_mtime);
    return 1;
}
WINAPI_(FlushFileBuffers, 1)
{
    handle *h = get_handle(ARG(0), A_FILE);
    write_gathered();
    return h && was_whole(h);
}

/* ------------------------------------------------------------------ search */
static int fold(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int matches(const char *pattern, const char *name)
{
    if (!strcmp(pattern, "*.*")) return 1;                   /* files without an extension too */
    for (; *pattern; ++pattern, ++name) {
        if (*pattern == '*') {
            while (*pattern == '*') ++pattern;
            for (;; ++name) { if (matches(pattern, name)) return 1; if (!*name) return 0; }
        }
        if (!*name || (*pattern != '?' && fold(*pattern) != fold(*name))) return 0;
    }
    return !*name;
}

static void list(handle *h, const char *folder_path, const char *pattern)
{
    const folder *in = folder_of(folder_path);
    int before = h->count;
    for (int j = 0; j < in->count; ++j) {
        const entry *e = &in->entries[j];
        char path[900];
        struct stat s;
        int known = 0;
        if (!matches(pattern, e->name)) continue;
        for (int i = 0; i < before && !known; ++i) known = !strcasecmp(h->found[i].name, e->name);
        snprintf(path, sizeof path, "%s/%s", folder_path, e->name);
        if (known || stat(path, &s)) continue;
        h->found = realloc(h->found, (size_t)(h->count + 1) * sizeof *h->found);
        found_file *f = &h->found[h->count++];
        snprintf(f->name, sizeof f->name, "%s", e->name);
        f->attributes = S_ISDIR(s.st_mode) ? 0x10 : 0x20;
        f->size = S_ISDIR(s.st_mode) ? 0 : (uint32_t)s.st_size;
        f->time = filetime_of(s.st_mtime);
    }
}

static int by_name(const void *a, const void *b)
{
    return strcasecmp(((const found_file *)a)->name, ((const found_file *)b)->name);
}

static int next_file(handle *h, uint32_t out, int wide)
{
    if (h->next >= h->count) { guest_last_error = 18; return 0; }
    const found_file *f = &h->found[h->next++];
    memset(GPTR(out), 0, wide ? 592 : 320);
    MEM32(out) = f->attributes;
    MEM64(out + 4) = MEM64(out + 12) = MEM64(out + 20) = f->time;
    MEM32(out + 32) = f->size;
    if (wide) w_widen((wchar16 *)GPTR(out + 44), f->name, 260);
    else memcpy(GPTR(out + 44), f->name, sizeof f->name);
    return 1;
}

static uint32_t find_first(const char *what, uint32_t out, int wide)
{
    write_gathered();
    char full[520], path[900];
    const char *name = relative(full, sizeof full, what);
    if (!name) { guest_last_error = 3; return NO_HANDLE; }
    const char *slash = strrchr(name, '/'), *pattern = slash ? slash + 1 : name;
    int length = slash ? (int)(slash - name) : 0;
    uint32_t value;
    handle *h = new_handle(A_SEARCH, &value);
    snprintf(path, sizeof path, "%s%s%.*s", data_root, length ? "/" : "", length, name);
    list(h, path, pattern);
    snprintf(path, sizeof path, "%s%s%.*s", game_root, length ? "/" : "", length, name);
    list(h, path, pattern);
    if (h->count) qsort(h->found, (size_t)h->count, sizeof *h->found, by_name);     /* NTFS lists by name */
    if (next_file(h, out, wide)) return value;
    h->kind = UNUSED;
    guest_last_error = 2;
    return NO_HANDLE;
}
WINAPI_(FindFirstFileA, 2) { return find_first(ARGP(char, 0), ARG(1), 0); }
WINAPI_(FindFirstFileW, 2) { NARROW(name, 0); return find_first(name, ARG(1), 1); }
WINAPI_(FindNextFileA, 2) { handle *h = get_handle(ARG(0), A_SEARCH); return h && next_file(h, ARG(1), 0); }
WINAPI_(FindNextFileW, 2) { handle *h = get_handle(ARG(0), A_SEARCH); return h && next_file(h, ARG(1), 1); }
WINAPI_(FindClose, 1)
{
    handle *h = get_handle(ARG(0), A_SEARCH);
    if (!h) return 0;
    free(h->found);
    h->kind = UNUSED;
    return 1;
}

/* ----------------------------------------------------------------- changes */
static int is_data_file(const char *name, const char *path)
{
    char full[520];
    const char *part = relative(full, sizeof full, name);
    const size_t n = strlen(data_root);
    return part && !strncasecmp(path, data_root, n) && path[n] == '/' && !strcasecmp(path + n + 1, part);
}
/* A file that only the game's folder has cannot be deleted; say so as Windows does for a protected one. */
static uint32_t delete_file(const char *name)
{
    char path[900];
    if (lent[0]) {
        const int copy = is_data_file(name, stand_in);
        if (copy || is_data_file(name, lent)) {
            snprintf(path, sizeof path, "%s", lent);
            lend_ends(!copy, 0);
            if (copy || !entry_at(path)) return 1;
            guest_last_error = 5;
            return 0;
        }
    }
    if (!file_path(path, sizeof path, name, 0, 0)) { guest_last_error = 2; return 0; }
    blocks_save_ends(path);
    if (!in_data(path) || unlink(path)) { guest_last_error = 5; return 0; }
    forget_data_folders();
    return 1;
}
/* The copy of a save for loading: noted, not made. */
static int lend(const char *source, const char *to)
{
    char full[520], path[900];
    const char *part = relative(full, sizeof full, to), *name = part ? strrchr(part, '/') : NULL;
    if (!part) return 0;
    name = name ? name + 1 : part;
    if (!matches("LoadMe_*.usa", name)) return 0;
    snprintf(path, sizeof path, "%s/%s", data_root, part);
    if (!strcasecmp(path, source)) return 0;
    if (lent[0]) { if (!strcasecmp(lent, source) && !strcasecmp(path, stand_in)) return 1; lend_ends(0, strcasecmp(path, stand_in)); }
    unlink(path);                           /* of a run that crashed */
    forget_data_folders();
    snprintf(stand_in, sizeof stand_in, "%s", path);
    snprintf(lent, sizeof lent, "%s", source);
    return 1;
}
static uint32_t move_file(const char *from, const char *to, int keep)
{
    char source[900], target[900];
    write_gathered();
    if (!keep && lent[0] && (is_data_file(from, stand_in) || is_data_file(from, lent))) file_path(source, sizeof source, from, 1, 1);
    if (!file_path(source, sizeof source, from, 0, 0)) { guest_last_error = 2; return 0; }
    if (keep && in_data(source) && lend(source, to)) return 1;
    if (!file_path(target, sizeof target, to, 1, 0)) { guest_last_error = 3; return 0; }
    if (!keep) blocks_save_ends(source);
    int moved = !keep && in_data(source) && !rename(source, target);
    forget_data_folders();
    if (moved) return 1;
    if (copy_file(source, target)) { guest_last_error = 5; return 0; }
    forget_data_folders();
    return keep || delete_file(from);
}
static uint32_t make_folder(const char *name)
{
    char path[900];
    if (file_path(path, sizeof path, name, 0, 0)) { guest_last_error = 183; return 0; }
    if (!file_path(path, sizeof path, name, 1, 0)) { guest_last_error = 3; return 0; }
    int made = !mkdir(path, 0777);
    forget_data_folders();
    return (uint32_t)made;
}
static uint32_t remove_folder(const char *name)
{
    char path[900];
    if (!file_path(path, sizeof path, name, 0, 0)) { guest_last_error = 3; return 0; }
    int removed = in_data(path) && !rmdir(path);
    forget_data_folders();
    return (uint32_t)removed;
}
static uint32_t file_exists(const char *name) { char path[900]; return (uint32_t)file_path(path, sizeof path, name, 0, 0); }
static uint32_t copy_unless(const char *from, const char *to, int fail_if_there)
{
    if (fail_if_there && file_exists(to)) { guest_last_error = 80; return 0; }
    return move_file(from, to, 1);
}
WINAPI_(DeleteFileA, 1) { return delete_file(ARGP(char, 0)); }
WINAPI_(DeleteFileW, 1) { NARROW(name, 0); return delete_file(name); }
WINAPI_(MoveFileA, 2) { return move_file(ARGP(char, 0), ARGP(char, 1), 0); }
WINAPI_(MoveFileW, 2) { NARROW(from, 0); NARROW(to, 1); return move_file(from, to, 0); }
WINAPI_(CopyFileA, 3) { return copy_unless(ARGP(char, 0), ARGP(char, 1), ARG(2) != 0); }
WINAPI_(CopyFileW, 3) { NARROW(from, 0); NARROW(to, 1); return copy_unless(from, to, ARG(2) != 0); }
WINAPI_(CreateDirectoryA, 2) { return make_folder(ARGP(char, 0)); }
WINAPI_(CreateDirectoryW, 2) { NARROW(name, 0); return make_folder(name); }
WINAPI_(RemoveDirectoryA, 1) { return remove_folder(ARGP(char, 0)); }
WINAPI_(RemoveDirectoryW, 1) { NARROW(name, 0); return remove_folder(name); }
WINAPI_(SetFileAttributesA, 2) { return file_exists(ARGP(char, 0)); }
WINAPI_(SetFileAttributesW, 2) { NARROW(name, 0); return file_exists(name); }

static uint32_t change_directory(const char *name)
{
    char full[520];
    full_path(full, sizeof full, name);
    size_t n = strlen(full);
    if (!n || n + 2 > sizeof guest_directory || !file_exists(name)) { guest_last_error = 3; return 0; }
    memcpy(guest_directory, full, n + 1);
    if (full[n - 1] != '\\') memcpy(guest_directory + n, "\\", 2);
    return 1;
}
WINAPI_(SetCurrentDirectoryA, 1) { return change_directory(ARGP(char, 0)); }
WINAPI_(SetCurrentDirectoryW, 1) { NARROW(name, 0); return change_directory(name); }
/* Without the final backslash, as Windows gives it below the root of a drive. */
static const char *directory_text(void)
{
    static char text[260];
    snprintf(text, sizeof text, "%.*s", (int)strlen(guest_directory) - 1, guest_directory);
    return text;
}
WINAPI_(GetCurrentDirectoryA, 2) { return (uint32_t)snprintf(ARGP(char, 1), ARG(0), "%s", directory_text()); }
WINAPI_(GetCurrentDirectoryW, 2) { return (uint32_t)w_widen(ARGP(wchar16, 1), directory_text(), ARG(0)); }

/* The engine is about to load this level, given without its folder and ending, or this saved game. */
void files_level(const char *name)
{
    char path[900];
    const char *ending = strrchr(name, '.');
    write_gathered();
    if (!ending || strcasecmp(ending, ".usa")) { blocks_level(name, 0); return; }
    if (!file_path(path, sizeof path, name, 0, 0)) return;
    const entry *e = in_data(path) ? entry_at(path) : NULL;
    if (e && e->size) blocks_level(path, e->size);
}
