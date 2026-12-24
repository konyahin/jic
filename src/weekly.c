// weekly: this week's chores, taken by hand or by a roll
//
// The file format is described in README.md. Every codepoint is one cell, as
// in reader: a title with wide characters may run past the right edge.

#include "../vendor/termbox2.h"
#include "prelude.c"
#include <time.h>

// ---- Week model ---------------------------------------------------------

static Str daynames[7] = {
    {"mon", 3}, {"tue", 3}, {"wed", 3}, {"thu", 3},
    {"fri", 3}, {"sat", 3}, {"sun", 3},
};

enum { FREE, PENDING, DONE };  // zero: a free chore

typedef struct {
    Str     text;
    int32_t kind;
    int32_t day;   // 0 = mon; meaningful unless FREE
} Line;

typedef struct {
    Line     *data;
    ptrdiff_t len;
    ptrdiff_t cap;
} Lines;

static _Bool blank(char c)
{
    return c==' ' || c=='\t';
}

// Trims every trailing CR, not just one: otherwise "x\r\r" would change
// again on the next read.
static Str normalize(Str s)
{
    for (; s.len && blank(*s.data); s.data++, s.len--) {}
    for (; s.len && (blank(s.data[s.len-1]) || s.data[s.len-1]=='\r'); s.len--) {}
    return s;
}

// Exactly "<day>: " or "<day>?: " at the start; anything else is free.
static Line classify(Str s)
{
    Line r = {0};
    r.text = s;
    if (s.len < 3) return r;
    for (int32_t d = 0; d < countof(daynames); d++) {
        if (memcmp(s.data, daynames[d].data, 3)) continue;
        Str     rest = substring(s, 3);
        int32_t kind = DONE;
        if (rest.len && rest.data[0]=='?') {
            kind = PENDING;
            rest = substring(rest, 1);
        }
        if (rest.len>=2 && rest.data[0]==':' && rest.data[1]==' ') {
            r.text = substring(rest, 2);
            r.kind = kind;
            r.day  = d;
        }
        break;
    }
    return r;
}

typedef struct {
    Lines     lines;
    ptrdiff_t badline;  // template only: number of a done line, from 1
} Parsed;

// Lines point into src. A template may schedule chores ("tue?: x") but
// must not mark any done.
static Parsed parse(Str src, _Bool template, Arena *perm)
{
    Parsed r = {0};
    Cut    c = {0};
    c.tail = src;
    for (ptrdiff_t lineno = 1; c.tail.len; lineno++) {
        c = cut(c.tail, '\n');
        Str s = normalize(c.head);
        if (!s.len) continue;
        Line line = classify(s);
        if (template && line.kind == DONE) {
            r.badline = lineno;
            return r;
        }
        *push(perm, &r.lines) = line;
    }
    return r;
}

static void serialize(Out *out, Lines lines)
{
    for (ptrdiff_t i = 0; i < lines.len; i++) {
        Line l = lines.data[i];
        if (l.kind != FREE) {
            append(out, daynames[l.day]);
            append(out, l.kind==PENDING ? S("?: ") : S(": "));
        }
        append(out, l.text);
        append(out, S("\n"));
    }
}

static ptrdiff_t count(Lines lines, int32_t kind)
{
    ptrdiff_t n = 0;
    for (ptrdiff_t i = 0; i < lines.len; i++) {
        n += lines.data[i].kind == kind;
    }
    return n;
}

// free -> pending -> done. Returns whether the line changed.
static _Bool forward(Line *l, int32_t today)
{
    switch (l->kind) {
    case FREE:    l->kind = PENDING;
                  l->day  = today;
                  return 1;
    case PENDING: l->kind = DONE;
                  if (l->day > today) l->day = today;  // done ahead of its day
                  return 1;
    }
    return 0;
}

// done -> pending -> free. Returns whether the line changed.
static _Bool backward(Line *l)
{
    switch (l->kind) {
    case DONE:    l->kind = PENDING;
                  return 1;
    case PENDING: l->kind = FREE;
                  return 1;
    }
    return 0;
}

// The first chore due by today, else the first free one, else the top.
static ptrdiff_t startline(Lines lines, int32_t today)
{
    ptrdiff_t first = -1;
    for (ptrdiff_t i = 0; i < lines.len; i++) {
        Line l = lines.data[i];
        if (l.kind==PENDING && l.day<=today) return i;
        if (l.kind==FREE && first<0) first = i;
    }
    return first<0 ? 0 : first;
}

// The k-th free line, counting from 0.
static ptrdiff_t nthfree(Lines lines, ptrdiff_t k)
{
    for (ptrdiff_t i = 0; i < lines.len; i++) {
        if (lines.data[i].kind != FREE) continue;
        if (!k) return i;
        k--;
    }
    assert(0);
}

