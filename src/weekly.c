// weekly: this week's chores, taken by hand or by a roll
//
// The file format is described in README.md. Every codepoint is one cell, as
// in reader: a title with wide characters may run past the right edge.

#include "../vendor/termbox2.h"
#include "prelude.c"
#include "tui.c"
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

static _Bool donetoday(Lines lines, int32_t today)
{
    for (ptrdiff_t i = 0; i < lines.len; i++) {
        Line l = lines.data[i];
        if (l.kind==DONE && l.day==today) return 1;
    }
    return 0;
}

// Free -> taken -> done -> free.
static void cycle(Line *l, int32_t today)
{
    switch (l->kind) {
    case FREE:    l->kind = PENDING;
                  l->day  = today;
                  break;
    case PENDING: l->kind = DONE;
                  l->day  = today;
                  break;
    case DONE:    l->kind = FREE;
                  l->day  = 0;
                  break;
    }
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
    _Bool     skip = avoid>=0 && lines.data[avoid].kind==FREE && nfree>1;
    ptrdiff_t k    = randint(rng, nfree-skip);
    ptrdiff_t i    = nthfree(lines, k);
    return skip && i>=avoid ? nthfree(lines, k+1) : i;  // step over avoid
}

// ---- Files --------------------------------------------------------------

typedef struct {
    Lines     lines;
    Str       name;    // "2026-W45"
    Str       path;    // z string
    Str       tmp;     // z string
    Out       file;    // fd is set by saveweek()
    uint64_t  rng;
    ptrdiff_t picked;  // rolled line, -1 if none
    int32_t   today;   // 0 = mon
} Week;

// Writes tmp, then renames it over path. Returns 0 or an errno.
static int32_t saveweek(Week *w)
{
    int32_t fd = open(w->tmp.data, O_WRONLY|O_CREAT|O_TRUNC, 0666);
    if (fd < 0) return errno;
    w->file.fd    = fd;
    w->file.len   = 0;
    w->file.flags = 0;
    errno = 0;
    serialize(&w->file, w->lines);
    return finishsave(w->path, w->tmp, w->file);
}

// ---- Screen -------------------------------------------------------------

static void drawline(int32_t y, int32_t width, char key, Line l, _Bool picked, int32_t today)
{
    uintattr_t bg   = picked ? PANEL : BG;
    uintattr_t bold = picked ? TB_BOLD : 0;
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

    for (int32_t x = 1; picked && x <= width; x++) {
        tb_set_cell(x, y, ' ', FG, bg);
    }
    if (picked) put(1, y, CYAN, bg, S("▸"));
    if (key) tb_set_cell(3, y, (unsigned char)key, CYAN, bg);
    if (l.kind != FREE) {
        put(5, y, l.kind==DONE ? DIM : tag, bg, daynames[l.day]);
    }
    put(9, y, tag, bg, mark);

    ptrdiff_t cols = width - 10;
    if (ulen(l.text) <= cols) {
        put(11, y, fg|bold, bg, l.text);
    } else {
        int32_t x = put(11, y, fg|bold, bg, prefix(l.text, cols-1));
        put(x, y, fg|bold, bg, S("…"));
    }
}

static void render(Week *w, _Bool rolling)
{
    int32_t width = tb_width() - 2;
    width = width<29 ? 29 : width>64 ? 64 : width;
    ptrdiff_t rows = tb_height() - HEAD - FOOT;
    if (rows < 1) rows = 1;
    ptrdiff_t top = w->picked >= rows ? w->picked - rows + 1 : 0;

    tb_clear();
    put(1, 0, FG|TB_BOLD, BG, S("WEEKLY"));
    put(9, 0, DIM, BG, w->name);
    tb_printf(19, 0, FG, BG, "%02td/%02td", count(w->lines, DONE), w->lines.len);
    static Str upper[7] = {
        {"MON", 3}, {"TUE", 3}, {"WED", 3}, {"THU", 3},
        {"FRI", 3}, {"SAT", 3}, {"SUN", 3},
    };
    uintattr_t color = donetoday(w->lines, w->today) ? ACID : MUTED;
    put(width-2, 0, color|TB_BOLD, BG, upper[w->today]);
    for (int32_t x = 1; x <= width; x++) {
        tb_set_cell(x, 1, 0x2501, MUTED, BG);  // ━
    }

    int32_t y = HEAD;
    for (ptrdiff_t i = top; i < w->lines.len && i-top < rows; i++) {
        drawline(y++, width, i<NKEYS ? keys[i] : 0, w->lines.data[i],
                 i==w->picked, w->today);
    }

    y++;
    if (rolling) {
        hint(1, y, S("any key"), S("skip"));
    } else {
        int32_t x = w->picked >= 0 ? hint(1, y, S("enter"), S("take"))
                                   : keyhint(y, w->lines.len, S("cycle"));
        if (count(w->lines, FREE)) x = hint(x, y, S("r"), S("roll"));
        hint(x, y, S("q"), S("quit"));
    }
    tb_present();
}

// Moves the highlight over free lines, slowing down onto the chosen one. A key
// cuts it short and is used up.
static void roll(Week *w)
{
    enum { N = 16 };
    ptrdiff_t nfree = count(w->lines, FREE);
    if (!nfree) return;

    // Built backwards, so no two neighbours are the same.
    ptrdiff_t seq[N+1];
    seq[N] = pickfree(w->lines, &w->rng, nfree, w->picked);
    for (ptrdiff_t i = N-1; i >= 0; i--) {
        seq[i] = pickfree(w->lines, &w->rng, nfree, seq[i+1]);
    }
    for (int32_t k = 0; nfree > 1 && k < N; k++) {
        w->picked = seq[k];
        render(w, 1);
        struct tb_event ev = {0};
        int32_t ms = 24 + 260*k*k*k/(N*N*N);  // ~1.3 s in all
        if (tb_peek_event(&ev, ms) == TB_OK && ev.type == TB_EVENT_KEY) break;
    }
    w->picked = seq[N];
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

        int32_t key = decode(ev);
        if (key == KEY_QUIT) {
            tb_shutdown();
            return 0;
        }
        if (key == KEY_ROLL) {
            roll(w);
            continue;
        }
        ptrdiff_t i = key - KEY_ITEM;
        if (key == KEY_ENTER) i = w->picked;
        if (key == KEY_ENTER || (ev.type == TB_EVENT_KEY && ev.ch)) {
            w->picked = -1;
        }
        if (i < 0 || i >= w->lines.len) continue;
        cycle(w->lines.data+i, w->today);
        int32_t e = saveweek(w);
        if (e) {
            tb_shutdown();
            return fail(err, w->path, strerror(e));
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
    w.picked = -1;
    w.file   = newout(perm, 1<<12, -1);

    int32_t r = tb_init();
    if (r != TB_OK) return fail(&err, S("terminal"), (char *)tb_strerror(r));
    tb_set_output_mode(TB_OUTPUT_TRUECOLOR);
    tb_set_clear_attrs(FG, BG);

    if (create) {
        e = saveweek(&w);
        if (e) {
            tb_shutdown();
            return fail(&err, w.path, strerror(e));
        }
    }
    return run(&w, &err);
}
