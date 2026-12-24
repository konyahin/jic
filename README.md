# jic

A home for small terminal utilities. Built for [iSH](https://ish.app)
(Alpine Linux, i686) on iPhone, runs on any POSIX terminal.

## Tools

- `try`: scratch pad for trying out ideas.
- `reader FILE`: pager for text files; `n` and `p` turn pages, `q` quits.
- `weekly`: this week's chores, taken by hand or by a roll; see below.
- `habits`: daily habits, toggled by letter; see below.

## Build

```
make            # build/NAME
make debug      # build/debug/NAME, UBSan traps at the faulting line
make test       # prelude self-test with a fuzz loop, ITERS=n
make cross      # build/i686/NAME, static musl via zig
make deploy     # cross, then copy to DEST (iCloud logs/bin)
```

The vendored termbox2 is patched: `tb_print_ex` no longer returns
`TB_ERR_OUT_OF_BOUNDS` when the start point is off screen. Its loop already
clips each cell, so a line starting left of the screen now shows its visible
part instead of nothing. Reapply after upgrading: delete this check at the
top of `tb_print_ex`:

```c
if (!cellbuf_in_bounds(&global.back, x, y)) {
    return TB_ERR_OUT_OF_BOUNDS;
}
```

A tool is `src/NAME.c`: it includes `vendor/termbox2.h`, then `prelude.c`,
and defines its own `main`, which sets up the arenas it needs. Add `NAME` to
`TOOLS` in the Makefile.

## weekly

```
 WEEKLY  2026-W52  04/12            THU
 ━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━

   a mon ■ reading
 ▸ b     · chess
   c thu ? boxing
   d sun ? gym

 enter take · r roll · q quit
```

Press a chore's letter to cycle through free (`·`), taken for today (`?`),
done (`■`) and back to free. The first 22 chores get letters in file order,
`a`–`z` except `n`, `p`, `q` and `r`. Case doesn't matter. Marking a chore done
replaces its scheduled day with today, the local day when weekly started.
The weekday in the header is green if at least one chore is marked done
today and dim otherwise.

`r` highlights a random free chore. Any key skips the animation. Once it
stops, `enter` takes the highlighted chore, `r` rolls again and a chore's
letter clears the highlight and cycles that chore. `q`, Esc, `^C` and `^D`
quit.

The week file is `$WEEKLY_DIR/YYYY-Www` (ISO 8601 week), created as a copy
of `$WEEKLY_DIR/template`. One line is one chore:

```
mon?: taken for Monday, not done yet
tue: done on Tuesday
anything else is a free chore
```

The template may schedule chores with `<day>?: `, but a done line in it is
an error. Editing it changes nothing until next week.

`WEEKLY_DIR` defaults to `$HOME/.local/share/weekly`; the directory must
exist. iSH defaults to UTC, so set the timezone too; the sign is inverted,
`UTC-3` is UTC+3:

```sh
export TZ=UTC-3
export WEEKLY_DIR=/mnt/icloud/weekly
```

Every change is saved at once through a temporary file and `rename`, without
`fsync`. There is no locking: the last save wins over a hand edit made
meanwhile.

## habits

```
 HABITS  2026-12-24  01/02         TODAY
 ━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━

   a ■ exercise
   b · reading

   c · smoking
   d ■ alcohol

 a-d toggle · p/n day · q quit
```

A letter toggles its habit. Good habits come first, then bad ones; the
counter is good habits done, and turns green when all of them are. Up to 22
habits get keys, `a`-`z` except `n`, `p`, `q` and `r`. `p`/`n` or the arrows go
one day back and forward, never past the day `habits` started on. `q`, Esc,
`^C` and `^D` quit.

The day file is `$HABITS_DIR/YYYY-MM-DD.md`. Today's is created at start as
`# YYYY-MM-DD` and then a copy of `$HABITS_DIR/template`. A past day with no
file is shown from the template, marked `NEW`, and written only once
something in it is toggled. One habit is one line:

```
- good habit, not done
+ good habit, done
! bad habit, not done
* bad habit, done (a lapse)
```

Every other line is kept byte for byte, so day files can be edited by hand.
The file is never reordered.

`HABITS_DIR` defaults to `$HOME/.local/share/habits`; the directory must
exist. Set `TZ` as for weekly. Saving works the same: each toggle is written
at once through a temporary file and `rename`, without `fsync`, with no
locking.

## License

Public domain, see [LICENSE](LICENSE) (Unlicense).
`vendor/termbox2.h` keeps its own MIT license.