// A uniformly random free line other than avoid, unless avoid is the only
// free line or not free at all.
static ptrdiff_t pickfree(Lines lines, uint64_t *rng, ptrdiff_t nfree, ptrdiff_t avoid)
{
    _Bool     skip = lines.data[avoid].kind==FREE && nfree>1;
    ptrdiff_t k    = randint(rng, nfree-skip);
    ptrdiff_t i    = nthfree(lines, k);
    return skip && i>=avoid ? nthfree(lines, k+1) : i;  // step over avoid
}

// ---- Files --------------------------------------------------------------

// "z strings" are a Str with a NUL at data[len], for syscalls.
static Str zstr(Arena *a, Str s)
{
    s = concat(a, s, S("\0"));
    s.len--;
    return s;
}

typedef struct {
    Lines     lines;
    Str       name;    // "2026-W45"
    Str       path;    // z string
    Str       tmp;     // z string
    Out       file;    // fd is set by save()
    uint64_t  rng;
    ptrdiff_t cursor;
    ptrdiff_t top;     // first line on screen
    int32_t   today;   // 0 = mon
} Week;

typedef struct {
    Str   data;
    char *why;      // null on success
    _Bool missing;
} File;

static File load(Str path, Arena *perm)
{
    File    r  = {0};
    int32_t fd = open(path.data, O_RDONLY);
    if (fd < 0) {
        r.missing = errno == ENOENT;
        r.why     = strerror(errno);
        return r;
    }
    Loaded f = loadfd(perm, fd);
    if (!f.ok) r.why = f.full ? "file too large" : strerror(errno);
    close(fd);
    r.data = f.data;
    return r;
}

// Writes tmp, then renames it over path. Returns 0 or an errno.
static int32_t save(Week *w)
{
    int32_t fd = open(w->tmp.data, O_WRONLY|O_CREAT|O_TRUNC, 0666);
    if (fd < 0) return errno;
    w->file.fd    = fd;
    w->file.len   = 0;
    w->file.flags = 0;
    errno = 0;
    serialize(&w->file, w->lines);
    flush(&w->file);
    int32_t err = 0;
    if (w->file.flags & OUT_ERR) err = errno ? errno : EIO;
    if (close(fd) && !err) err = errno;
    if (!err && rename(w->tmp.data, w->path.data)) err = errno;
    if (err) unlink(w->tmp.data);
    return err;
}

// Returns 0 or an errno.
static int32_t isdir(char *path)
{
    struct stat st;
    if (stat(path, &st)) return errno;
    return S_ISDIR(st.st_mode) ? 0 : ENOTDIR;
}

// ---- Screen -------------------------------------------------------------

enum {
    BG    = 0x0a0d10,
    PANEL = 0x181c20,  // under the cursor
    FG    = 0xe7ece8,
    DIM   = 0x8b969b,
    MUTED = 0x56636b,
    ACID  = 0xc9ff3d,  // done
    CYAN  = 0x2ad6ff,  // what the keys act on
};

enum { HEAD = 3, FOOT = 2 };  // rows around the list

static ptrdiff_t ulen(Str s)
{
    ptrdiff_t n = 0;
    for (ptrdiff_t i = 0; i < s.len; i++) {
        n += ((unsigned char)s.data[i] & 0xc0) != 0x80;
    }
    return n;
}

// The first n codepoints of s.
static Str prefix(Str s, ptrdiff_t n)
{
    ptrdiff_t i = 0;
    for (; i < s.len; i++) {
        if (((unsigned char)s.data[i] & 0xc0) != 0x80 && n-- == 0) break;
    }
    return span(s.data, s.data+i);
}

// Returns the column after the text.
static int32_t put(int32_t x, int32_t y, uintattr_t fg, uintattr_t bg, Str s)
{
    tb_printf(x, y, fg, bg, "%.*s", (int)s.len, s.data);
    return x + (int32_t)ulen(s);
}

// The top line that keeps the cursor among the visible rows and leaves no
// empty rows while lines are hidden above.
static ptrdiff_t scroll(ptrdiff_t top, ptrdiff_t cursor, ptrdiff_t rows, ptrdiff_t len)
{
    if (top > len-rows)      top = len - rows;
    if (top < 0)             top = 0;
    if (top > cursor)        top = cursor;
    if (top < cursor-rows+1) top = cursor - rows + 1;
    return top;
}

