# Polka for Xteink X4 Pro

Current user guide, installation and signed update channel: [Полка 0.7.5](polka-x4-release.md). The notes below describe the base and protocol implementation.

«Полка» (Polka) is a reader's card: one account for an Xteink, a Kindle (KOReader plugin) and an
iPhone. This fork is Inx Pro 1.3.0 with a thin Polka layer on top. The card works with the reader, Home, Library and Statistics:

- **pairing** with a card: a QR code and a six-digit code on the reader, confirmed on the site;
- **sync**: reading sessions, the place in each book and highlights go to the card; places from
  the card's other devices come back, and a book that was read further elsewhere opens there;
- **every format** Inx Pro reads: EPUB (by chapter), TXT, XTC and PDF (by the share of the book);
- **books from the site**: files sent to this reader are downloaded to `/Polka/<shelf>/`;
- **the card's library**: the books kept on the site that are not on this reader, to download
  one by one (Полка → «Библиотека билета»);
- **a rating and a line to oneself**, shared with the card: on the end-of-book screen of an EPUB,
  and for any book read here at any time (Полка → «Оценить книгу»);
- **the card's numbers** above the local charts in Statistics: today, this week, days in a row, the year's goal;
- **a quote on the sleep screen** (off by default);
- **sync on the way to sleep** after reading, when a saved Wi-Fi network is in range.

The screen is the first item of *Apps*: **Полка**.

## Where the code is

