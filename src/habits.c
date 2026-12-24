// habits: daily habits, toggled by letter
//
// The file format is described in README.md. Every codepoint is one cell, as
// in reader: a name with wide characters may run past the right edge.

#include "../vendor/termbox2.h"
#include "prelude.c"
#include "tui.c"
#include <time.h>

// ---- Day model ----------------------------------------------------------

typedef struct {
    char *mark;  // first byte of its line, inside the day buffer
    Str   name;
} Habit;

typedef struct {
    Habit    *data;
    ptrdiff_t len;
} Habits;

// "- x" good, "+ x" good done, "! x" bad, "* x" bad done (a lapse).
static _Bool ishabit(Str line)
{
    if (line.len < 2 || line.data[1] != ' ') return 0;
    char c = line.data[0];
    return c=='-' || c=='+' || c=='!' || c=='*';
}

static _Bool isbad(char mark)
{
    return mark=='!' || mark=='*';
}

// Good habits first, then bad, each in file order: that is the display and
// key order. A toggle never moves a habit between groups, so it is fixed.
// Habits point into day, so a toggle edits the buffer that gets saved.
static Habits parse(Str day, Arena *perm)
{
    ptrdiff_t lines = 1;
    for (ptrdiff_t i = 0; i < day.len; i++) {
        lines += day.data[i] == '\n';
    }
    Habits r = {0};
    r.data = new(perm, lines, Habit);
    for (int32_t bad = 0; bad < 2; bad++) {
        Cut c = {0};
        c.tail = day;
        while (c.tail.len) {
            c = cut(c.tail, '\n');
            if (!ishabit(c.head) || isbad(c.head.data[0])!=bad) continue;
            Habit *h = r.data + r.len++;
            h->mark = c.head.data;
            h->name = cut(substring(c.head, 2), '\r').head;
        }
    }
    return r;
}

static void toggle(Habit *h)
{
    switch (*h->mark) {
    case '-': *h->mark = '+'; break;
    case '+': *h->mark = '-'; break;
    case '!': *h->mark = '*'; break;
    case '*': *h->mark = '!'; break;
    }
}

// Good habits only: avoiding a bad one is not a goal to count.
typedef struct {
    ptrdiff_t done;
    ptrdiff_t total;
} Tally;

static Tally tally(Habits hs)
{
    Tally t = {0};
    for (ptrdiff_t i = 0; i < hs.len; i++) {
        char m = *hs.data[i].mark;
        t.total += !isbad(m);
        t.done  += m == '+';
    }
    return t;
}

// ---- Dates --------------------------------------------------------------

// Proleptic Gregorian calendar as a count of days, after Howard Hinnant's
// days_from_civil and civil_from_days. Plain arithmetic: no time zone and
// no DST, so a day is always one step.
static int32_t digits(Str s, ptrdiff_t at, ptrdiff_t n)
{
    int32_t r = 0;
    for (ptrdiff_t i = at; i < at+n; i++) {
        r = r*10 + (s.data[i] - '0');
    }
    return r;
}

// YYYY-MM-DD moved by n days; the input itself if it would leave
// 0000-03-01..9999-12-31.
static Str shiftday(Str date, int32_t n, Arena *a)
{
    assert(date.len == 10);
    int32_t y = digits(date, 0, 4);
    int32_t m = digits(date, 5, 2);
    int32_t d = digits(date, 8, 2);

    // Days since 0000-03-01: years start in March, so the leap day ends
    // one. Staying in range keeps z non-negative, which the divisions
    // below rely on; the two months before are given up.
    y -= m <= 2;
    int32_t doy = (153*(m>2 ? m-3 : m+9) + 2)/5 + d - 1;
    int32_t z   = y*365 + y/4 - y/100 + y/400 + doy + n;
    if (y < 0 || z < 0 || z > 3652364) {
        return date;
    }

    int32_t era = z / 146097;
    int32_t doe = z - era*146097;
    int32_t yoe = (doe - doe/1460 + doe/36524 - doe/146096) / 365;
    doy = doe - (365*yoe + yoe/4 - yoe/100);
    int32_t mp = (5*doy + 2)/153;
    d = doy - (153*mp + 2)/5 + 1;
    m = mp<10 ? mp+3 : mp-9;
    y = era*400 + yoe + (m <= 2);

    Str     r       = {new(a, 10, char), 10};
    int32_t parts[] = {y, m, d};
    char   *at      = r.data + 10;
    for (int32_t i = 2; i >= 0; i--) {
        for (int32_t w = i ? 2 : 4; w; w--) {
            *--at     = (char)('0' + parts[i]%10);
            parts[i] /= 10;
        }
        if (i) *--at = '-';
    }
    return r;
}

