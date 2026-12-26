XII sbase port
================

This directory vendors the non-network sbase sources used by the XII
base image.  The upstream revision is pinned in `UPSTREAM.json`:

  https://git.suckless.org/sbase/
  git://git.suckless.org/sbase
  commit c546c3a5724c81cee9a11d816a38ccdf17472129

The command, libutf, libutil and make sources are verbatim copies.  The
MIT license is in `LICENSE`; `UPSTREAM.json` records the SHA-256 and git
blob of every vendored file so a later upstream refresh can be audited.

Protocol for XII changes
--------------------------
Keep upstream files pristine.  Build-time or platform compatibility work
belongs under `glue/` and must state the upstream file and commit it was
derived from.  Do not edit a copied upstream `.c` file to hide a compiler,
libc or kernel defect; fix the owning layer instead, or record an honest
build exclusion.

Current glue
------------
* `glue/uniq.c` is a derived copy of `uniq.c` that refuses an input and
  output path naming the same file before `fopen(..., "w")` truncates it.
  Upstream otherwise silently emits an empty result.
* `glue/seq.c` is a derived copy of `seq.c` whose loop accepts a
  one-ulp-scale tolerance.  Upstream binary64 accumulation omits a
  decimal endpoint for inputs such as `seq 0.1 0.1 0.3`.
* `glue/rev.c` fixes the inverted `UTF8_POINT` predicate at this commit,
  which made upstream `rev` emit ASCII lines unchanged.
* `glue/od.c` consumes the width digit after `-t`; upstream otherwise
  rejects supported forms such as `-t x1` with a usage diagnostic.
  It also consumes C/S/I/L suffixes, rejects widths beyond 64 bits,
  uses unsigned accumulation, sign extends decimal values and zero-pads
  hexadecimal/octal fields.
  It prints `-c`, collapses repeated lines unless `-v`, and lines
  fields up like other `od` programs.

* `glue/grep.c` adds `-r -o -A -B -C -m -L`, names files in `-c`, and
  applies `-w`, `-x` and `-F` wherever they stand on the command line.
* `glue/head.c` adds `-c` and negative counts, `glue/cat.c` adds
  `-A -b -E -e -n -s -T -t -v`, `glue/sleep.c` accepts fractions and
  units.
* `glue/tail.c` flushes the file header before it writes the lines.
* `glue/tr.c` accepts `\0` in a set.
* `glue/sed.c` adds `-i`, the `I` flag and `\t`, rejects unknown `s`
  flags and prints the last line when `N` finds no next one.
* `glue/find.c` adds `-iname -maxdepth -mindepth -empty -delete -not`
  and starts at `.` without a path.
* `glue/expr.c` adds `length`, `index` and `substr`, and returns 1 for
  the string `0`.
* `glue/date.c` reads dates and `@seconds` after `-d` and adds `-r`.

Build exclusions
----------------
* `bc` is not built.  The pinned tree contains `bc.y`, not the generated
  `bc.c`, and the build environment has no yacc/bison.  There is
  no fake or hand-written bc in this port.
* `tftp` is not built.  Networking is outside XII's current scope.
* Upstream `tests/` and manual pages are not copied; XII has its own
  tests and its own manual-page formats.

* `glue/cron.c` fixes one-based month matching, wildcard-step offsets,
  empty list items and reversed range rejection; validates config before
  daemonizing and reaps exited jobs without treating stopped jobs as done.
  It retains the upstream restricted grammar (no mixed ranges/lists, no
  special @ forms, day-of-month and weekday both must match).

* `glue/touch.c` drops the time-zone adjustment of a `Z` suffix.  XII keeps
  time in UTC and picolibc's `struct tm` has no `tm_gmtoff` or `tm_zone`.

Every command except `cols`, `getconf`, `logger`, `tftp`, `sync`,
`ed` and `mknod` is built from here with picolibc and `libc/src/posix.c`.