| File | What |
| --- | --- |
| `src/polka/Polka.h`, `Polka.cpp` | everything without a screen: state, journal, HTTP, sync |
| `src/polka/PolkaActivity.*` | the Polka screen (pairing, sync, switches, the card's library) |
| `src/polka/PolkaEnd.*` | the stars and the line on the end-of-book screen |
| `src/polka/PolkaKeyboardActivity.*` | a touch keyboard with Russian letters (Inx Pro's own is one byte per key) |
| `src/activity/reader/Epub/EpubReadingStats.cpp` | `polka::readingInterval()` next to Inx's own page timer; `polka::checkpoint()` in `save()` |
| `src/activity/reader/Epub/EpubActivity.cpp` | `polka::pendingPlace()` from the shared opening path; acknowledge after drawing and saving; `polka_end::render()` and `polka_end::tap()` on the finished screen; `polka::bookClosed()` in `onExit()` |
| `src/activity/reader/TxtReaderActivity.cpp`, `XtcReaderActivity.cpp`, `PdfReaderActivity.cpp` | `polka::pageShown()` after a page is drawn, `polka::bookClosed()` in `onExit()`; TXT and XTC also take a waiting place when opened |
| `src/activity/system/SleepActivity.cpp` | `polka::renderSleepQuote()` first in `onEnter()` |
| `src/main.cpp` | `polka::bookClosed(); polka::syncBeforeSleep()` in `enterDeepSleep()` |
| `src/activity/settings/AppsActivity.*` | the «Полка» row |
| `sdcard/.system/lang/ru/translate.yml` | Russian for Inx Pro's own interface (copy to the SD card) |
| `test/polka-host/` | `Polka.cpp` built for a computer and run against a local copy of the site |

The reader hooks only touch RAM (and the SD card when a session ends). The network is used by
pairing and `polka::sync()` only.

## What is kept on the SD card

Everything is in `/.system/polka/`:

| File | What |
| --- | --- |
| `config.json` | the device key, the card number, switches, the sync cursor |
| `books.json` | books read on this device: path, place, rating and line, a place waiting to be opened at, what was already sent |
| `journal.jsonl` | reading sessions not sent yet, one per line |
| `current.json` | the running session, so a power loss does not lose it |
| `reading.json`, `quotes.json` | the card's numbers and quotes from the last sync |

A session is a stretch of reading in one book with pauses under ten minutes. Shorter than 15
seconds it is not recorded; from 5 seconds it still moves the place. Nothing is recorded without
a card or while the clock is not set. A sync sets an unset clock from the site's answer (and
writes it to the RTC); Settings → time sync does it properly.

A book is identified the way KOReader does it (partial MD5 of the file), so the same file on a
Kindle and on the Xteink is one book on the card. The place of an EPUB travels as the spine item
and a fraction of it. Another edition of the same book, and a book without chapters, give only
a share of the whole book: for an EPUB the chapter is then found by size, as «Go to percent»
does. A place that comes from the card is not written into Inx Pro's own progress file: it
waits in `books.json` until the intended page has been rendered and saved. A catalog-only percent is used when no precise place is available. Explicit bookmarks take precedence.

At every sync the layer looks through the SD card for books it does not know yet (EPUB, TXT,
XTC, PDF; hidden folders, `fonts`, `dictionaries`, `firmware` and `sleep` are skipped; up to 200
new files a sync, 700 in all) and tells the site about them, so the places the card's other
devices have in them come here too. A long list goes to the site in parts of 250.

The reader's id for the card is `inx-<MAC>`. It is deliberately not the id of the earlier
CrossInk-based Polka firmware (`esp32-<MAC>`): to the card this is a new reader, so the places
the old firmware left there arrive like any other device's. Do not unlink or remove the old
reader from the card before the first sync of this one: removing a reader deletes its places.

In TXT, XTC and PDF there is no page timer in Inx Pro, so the time between two pages of the same
book is the reading time; a page left open for more than five minutes is not counted.

A rating (1–5) and a line (up to 280 characters) carry the time they were set; the newest edit
wins, whichever device it comes from.

## The server

`https://polka.ikorkod.workers.dev` by default; `"server": "https://…"` in `config.json`
overrides it. The API is described in the `server` repository, `docs/DEVICE_API.md`
(`pair/start`, `pair/poll`, `device/sync`, `device/file`, `device/ack`, `device/reading`,
`device/quotes`, `device/unlink`). The device says `kind: "xteink"`.

## Build

```sh
git submodule update --init --recursive
pio run -e x4pro
```

## Test

`test/polka-host/` builds `Polka.cpp` with stand-ins for the SD card, Wi-Fi and the screen and
drives it against a local copy of the site: pairing, sessions, a power loss, highlights, the
card's numbers, the sleep quote, a place from an iPhone (the same file and another edition), a
book without chapters, a rating and a line, the card's library, a book from the site, sync
before sleep, removal on the site.

```sh
# in the server repository
PORT=8790 ./test/reset-local.sh
# here (after `pio run`, ArduinoJson is found in .pio/libdeps; otherwise set ARDUINOJSON)
test/polka-host/build.sh
POLKA_SERVER_REPO=<path to server> POLKA_BASE=http://127.0.0.1:8790 node test/polka-host/run.mjs
```

## Not done yet

- Highlights are sent for EPUB only (Inx Pro keeps them for EPUB only).
- The stars on the end-of-book screen are for EPUB, in portrait, by touch. Any other book, and
  any other moment, is covered by Полка → «Оценить книгу», which also works with the buttons.
- The library lists the books whose files are kept on the site and that this reader can open
  (EPUB, TXT, XTC). Books known to the card only by name (a Kindle's own files) are not listed.
- Downloaded books appear in the folder view; Inx Pro's library index is rebuilt by its own
  *Generate Metadata* action.

## Reading layout and resume (0.7.3)

The global text profile has 32 px of top padding, 24 px on each side, 16 px below and 112% line height.
A short tap on the top edge opens Back, Aa, Contents and Bookmark. The top-right corner still adds a bookmark directly. Full justification leaves a ragged edge on a sparse line instead of stretching spaces.
EPUB pagination and hit testing also reserve the rotated screen bezel. The new footer shows time or pages
left in the chapter and the total book percent. The fallback while learning the reader's pace is a page
count. Existing custom profiles remain editable. The X4 Pro app includes Literata and its SIL OFL license. It installs missing faces under `/fonts/Literata/` on first boot and preserves any existing files.

EPUB progress accepts the historical 16-byte format and writes chapter/page, previous page count,
wall clock, a text fingerprint independent of line breaks and a layout signature (24 bytes).
If a saved layout changes, the reader looks for that fragment in the same chapter and uses chapter
fraction if there is no match. A second progress file survives interrupted publication. An explicit
bookmark never acknowledges a pending card position. TXT additionally remembers a byte offset; XTC
uses a page fraction, and reflowed PDF accepts the chunk plus page fraction. A percent alone from
another reader is approximate. The local and card totals shown in Statistics overlap and are never summed.

To run the isolated position regressions, build `test/polka-host/build.sh` and run
`python3 test/polka-host/resume_test.py`. No paired device or network is required.

The SDL framebuffer tests use the X4 Pro target and Crosspoint Simulator commit
`84c3421da6f707d6ebe919b3fafca7387ff06464`. For this dependency revision, apply
`test/polka-host/simulator-84c3421.patch` inside the simulator dependency before building
`pio run -e simulator`. It adapts the desktop HAL, not the physical firmware. Set
`CROSSPOINT_SIM_SD` to an isolated test SD folder and `INX_SIM_OPEN_BOOK` to its absolute
reader path (e.g. `/Books/Example.epub`) or set `INX_SIM_OPEN_STATISTICS=1`. The reader logs
the chapter, page, text inset and saved fingerprint only after rendering.