// ---- Files --------------------------------------------------------------

typedef struct {
    Str    date;   // inside path
    Str    path;   // z string
    Str    tmp;    // z string
    Str    data;
    Habits hs;
    _Bool  fresh;  // built from the template, no file yet
    _Bool  today;
} Day;

// Reads dir/DATE.md, or builds it from dir/template without writing, so
// browsing back creates nothing. On failure returns why and sets where.
static char *loadday(Day *d, Str dir, Str date, Arena *perm, Str *where)
{
    Day r = {0};
    r.path = concat(perm, concat(perm, dir, S("/")), date);
    r.path = zstr(perm, concat(perm, r.path, S(".md")));
    r.date = span(r.path.data+dir.len+1, r.path.data+dir.len+1+date.len);
    r.tmp  = concat(perm, concat(perm, dir, S("/.")), date);
    r.tmp  = zstr(perm, concat(perm, r.tmp, S(".md.tmp")));
    *d = r;

    File f = load(r.path, perm);
    if (f.missing) {
        *where = zstr(perm, concat(perm, dir, S("/template")));
        f = load(*where, perm);
        if (f.why) return f.why;
        Str head = concat(perm, concat(perm, S("# "), r.date), S("\n"));
        f.data   = concat(perm, head, f.data);
        d->fresh = 1;
    } else if (f.why) {
        *where = r.path;
        return f.why;
    }
    d->data = f.data;
    d->hs   = parse(d->data, perm);
    return 0;
}

// ---- Screen -------------------------------------------------------------

static void drawhabit(int32_t y, int32_t width, char key, Habit h)
{
    uintattr_t tag  = MUTED;
    uintattr_t fg   = FG;
    Str        mark = S("·");
    switch (*h.mark) {
    case '+': mark = S("■");
              tag  = ACID;
              fg   = DIM;
              break;
    case '*': mark = S("■");
              tag  = WARN;
              break;
    }

    if (key) put(3, y, CYAN, BG, span(&key, &key+1));
    put(5, y, tag, BG, mark);

    ptrdiff_t cols = width - 6;
    if (ulen(h.name) <= cols) {
        put(7, y, fg, BG, h.name);
    } else {
        int32_t x = put(7, y, fg, BG, prefix(h.name, cols-1));
        put(x, y, fg, BG, S("…"));
    }
}

// Rows that do not fit are cut off: there is no cursor to scroll by.
static void render(Day *d)
{
    int32_t width = tb_width() - 2;
    width = width<32 ? 32 : width>64 ? 64 : width;
    int32_t bottom = tb_height() - FOOT;
    Habits  hs     = d->hs;
    Tally   t      = tally(hs);

    tb_clear();
    put(1, 0, FG|TB_BOLD, BG, S("HABITS"));
    put(9, 0, DIM, BG, d->date);
    tb_printf(21, 0, t.total && t.done==t.total ? ACID : FG, BG,
              "%02td/%02td", t.done, t.total);
    if (d->today) {
        put(width-4, 0, FG|TB_BOLD, BG, S("TODAY"));
    } else if (d->fresh) {
        put(width-2, 0, MUTED, BG, S("NEW"));
    }
    for (int32_t x = 1; x <= width; x++) {
        tb_set_cell(x, 1, 0x2501, MUTED, BG);  // ━
    }

    int32_t y = HEAD;
    for (ptrdiff_t i = 0; i < hs.len && y < bottom; i++) {
        Habit h = hs.data[i];
        if (i && isbad(*h.mark) && !isbad(*hs.data[i-1].mark)) {
            if (++y == bottom) break;  // a gap before the bad ones
        }
        drawhabit(y++, width, i<NKEYS ? keys[i] : 0, h);
    }

    y++;
    int32_t x = keyhint(y, hs.len, S("toggle"));
    x = hint(x, y, S("p/n"), S("day"));
    hint(x, y, S("q"), S("quit"));
    tb_present();
}

