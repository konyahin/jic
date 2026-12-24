enum {
    BG    = 0x0a0d10,
    PANEL = 0x181c20,
    FG    = 0xe7ece8,
    DIM   = 0x8b969b,
    MUTED = 0x56636b,
    ACID  = 0xc9ff3d,  // done
    WARN  = 0xff3d5a,  // a lapse
    CYAN  = 0x2ad6ff,  // keys
};

enum { HEAD = 3, FOOT = 2 };  // rows around the list

// a-z without the commands n, p, q and r, in display order.
static char keys[] = "abcdefghijklmostuvwxyz";
enum { NKEYS = countof(keys) - 1 };

// Returns the column after the text.
static int32_t put(int32_t x, int32_t y, uintattr_t fg, uintattr_t bg, Str s)
{
    tb_printf(x, y, fg, bg, "%.*s", (int)s.len, s.data);
    return x + (int32_t)ulen(s);
}

static int32_t hint(int32_t x, int32_t y, Str key, Str what)
{
    if (x > 1) x = put(x, y, MUTED, BG, S(" · "));
    x = put(x, y, CYAN, BG, key);
    return put(x+1, y, DIM, BG, what);
}

static int32_t keyhint(int32_t y, ptrdiff_t len, Str action)
{
    if (!len) return 1;
    char range[] = {'a', '-', keys[(len<NKEYS ? len : NKEYS) - 1]};
    return hint(1, y, span(range, range + (len>1 ? 3 : 1)), action);
}

enum { KEY_OTHER, KEY_PREV, KEY_NEXT, KEY_QUIT, KEY_ROLL, KEY_ENTER, KEY_ITEM };  // KEY_ITEM+i

static int32_t decode(struct tb_event ev)
{
    if (ev.type != TB_EVENT_KEY) return KEY_OTHER;
    uint32_t ch = ev.ch>='A' && ev.ch<='Z' ? ev.ch+('a'-'A') : ev.ch;
    switch (ch) {
    case 'p': return KEY_PREV;
    case 'n': return KEY_NEXT;
    case 'r': return KEY_ROLL;
    case 'q': return KEY_QUIT;
    }
    for (int32_t i = 0; ch && i < NKEYS; i++) {
        if (ch == (unsigned char)keys[i]) return KEY_ITEM + i;
    }
    switch (ev.key) {
    case TB_KEY_ARROW_LEFT:  return KEY_PREV;
    case TB_KEY_ARROW_RIGHT: return KEY_NEXT;
    case TB_KEY_ENTER:       return KEY_ENTER;
    case TB_KEY_ESC:
    case TB_KEY_CTRL_C:
    case TB_KEY_CTRL_D:      return KEY_QUIT;
    }
    return KEY_OTHER;
}
