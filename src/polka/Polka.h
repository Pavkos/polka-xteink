#pragma once

/**
 * @file Polka.h
 * @brief «Полка»: the reader's card. Reading time, the place in each book and highlights
 *        go to the card's site; the places from the card's other devices (a Kindle, an
 *        iPhone), books sent from the site and the card's shared numbers come back.
 *
 * Everything Polka keeps lives in /.system/polka on the SD card. The reader calls the
 * hooks below; they only touch RAM (and the SD card when a session ends), never the
 * network. The network is used by pairing and sync(), which expect Wi-Fi to be up.
 */

#include <cstdint>
#include <array>
#include <functional>
#include <string>
#include <vector>

class Epub;
class GfxRenderer;

namespace polka {

constexpr const char* kVersion = "0.7.5";

enum class Result { Ok, Pending, Expired, NoNetwork, Unauthorized, Paused, Failed };

struct Status {
  bool paired = false;
  int card = 0;
  uint32_t lastSync = 0;        ///< unix time of the last successful sync, 0 = never
  std::string lastResult;       ///< one line about the last sync, for the screen
  int pendingSessions = 0;      ///< reading sessions not sent yet
  bool autoSync = true;         ///< sync before sleep after reading
  bool sleepQuote = false;      ///< a quote of the card on the sleep screen
};

void installReadingFont();
bool installRussianLanguage();
Status status();
/** Whether this reader has a card. Cheap: no card access after the first call. */
bool paired();
void setAutoSync(bool on);
void setSleepQuote(bool on);

// --- Reader hooks -------------------------------------------------------------------

/**
 * A stretch of reading just ended (a page was turned or the timer paused).
 * @param percent the place in the whole book, 0..100, as the reader's statistics have it.
 */
void readingInterval(const Epub& epub, uint32_t elapsedMs, bool pageTurned, int spineIndex, int page,
                     int pageCount, float percent);
/**
 * A page of a book without chapters (TXT, XTC, PDF) is on the screen. The time since the
 * previous page of the same book is reading time; a page open for over five minutes is not.
 * @param percent the place in the whole book, 0..100.
 */
void pageShown(const std::string& path, const std::string& title, const std::string& author, float percent);
/** A candidate is only acknowledged after the reader displayed and saved the selected page. */
struct ResumeTicket {
  std::string id;
  uint32_t stamp = 0;
};
bool pendingPlace(const Epub& epub, bool atStart, uint32_t localTime, ResumeTicket& ticket, int& spine, float& fraction);
float pendingPercent(const std::string& path, bool atStart, ResumeTicket& ticket);
void placeDisplayed(ResumeTicket& ticket);
// Recover an older firmware's acknowledged but internally inconsistent catalog entry.
void reconcileDisplayed(const Epub& epub, int spine, int page, int pages, float fraction);
/** The reader saved its own statistics: keep the running session safe too. */
void checkpoint();
/** The book was closed: the session ends. */
void bookClosed();

// --- A rating and a line to oneself, set when the book is finished ---------------------

struct Mark {
  int rating = 0;    ///< 1..5, 0 = none
  std::string line;  ///< up to 280 characters
};
Mark mark(const std::string& path);

/** A book on this reader that was read with the card, here or on another device, for the list where any of them can be rated. */
struct ReadBook {
  std::string path, title, author;
  int percent = 0;       ///< 0..100
  int rating = 0;        ///< 1..5, 0 = none
  std::string line;
  uint32_t lastRead = 0;
};
/** Those books, the last read first. */
std::vector<ReadBook> readBooks(size_t limit);
void setRating(const std::string& path, const std::string& title, const std::string& author, int rating);
void setLine(const std::string& path, const std::string& title, const std::string& author, const std::string& line);

// --- Pairing ------------------------------------------------------------------------

struct PairTicket {
  std::string code;   ///< six digits to show as «482 913»
  std::string url;    ///< the page that confirms the pairing, for a QR code
  std::string poll;   ///< the claim ticket, kept in RAM only
  uint32_t expires = 0;
};

/** Asks the site for a pairing code. Wi-Fi must be up. */
Result pairStart(PairTicket& out, std::string& error);
/** Asks whether the reader confirmed the code: Ok (paired), Pending or Expired. */
Result pairPoll(const PairTicket& ticket, std::string& error);
/** Forgets the card on this device (and, with Wi-Fi up, tells the site). */
void unlink(bool tellServer);

// --- Sync ---------------------------------------------------------------------------

using Progress = std::function<void(const char*)>;

struct SyncReport {
  int sessions = 0;  ///< reading sessions sent
  int places = 0;    ///< books moved to a place from another device
  int quotes = 0;    ///< books whose highlights were sent
  int books = 0;     ///< books downloaded
  std::string error;
};

/** One full exchange with the site. Wi-Fi must be up; blocks for its whole length. */
Result sync(const Progress& progress, SyncReport& report);
/** Asks a sync running in another task to stop at its next step (a download is dropped). */
void cancelWork();

// --- The card's library: books kept on the site that are not on this reader -------------

struct LibraryBook {
  std::string id, name, title, authors, shelf;
  uint32_t size = 0;
  int parts = 1;
};
struct LibraryPage {
  std::vector<LibraryBook> books;  ///< up to ten
  std::string next;                ///< pass as `after` for the next page; empty at the end
};
/** One page of the list. Wi-Fi must be up. */
Result libraryPage(const std::string& after, LibraryPage& out, std::string& error);
/** Downloads the book into /Polka/<shelf>/ and tells the site. Wi-Fi must be up. */
Result libraryFetch(const LibraryBook& book, std::string& savedPath, std::string& error);

/**
 * Called on the way to sleep: with a card, unsent reading and a known Wi-Fi network in
 * range, connects, syncs and turns Wi-Fi off again. Returns true when it synced.
 */
bool syncBeforeSleep(GfxRenderer& renderer);

// --- What the card knows (cached by the last sync) -------------------------------------

struct Reading {
  bool ok = false;
  int16_t timezoneMinutes = 0;
  std::array<uint32_t,31> days{};  ///< oldest to newest, ending on the snapshot date
  uint32_t time = 0;          ///< when the site made the snapshot
  uint32_t today = 0, week = 0, total = 0;  ///< seconds, all devices of the card
  uint32_t streak = 0, daysRead = 0, finishedYear = 0, goal = 0, quotes = 0;
};
Reading reading();

struct Quote {
  std::string text, title, authors;
};
/** One of the card's quotes that fits a screen; false when there is none cached. */
bool randomQuote(Quote& out);

/** Draws a quote as the sleep screen. False (nothing drawn) when off or there is no quote. */
bool renderSleepQuote(GfxRenderer& renderer);

/** Breaks text into lines no wider than maxWidth for the given font. */
void wrapText(const GfxRenderer& renderer, int fontId, const std::string& text, int maxWidth, size_t maxLines,
              std::function<void(const std::string&)> line);

}  // namespace polka