// ---- Application --------------------------------------------------------

static int32_t fail(Out *err, Str what, char *why)
{
    append(err, S("habits: "));
    append(err, what);
    append(err, S(": "));
    append(err, fromcstr(why));
    append(err, S("\n"));
    flush(err);
    return 1;
}

typedef struct {
    Day   day;
    Str   dir;    // z string
    Str   today;
    Arena base;   // perm before the day on screen
} App;

// Each switch resets perm to base, so browsing does not grow it. A day is a
// few KiB, far from the size where alloc_ aborts and leaves the terminal raw.
static int32_t run(App *a, Arena *perm, Out *err)
{
    Day *d = &a->day;
    for (;;) {
        render(d);
        struct tb_event ev = {0};
        int32_t r = tb_poll_event(&ev);
        if (r != TB_OK) {
            int32_t e = tb_last_errno();
            if (r == TB_ERR_POLL && e == EINTR) continue;
            tb_shutdown();
            return fail(err, S("terminal"), strerror(e));
        }

        int32_t key = decode(ev);
        int32_t by  = 0;
        switch (key) {
        case KEY_OTHER: break;
        case KEY_PREV:  by = -1;
                        break;
        case KEY_NEXT:  by = !d->today;  // never past today
                        break;
        case KEY_QUIT:  tb_shutdown();
                        return 0;
        default:        if (key < KEY_ITEM || key-KEY_ITEM >= d->hs.len) break;
                        toggle(d->hs.data + (key-KEY_ITEM));
                        int32_t e = save(d->path, d->tmp, d->data);
                        if (e) {
                            tb_shutdown();
                            return fail(err, d->path, strerror(e));
                        }
                        d->fresh = 0;  // the template made a file
        }

        if (by) {
            char  mem[16];
            Arena tmp = {mem, mem + countof(mem)};
            Str   date  = shiftday(d->date, by, &tmp);
            Str   where = {0};
            *perm = a->base;
            char *why = loadday(d, a->dir, date, perm, &where);
            if (why) {
                tb_shutdown();
                return fail(err, where, why);
            }
            d->today = equals(d->date, a->today);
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
        append(&err, S("usage: habits\n"));
        flush(&err);
        return 2;
    }

    Arena  arena = newarena((ptrdiff_t)1<<26);
    Arena *perm  = &arena;
    App    a     = {0};

    // The day is taken once: a run that crosses midnight belongs to the day
    // it started, and n stops there. Anything but ten characters is a year
    // outside 1000-9999, which shiftday does not take.
    time_t     now = time(0);
    struct tm *tm  = localtime(&now);
    char       today[16];
    size_t     len = tm ? strftime(today, sizeof(today), "%Y-%m-%d", tm) : 0;
    if (len != 10) return fail(&err, S("time"), "cannot get the local date");
    a.today = span(today, today+len);

    Str dir = fromcstr(getenv("HABITS_DIR"));
    if (!dir.len) {
        Str home = fromcstr(getenv("HOME"));
        if (!home.len) return fail(&err, S("HOME"), "not set");
        dir = concat(perm, home, S("/.local/share/habits"));
    }
    a.dir = zstr(perm, dir);
    int32_t e = isdir(a.dir.data);
    if (e) return fail(&err, a.dir, strerror(e));

    a.base = *perm;
    Str   where = {0};
    char *why   = loadday(&a.day, a.dir, a.today, perm, &where);
    if (why) return fail(&err, where, why);
    a.day.today = 1;

    int32_t r = tb_init();
    if (r != TB_OK) return fail(&err, S("terminal"), (char *)tb_strerror(r));
    tb_set_output_mode(TB_OUTPUT_TRUECOLOR);
    tb_set_clear_attrs(FG, BG);

    if (a.day.fresh) {
        e = save(a.day.path, a.day.tmp, a.day.data);
        if (e) {
            tb_shutdown();
            return fail(&err, a.day.path, strerror(e));
        }
        a.day.fresh = 0;
    }
    return run(&a, perm, &err);
}