static void drawline(int32_t y, int32_t width, Line l, _Bool cursor, int32_t today)
{
    uintattr_t bg   = cursor ? PANEL : BG;
    uintattr_t bold = cursor ? TB_BOLD : 0;
    uintattr_t tag  = MUTED;
    uintattr_t fg   = FG;
    Str        mark = S("·");
    switch (l.kind) {
    case PENDING: mark = S("?");
                  tag  = l.day<=today ? CYAN : MUTED;
                  fg   = l.day<=today ? FG : DIM;
                  break;
    case DONE:    mark = S("■");
                  tag  = ACID;
                  fg   = DIM;
                  break;
    }

    for (int32_t x = 1; cursor && x <= width; x++) {
        tb_set_cell(x, y, ' ', FG, bg);
    }
    if (cursor) put(1, y, CYAN, bg, S("▸"));
    if (l.kind != FREE) {
        put(3, y, l.kind==DONE ? DIM : tag, bg, daynames[l.day]);
    }
    put(7, y, tag, bg, mark);

    ptrdiff_t cols = width - 8;
    if (ulen(l.text) <= cols) {
        put(9, y, fg|bold, bg, l.text);
    } else {
        int32_t x = put(9, y, fg|bold, bg, prefix(l.text, cols-1));
        put(x, y, fg|bold, bg, S("…"));
    }
}

static int32_t hint(int32_t x, int32_t y, Str key, Str what)
{
    if (x > 1) x = put(x, y, MUTED, BG, S(" · "));
    x = put(x, y, CYAN, BG, key);
    return put(x+1, y, DIM, BG, what);
}

static void render(Week *w, _Bool rolling)
{
    int32_t width = tb_width() - 2;
    width = width<29 ? 29 : width>64 ? 64 : width;
    ptrdiff_t rows = tb_height() - HEAD - FOOT;
    if (rows < 1) rows = 1;
    w->top = scroll(w->top, w->cursor, rows, w->lines.len);

    tb_clear();
    put(1, 0, FG|TB_BOLD, BG, S("WEEKLY"));
    put(9, 0, DIM, BG, w->name);
    tb_printf(19, 0, FG, BG, "%02td/%02td", count(w->lines, DONE), w->lines.len);
    static Str upper[7] = {
        {"MON", 3}, {"TUE", 3}, {"WED", 3}, {"THU", 3},
        {"FRI", 3}, {"SAT", 3}, {"SUN", 3},
    };
    put(width-2, 0, FG|TB_BOLD, BG, upper[w->today]);
    for (int32_t x = 1; x <= width; x++) {
        tb_set_cell(x, 1, 0x2501, MUTED, BG);  // ━
    }

    int32_t y = HEAD;
    for (ptrdiff_t i = w->top; i < w->lines.len && i-w->top < rows; i++) {
        drawline(y++, width, w->lines.data[i], i==w->cursor, w->today);
    }

    y++;
    if (rolling) {
        hint(1, y, S("any key"), S("skip"));
    } else {
        int32_t x    = 1;
        _Bool   roll = count(w->lines, FREE) > 0;
        switch (w->lines.data[w->cursor].kind) {
        case FREE:    x = hint(x, y, S("enter"), S("take"));
                      break;
        case PENDING: x = hint(x, y, S("enter"), S("done"));
                      x = hint(x, y, S("n"), S("release"));
                      roll = 0;  // still works, but the row has no room
                      break;
        case DONE:    x = hint(x, y, S("n"), S("undo"));
                      break;
        }
        if (roll) x = hint(x, y, S("r"), S("roll"));
        hint(x, y, S("q"), S("quit"));
    }
    tb_present();
}

// Runs the cursor over free lines, slowing down onto the chosen one. A key
// cuts it short and is used up.
static void roll(Week *w)
{
    enum { N = 16 };
    ptrdiff_t nfree = count(w->lines, FREE);
    if (!nfree) return;

    // Built backwards, so no two neighbours are the same.
    ptrdiff_t seq[N+1];
    seq[N] = pickfree(w->lines, &w->rng, nfree, w->cursor);
    for (ptrdiff_t i = N-1; i >= 0; i--) {
        seq[i] = pickfree(w->lines, &w->rng, nfree, seq[i+1]);
    }
    for (int32_t k = 0; nfree > 1 && k < N; k++) {
        w->cursor = seq[k];
        render(w, 1);
        struct tb_event ev = {0};
        int32_t ms = 24 + 260*k*k*k/(N*N*N);  // ~1.3 s in all
        if (tb_peek_event(&ev, ms) == TB_OK && ev.type == TB_EVENT_KEY) break;
    }
    w->cursor = seq[N];
}

// ---- Application --------------------------------------------------------

static int32_t fail(Out *err, Str what, char *why)
{
    append(err, S("weekly: "));
    append(err, what);
    append(err, S(": "));
    append(err, fromcstr(why));
    append(err, S("\n"));
    flush(err);
    return 1;
}

enum { KEY_OTHER, KEY_UP, KEY_DOWN, KEY_FORWARD, KEY_BACKWARD, KEY_ROLL, KEY_QUIT };

static int32_t decode(struct tb_event ev)
{
    if (ev.type != TB_EVENT_KEY) return KEY_OTHER;
    switch (ev.ch) {
    case 'k': case 'K': return KEY_UP;
    case 'j': case 'J': return KEY_DOWN;
    case 'n': case 'N': return KEY_BACKWARD;
    case 'r': case 'R': return KEY_ROLL;
    case 'q': case 'Q': return KEY_QUIT;
    }
    switch (ev.key) {
    case TB_KEY_ARROW_UP:   return KEY_UP;
    case TB_KEY_ARROW_DOWN: return KEY_DOWN;
    case TB_KEY_ENTER:      return KEY_FORWARD;
    case TB_KEY_ESC:
    case TB_KEY_CTRL_C:
    case TB_KEY_CTRL_D:     return KEY_QUIT;
    }
    return KEY_OTHER;
}

// Takes no arena: alloc_ aborts when full, which would leave the terminal
// raw.
static int32_t run(Week *w, Out *err)
{
    for (;;) {
        render(w, 0);
        struct tb_event ev = {0};
        int32_t r = tb_poll_event(&ev);
        if (r != TB_OK) {
            int32_t e = tb_last_errno();
            if (r == TB_ERR_POLL && e == EINTR) continue;
            tb_shutdown();
            return fail(err, S("terminal"), strerror(e));
        }

        Line *l       = w->lines.data + w->cursor;
        _Bool changed = 0;
        switch (decode(ev)) {
        case KEY_UP:       if (w->cursor > 0) w->cursor--;
                           break;
        case KEY_DOWN:     if (w->cursor < w->lines.len-1) w->cursor++;
                           break;
        case KEY_FORWARD:  changed = forward(l, w->today);
                           break;
        case KEY_BACKWARD: changed = backward(l);
                           break;
        case KEY_ROLL:     roll(w);
                           break;
        case KEY_QUIT:     tb_shutdown();
                           return 0;
        }
        if (changed) {
            int32_t e = save(w);
            if (e) {
                tb_shutdown();
                return fail(err, w->path, strerror(e));
            }
        }
    }
}

int main(int argc, char **argv)
{
    static char mem[1<<10];
    Arena scratch = {0};
    scratch.beg = mem;
    scratch.end = mem + countof(mem);
    Out err = newout(&scratch, 512, STDERR_FILENO);

    if (argc > 1) {
        append(&err, S("usage: weekly\n"));
        flush(&err);
        return 2;
    }

    Arena  arena = newarena((ptrdiff_t)1<<26);
    Arena *perm  = &arena;
    Week   w     = {0};

    // The week and the day are taken once: a run that crosses midnight
    // belongs to the day it started.
    time_t     now = time(0);
    struct tm *tm  = localtime(&now);
    char       name[32];
    size_t     len = tm ? strftime(name, sizeof(name), "%G-W%V", tm) : 0;
    if (!len) return fail(&err, S("time"), "cannot get the local week");
    w.name  = span(name, name+len);
    w.today = (tm->tm_wday + 6) % 7;
    w.rng   = (uint64_t)now;

    Str dir = fromcstr(getenv("WEEKLY_DIR"));
    if (!dir.len) {
        Str home = fromcstr(getenv("HOME"));
        if (!home.len) return fail(&err, S("HOME"), "not set");
        dir = concat(perm, home, S("/.local/share/weekly"));
    }
    dir = zstr(perm, dir);
    w.path = zstr(perm, concat(perm, concat(perm, dir, S("/")), w.name));
    w.tmp  = concat(perm, concat(perm, dir, S("/.")), w.name);
    w.tmp  = zstr(perm, concat(perm, w.tmp, S(".tmp")));

    int32_t e = isdir(dir.data);
    if (e) return fail(&err, dir, strerror(e));

    File  f      = load(w.path, perm);
    _Bool create = f.missing;
    Str   source = w.path;
    if (create) {
        source = zstr(perm, concat(perm, dir, S("/template")));
        f      = load(source, perm);
    }
    if (f.why) return fail(&err, source, f.why);

    Parsed p = parse(f.data, create, perm);
    if (p.badline) {
        append(&err, S("weekly: "));
        append(&err, source);
        append(&err, S(":"));
        appendi64(&err, p.badline);
        append(&err, S(": line marks a chore done\n"));
        flush(&err);
        return 1;
    }
    if (!p.lines.len) return fail(&err, source, "empty");
    w.lines  = p.lines;
    w.cursor = startline(w.lines, w.today);
    w.file   = newout(perm, 1<<12, -1);

    int32_t r = tb_init();
    if (r != TB_OK) return fail(&err, S("terminal"), (char *)tb_strerror(r));
    tb_set_output_mode(TB_OUTPUT_TRUECOLOR);
    tb_set_clear_attrs(FG, BG);

    if (create) {
        e = save(&w);
        if (e) {
            tb_shutdown();
            return fail(&err, w.path, strerror(e));
        }
    }
    return run(&w, &err);
}
