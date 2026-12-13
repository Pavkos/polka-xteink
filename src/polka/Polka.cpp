/**
 * @file Polka.cpp
 * @brief «Полка»: reading sessions, places, highlights and books between this reader and
 *        the card's site. See Polka.h and docs/polka.md.
 */

#include <cmath>
#include "Polka.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <Epub.h>
#include <GfxRenderer.h>
#include <KOReaderDocumentId.h>
#include <MD5Builder.h>
#include <SDCardManager.h>
#include <WiFi.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

#include "activity/reader/Epub/EpubAnnotationStorage.h"
#include "state/NetworkCredential.h"
#include "state/SystemSetting.h"
#include "system/Fonts.h"
#include "util/SdIoMutex.h"

#if defined(POLKA_HOST_TEST)
// test/polka-host builds this file on a computer: the test supplies the network and the clock.
namespace polka {
int hostHttp(const char* method, const std::string& path, const std::string* body, std::string* out,
             const std::string& token, FsFile* file, size_t* received);
uint32_t hostNow();
}  // namespace polka
#elif !defined(SIMULATOR)
#include <HalGPIO.h>
#include "state/RecentBooks.h"
#include <sys/time.h>

#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_tls_errors.h"
#include "mbedtls/ssl.h"
#include "esp_random.h"
#include "system/ClockTime.h"
extern "C" {
extern esp_err_t esp_crt_bundle_attach(void* conf);
}
extern HalGPIO gpio;
#endif

#include <atomic>
#include <string_view>

namespace polka {
namespace {

constexpr const char* kDir = "/.system/polka";
constexpr const char* kConfig = "/.system/polka/config.json";
constexpr const char* kBooks = "/.system/polka/books.json";
constexpr const char* kJournal = "/.system/polka/journal.jsonl";
constexpr const char* kOldJournal = "/.system/polka/journal.previous";
constexpr const char* kBadJournal = "/.system/polka/journal-recovery.jsonl";
constexpr const char* kCurrent = "/.system/polka/current.json";
constexpr const char* kReading = "/.system/polka/reading.json";
constexpr const char* kQuotes = "/.system/polka/quotes.json";
constexpr const char* kIncoming = "/Polka/.incoming";
constexpr const char* kDefaultServer = "https://polka.ikorkod.workers.dev";

constexpr uint32_t kClockValid = 1700000000;   // before this the clock was never set
constexpr uint32_t kSessionGapSec = 600;       // a longer pause starts a new session
constexpr uint32_t kMinSessionMs = 15000;      // shorter stretches are not reading
constexpr uint32_t kMinPlaceMs = 5000;         // …but still move the place
constexpr size_t kMaxSessionsPerSync = 800;
constexpr size_t kMaxBooksPerSync = 64;        // keep the catalogue payload small while TLS is active
constexpr size_t kMaxBooksKept = 800;
constexpr size_t kMaxBooksIndexed = kMaxBooksKept;
constexpr int kMaxIndexedPerSync = 200;        // new files looked at in one sync
constexpr int kMaxIndexDepth = 5;
constexpr size_t kMaxBody = 2 * 1024 * 1024;
constexpr uint32_t kAutoSyncEverySec = 600;
constexpr uint32_t kMaxPageMs = 5 * 60 * 1000;  // a page open longer was not being read

enum TransportStatus { NoMemory = -10, DnsFailed = -11, TlsFailed = -12, TimedOut = -13, ConnectFailed = -14 };

#if !defined(POLKA_HOST_TEST) && !defined(SIMULATOR)
class CatalogAllocator final : public ArduinoJson::Allocator {
 public:
  void* allocate(size_t size) override { return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
  void* reallocate(void* ptr, size_t size) override {
    return heap_caps_realloc(ptr, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  }
  void deallocate(void* ptr) override { heap_caps_free(ptr); }
};

ArduinoJson::Allocator* catalogAllocator() {
  static CatalogAllocator externalRam;
  return &externalRam;
}
#else
ArduinoJson::Allocator* catalogAllocator() { return ArduinoJson::detail::DefaultAllocator::instance(); }
#endif

struct Config {
  bool loaded = false;
  std::string server = kDefaultServer;
  std::string token;
  int card = 0;
  bool autoSync = true;
  bool sleepQuote = false;
  uint32_t lastSync = 0;
  uint32_t recentSnapshot = 0;
  bool recentPending = false;
  uint32_t positionsSince = 0;
  uint32_t marksSince = 0;
  bool placesWaiting = false;  ///< some book in books.json has a place to open at
  uint32_t lastAuto = 0;
  uint32_t lastFull = 0;
  std::string lastResult;
  std::string booksHash;
};
Config cfg;
Reading savedReading;
int savedReadingCard = -1;

/** The reading session that is running now. Lives in RAM; see checkpoint(). */
struct Session {
  bool active = false;
  std::string path, id, title, author;
  uint32_t start = 0, last = 0, ms = 0;
  uint32_t pages = 0;
  float first = 0, percent = 0, frac = 0;
  int spine = -1;  ///< -1: a book without chapters (TXT, XTC, PDF), its place is the percent alone
};
Session cur;

/** The last page shown of a book without chapters, to time the next one (see pageShown). */
std::string pagePath;
unsigned long pageShownAt = 0;

/** Set by cancelWork(): a sync in flight stops at the next step. */
std::atomic<bool> stopWork{false};

// Shared by the pre-sleep connection and HTTP calls. A blocking Wi-Fi scan,
// TLS handshake or SD operation may finish after the budget has expired.
constexpr uint32_t kSleepMs = 12000;
struct SleepBudget {
  const uint32_t start = millis();
  int remaining() const {
    const uint32_t elapsed = uint32_t(millis()) - start;
    return elapsed >= kSleepMs ? 0 : int(kSleepMs - elapsed);
  }
};


#if defined(POLKA_HOST_TEST)
uint32_t nowUnix() { return hostNow(); }
#else
uint32_t nowUnix() { return static_cast<uint32_t>(time(nullptr)); }
#endif

// --- Files ---------------------------------------------------------------------------

bool readAll(const char* path, std::string& out, const size_t maxBytes) {
  const SdIoMutex::Lock sd;  // the card is shared with other tasks
  out.clear();
  if (!SdMan.exists(path)) return false;
  FsFile f;
  if (!SdMan.openFileForRead("PLK", path, f)) return false;
  const size_t size = static_cast<size_t>(f.fileSize());
  if (size > maxBytes) {
    f.close();
    return false;
  }
  out.resize(size);
  size_t got = 0;
  while (got < size) {
    const int n = f.read(&out[got], std::min<size_t>(4096, size - got));
    if (n <= 0) break;
    got += static_cast<size_t>(n);
  }
  f.close();
  out.resize(got);
  return got == size;
}

bool writeAll(const char* path, const std::string& data) {
  const SdIoMutex::Lock sd;
  SdMan.mkdir(kDir);
  const std::string tmp = std::string(path) + ".tmp";
  FsFile f;
  if (!SdMan.openFileForWrite("PLK", tmp.c_str(), f)) return false;
  const bool ok = f.write(reinterpret_cast<const uint8_t*>(data.data()), data.size()) == data.size();
  f.close();
  if (!ok) {
    SdMan.remove(tmp.c_str());
    return false;
  }
  if (!SdMan.exists(path)) return SdMan.rename(tmp.c_str(), path);
  const auto old = std::string(path) + ".prev";
  if (SdMan.exists(old.c_str()) && !SdMan.remove(old.c_str())) return false;
  if (!SdMan.rename(path, old.c_str())) return false;
  if (!SdMan.rename(tmp.c_str(), path)) {
    SdMan.rename(old.c_str(), path);
    return false;
  }
  SdMan.remove(old.c_str());
  return true;
}

bool readJson(const char* path, JsonDocument& doc, const size_t maxBytes = 512 * 1024) {
  std::string raw;
  if (!readAll(path, raw, maxBytes) || raw.empty()) return false;
  return deserializeJson(doc, raw) == DeserializationError::Ok;
}

bool writeJson(const char* path, const JsonDocument& doc) {
  if (doc.overflowed()) return false;
  std::string out;
  serializeJson(doc, out);
  return writeAll(path, out);
}

// --- Config ---------------------------------------------------------------------------

void recoverSession();

void loadConfig() {
  if (cfg.loaded) return;
  cfg.loaded = true;
  // A failed power cycle between the two renames must not strand the original.
  {
    const SdIoMutex::Lock sd;
    if (!SdMan.exists(kJournal) && SdMan.exists(kOldJournal)) SdMan.rename(kOldJournal, kJournal);
    for (auto path : {kConfig, kBooks, kCurrent}) {
      const auto old = std::string(path) + ".prev";
      if (!SdMan.exists(path) && SdMan.exists(old.c_str())) SdMan.rename(old.c_str(), path);
    }
  }
  JsonDocument doc;
  if (readJson(kConfig, doc)) {
    cfg.server = doc["server"] | kDefaultServer;
    cfg.token = doc["token"] | "";
    cfg.card = doc["card"] | 0;
    cfg.autoSync = doc["auto"] | true;
    cfg.sleepQuote = doc["sleep_quote"] | false;
    cfg.lastSync = doc["last_sync"] | 0U;
    cfg.lastAuto = doc["last_auto"] | 0U;
    cfg.lastFull = doc["last_full"] | cfg.lastSync;
    cfg.recentSnapshot = doc["recent_snapshot"] | 0U;
    cfg.recentPending = doc["recent_pending"] | false;
    cfg.positionsSince = doc["positions_since"] | 0U;
    cfg.marksSince = doc["marks_since"] | 0U;
    cfg.placesWaiting = doc["places_waiting"] | false;
    cfg.lastResult = doc["last_result"] | "";
    cfg.booksHash = doc["books_hash"] | "";
    if (cfg.server.rfind("https://", 0) != 0) cfg.server = kDefaultServer;
    while (!cfg.server.empty() && cfg.server.back() == '/') cfg.server.pop_back();
  }
  recoverSession();
}

void saveConfig() {
  JsonDocument doc;
  if (cfg.server != kDefaultServer) doc["server"] = cfg.server;
  doc["token"] = cfg.token;
  doc["card"] = cfg.card;
  doc["auto"] = cfg.autoSync;
  doc["sleep_quote"] = cfg.sleepQuote;
  doc["last_sync"] = cfg.lastSync;
  doc["last_auto"] = cfg.lastAuto;
  doc["last_full"] = cfg.lastFull;
  doc["recent_snapshot"] = cfg.recentSnapshot;
  doc["recent_pending"] = cfg.recentPending;
  doc["positions_since"] = cfg.positionsSince;
  doc["marks_since"] = cfg.marksSince;
  doc["places_waiting"] = cfg.placesWaiting;
  doc["last_result"] = cfg.lastResult;
  doc["books_hash"] = cfg.booksHash;
  writeJson(kConfig, doc);
}

void forgetCardFiles() {
  const SdIoMutex::Lock sd;
  savedReadingCard = -1; savedReading = {};
  for (const char* path : {kBooks, kJournal, kOldJournal, kBadJournal, kCurrent, kReading, kQuotes}) {
    SdMan.remove((std::string(path) + ".prev").c_str());
    SdMan.remove((std::string(path) + ".tmp").c_str());
    if (SdMan.exists(path)) SdMan.remove(path);
  }
}

// --- Books and the journal --------------------------------------------------------------

bool loadBooks(JsonDocument& books) {
  const SdIoMutex::Lock lock;
  if (SdMan.exists(kBooks)) return readJson(kBooks, books) && books.is<JsonObject>();
  books.to<JsonObject>();
  return true;
}

// Local reading always clears "from". In 0.7.3 a displayed remote anchor could
// leave a different, older primary percent marked as a new local edit.
bool legacyEcho(JsonObjectConst b) {
  const uint32_t t=b["t"] | 0U, sent=b["st"] | 0U;
  return !b["from"].isNull() && b["pp"].isNull() && t && t==(b["ra"] | 0U) && t>sent &&
         sent && sent==(b["recent_at"] | 0U) && b["recent_pc"].is<float>() &&
         std::fabs((b["pc"] | 0.f)-(b["recent_pc"] | 0.f))>0.01f;
}

JsonObject bookEntry(JsonDocument& books, const std::string& id) {
  JsonVariant v = books[id];
  if (v.is<JsonObject>()) return v.as<JsonObject>();
  return books[id].to<JsonObject>();
}

/** Keeps the book list from growing without end: the longest unread entries go. */
void trimBooks(JsonDocument& books) {
  JsonObject all = books.as<JsonObject>();
  while (all.size() > kMaxBooksKept) {
    const char* oldest = nullptr;
    uint32_t oldestT = UINT32_MAX;
    for (JsonPair kv : all) {
      const uint32_t t = kv.value()["t"] | 0U;
      if (t < oldestT) {
        oldestT = t;
        oldest = kv.key().c_str();
      }
    }
    if (!oldest) break;
    all.remove(oldest);
  }
}

void sessionToJson(const Session& s, JsonDocument& doc) {
  doc["b"] = s.id;
  doc["s"] = s.start;
  doc["e"] = s.last;
  doc["sec"] = s.ms / 1000;
  doc["p"] = s.pages;
  // An Xteink page is not a page of the book: first and last place go as thousandths.
  doc["fp"] = static_cast<int>(std::max(0.0f, std::min(100.0f, s.first)) * 10.0f);
  doc["lp"] = static_cast<int>(std::max(0.0f, std::min(100.0f, s.percent)) * 10.0f);
  doc["tp"] = 1000;
}

bool appendJournal(const Session& s) {
  JsonDocument doc;
  sessionToJson(s, doc);
  std::string line;
  serializeJson(doc, line);
  line += '\n';
  const SdIoMutex::Lock sd;
  SdMan.mkdir(kDir);
  FsFile f = SdMan.open(kJournal, O_WRONLY | O_CREAT | O_APPEND);
  if (!f) return false;
  const bool ok = f.write(reinterpret_cast<const uint8_t*>(line.data()), line.size()) == line.size();
  f.close();
  return ok;
}

void noteBook(const Session& s) {
  JsonDocument books(catalogAllocator());
  if (!loadBooks(books)) return;
  JsonObject b = bookEntry(books, s.id);
  if (s.last < std::max(b["t"] | 0U, b["ra"] | 0U)) return;
  // The first rendered page may round an incoming percentage up or down.
  if ((b["from"] | std::string()) == "ybx" && s.pages == 0 && s.first == s.percent) return;
  b["ra"] = s.last;
  b.remove("from");
  b.remove("pp");
  b.remove("ps");
  b.remove("pf");
  b["p"] = s.path;
  b["ti"] = s.title;
  b["au"] = s.author;
  b["pc"] = std::max(0.0f, std::min(100.0f, s.percent)) / 100.0f;
  b["t"] = s.last;
  b["sp"] = s.spine;
  b["fr"] = s.frac;
  b["hn"] = 1;  // its highlights may have changed: look at the next sync
  trimBooks(books);
  writeJson(kBooks, books);
}

/** Writes a finished session to the journal and the book list. */
bool storeSession(const Session& s) {
  if (s.id.empty() || s.start < kClockValid) return true;
  const bool saved = s.ms < kMinSessionMs || appendJournal(s);
  if (s.ms >= kMinPlaceMs || s.pages) noteBook(s);
  return saved;
}

void endSession() {
  if (!cur.active) return;
  const bool saved = storeSession(cur);
  if (!saved) checkpoint();
  cur = Session{};
  if (!saved) return;
  const SdIoMutex::Lock sd;
  if (SdMan.exists(kCurrent)) SdMan.remove(kCurrent);
}

/** A session that was running when the power went: it was checkpointed, finish it. */
void recoverSession() {
  const SdIoMutex::Lock sd;
  JsonDocument doc;
  if (!readJson(kCurrent, doc, 8192)) {
    if (SdMan.exists(kCurrent)) SdMan.remove(kCurrent);
    return;
  }
  Session s;
  s.id = doc["b"] | "";
  s.path = doc["path"] | "";
  s.title = doc["title"] | "";
  s.author = doc["author"] | "";
  s.start = doc["s"] | 0U;
  s.last = doc["e"] | 0U;
  s.ms = (doc["sec"] | 0U) * 1000U;
  s.pages = doc["p"] | 0U;
  s.first = doc["first"] | 0.0f;
  s.percent = doc["percent"] | 0.0f;
  s.spine = doc["spine"] | -1;
  s.frac = doc["frac"] | 0.0f;
  if (s.id.size() == 32 && !s.path.empty() && s.last >= s.start && !storeSession(s)) return;
  SdMan.remove(kCurrent);
}

int countPending() {
  const SdIoMutex::Lock lock;
  FsFile f;
  if (!SdMan.openFileForRead("PLK", kJournal, f)) return 0;
  int count = 0;
  char buf[512];
  for (;;) {
    const int n = f.read(buf, sizeof(buf));
    if (n <= 0) break;
    count += static_cast<int>(std::count(buf, buf + n, '\n'));
  }
  f.close();
  return count;
}

// Copy the current tail, including any appends while the request was in flight.
// Server upserts are idempotent. On any I/O error prefer a retry to losing data.
bool acknowledgeJournal(const size_t prefix, const std::string& rejected) {
  if (!prefix) return true;
  const SdIoMutex::Lock lock;
  if (!rejected.empty()) {
    FsFile bad = SdMan.open(kBadJournal, O_WRONLY | O_CREAT | O_APPEND);
    if (!bad) return false;
    const bool ok = bad.write(reinterpret_cast<const uint8_t*>(rejected.data()), rejected.size()) == rejected.size();
    bad.close();
    if (!ok) return false;
  }
  FsFile source;
  if (!SdMan.openFileForRead("PLK", kJournal, source)) return false;
  const size_t size = source.fileSize();
  if (SdMan.exists(kOldJournal) && !SdMan.remove(kOldJournal)) { source.close(); return false; }
  if (prefix >= size) { source.close(); return prefix == size && SdMan.remove(kJournal); }
  const auto tmp = std::string(kJournal) + ".tmp";
  FsFile tail;
  if (!SdMan.openFileForWrite("PLK", tmp.c_str(), tail)) { source.close(); return false; }
  uint8_t buf[1024];
  size_t offset = 0;
  while (offset < size) {
    const int n = source.read(buf, std::min(sizeof(buf), size - offset));
    if (n <= 0) break;
    const size_t skip = offset < prefix ? std::min<size_t>(n, prefix - offset) : 0;
    if (skip < size_t(n) && tail.write(buf + skip, n - skip) != size_t(n) - skip) break;
    offset += n;
  }
  source.close();
  tail.close();
  if (offset != size || !SdMan.openFileForRead("PLK", tmp.c_str(), tail)) return false;
  const bool verified = tail.fileSize() == size - prefix;
  tail.close();
  if (!verified || !SdMan.rename(kJournal, kOldJournal)) return false;
  if (!SdMan.rename(tmp.c_str(), kJournal)) {
    SdMan.rename(kOldJournal, kJournal);
    return false;
  }
  SdMan.remove(kOldJournal);
  return true;
}

// --- HTTP -----------------------------------------------------------------------------

#if defined(POLKA_HOST_TEST)
int httpRequest(const char* method, const std::string& path, const std::string* body, std::string* out,
                const bool auth, FsFile* file = nullptr, size_t* received = nullptr, int = 0, const SleepBudget* = nullptr) {
  return hostHttp(method, path, body, out, auth ? cfg.token : std::string(), file, received);
}
uint32_t randomNumber() { return hostNow() * 2654435761u; }
void setClockFromSite(uint32_t) {}
#elif !defined(SIMULATOR)
struct HttpCtx {
  const SleepBudget* budget = nullptr;
  std::string* body = nullptr;
  FsFile* file = nullptr;
  size_t received = 0;
  bool failed = false;
};

esp_err_t onHttp(esp_http_client_event_t* event) {
  if (event->event_id != HTTP_EVENT_ON_DATA || !event->data || event->data_len <= 0) return ESP_OK;
  auto* ctx = static_cast<HttpCtx*>(event->user_data);
  if (!ctx) return ESP_OK;
  if (ctx->budget && !ctx->budget->remaining()) {
    ctx->failed = true;
    return ESP_FAIL;
  }
  // Only the body of the final answer is wanted (not that of a redirect or an error page
  // when a file is being saved).
  const int status = esp_http_client_get_status_code(event->client);
  const auto len = static_cast<size_t>(event->data_len);
  if (ctx->file) {
    if (stopWork.load()) {
      ctx->failed = true;
      return ESP_FAIL;
    }
    if (status != 200) return ESP_OK;
    const SdIoMutex::Lock sd;
    if (ctx->file->write(static_cast<const uint8_t*>(event->data), len) != len) {
      ctx->failed = true;
      return ESP_FAIL;
    }
  } else if (ctx->body) {
    if (ctx->body->size() + len > kMaxBody) {
      ctx->failed = true;
      return ESP_FAIL;
    }
    ctx->body->append(static_cast<const char*>(event->data), len);
  }
  ctx->received += len;
  return ESP_OK;
}

/** One request to the card's site. Returns the HTTP status, or -1 when there was no answer. */
int httpRequest(const char* method, const std::string& path, const std::string* body, std::string* out,
                const bool auth, FsFile* file = nullptr, size_t* received = nullptr, const int timeoutMs = 20000, const SleepBudget* budget = nullptr) {
  const std::string url = cfg.server + path;
  HttpCtx ctx;
  ctx.body = out;
  ctx.file = file;
  if (out) out->clear();

  esp_http_client_config_t conf = {};
  conf.url = url.c_str();
  conf.event_handler = onHttp;
  conf.user_data = &ctx;
  ctx.budget = budget;
  conf.timeout_ms = budget ? std::min(timeoutMs, budget->remaining()) : timeoutMs;
  if (conf.timeout_ms < 100) return -1;
  conf.crt_bundle_attach = esp_crt_bundle_attach;
  conf.keep_alive_enable = false;
  conf.buffer_size = 4096;
  conf.buffer_size_tx = 2048;
  esp_http_client_handle_t client = esp_http_client_init(&conf);
  if (!client) return NoMemory;

  const std::string bearer = "Bearer " + cfg.token;
  if (auth) esp_http_client_set_header(client, "Authorization", bearer.c_str());
  esp_http_client_set_header(client, "Accept", "application/json");
  if (std::strcmp(method, "POST") == 0) {
    esp_http_client_set_method(client, HTTP_METHOD_POST);
  } else {
    esp_http_client_set_method(client, HTTP_METHOD_GET);
  }
  if (body) {
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body->c_str(), static_cast<int>(body->size()));
  }
  const esp_err_t err = esp_http_client_perform(client);
  const int status = esp_http_client_get_status_code(client);
  int code = 0, flags = 0;
  const int socketError = err == ESP_OK ? 0 : esp_http_client_get_errno(client);
  const esp_err_t tls = err == ESP_OK ? ESP_OK : esp_http_client_get_and_clear_last_tls_error(client, &code, &flags);
  esp_http_client_cleanup(client);
  if (received) *received = ctx.received;
  if (err != ESP_OK || ctx.failed) {
    INX_SERIAL.printf("[%lu] [Polka] %s %s failed: %s status=%d tls=%x code=%d flags=%x errno=%d heap=%u\n",
                      millis(), method, path.c_str(), esp_err_to_name(err), status, unsigned(tls), code, flags,
                      socketError, unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    if (err == ESP_ERR_NO_MEM || code == MBEDTLS_ERR_SSL_ALLOC_FAILED || socketError == ENOMEM) return NoMemory;
    if (tls == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) return DnsFailed;
    if (err == ESP_ERR_TIMEOUT || socketError == ETIMEDOUT || tls == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT) return TimedOut;
    if (flags != 0 || code != 0) return TlsFailed;
    return ConnectFailed;
  }
  return status;
}

uint32_t randomNumber() { return esp_random(); }

/**
 * A reader whose clock was never set records no reading. The site's answer carries the time:
 * good to a second or two, which is all a reading session needs.
 */
void setClockFromSite(const uint32_t serverTime) {
  if (serverTime < kClockValid || static_cast<uint32_t>(time(nullptr)) >= kClockValid) return;
  const timeval tv = {static_cast<time_t>(serverTime), 0};
  settimeofday(&tv, nullptr);
  HalGPIO::DateTime dt{};
  if (clock_time::toRtcDateTime(static_cast<time_t>(serverTime), SETTINGS.getTimeZoneOffsetMinutes(), dt)) {
    gpio.writeDateTime(dt);
  }
  INX_SERIAL.printf("[%lu] [Polka] clock set from the site: %u\n", millis(), static_cast<unsigned>(serverTime));
}
#else
int httpRequest(const char*, const std::string&, const std::string*, std::string*, bool, FsFile* = nullptr,
                size_t* = nullptr, int = 0, const SleepBudget* = nullptr) {
  return -1;
}
uint32_t randomNumber() { return static_cast<uint32_t>(millis()) * 2654435761u; }
void setClockFromSite(uint32_t) {}
#endif

/**
 * This reader's id for the card. On purpose it is not the id the earlier, CrossInk-based Polka
 * firmware used ("esp32-…"): the card then sees a new reader, and the places the old firmware
 * left on the card come to this one like any other device's.
 */
std::string hardwareId() {
  char buf[32];
  const uint64_t mac = ESP.getEfuseMac();
  snprintf(buf, sizeof(buf), "inx-%012llx", static_cast<unsigned long long>(mac & 0xFFFFFFFFFFFFULL));
  return buf;
}

std::string firmwareName() { return std::string("Polka ") + kVersion; }

void describeDevice(JsonObject device) {
  device["model"] = "Xteink X4 Pro";
  device["polka"] = kVersion;
  device["koreader"] = firmwareName();
  device["root"] = "/";
}

/** What an error answer of the site means for the reader, in one line. */
std::string errorLine(const int status, const std::string& body) {
  if (status == NoMemory) return "Не хватило памяти для обмена.";
  if (status == DnsFailed) return "Сеть не смогла найти адрес Полки.";
  if (status == TlsFailed) return "Не удалось установить защищённое соединение.";
  if (status == TimedOut) return "Истекло время ожидания ответа от Полки.";
  if (status < 0) return "Не удалось соединиться с Полкой. Попробуйте ещё раз.";
  JsonDocument doc;
  const bool parsed = deserializeJson(doc, body) == DeserializationError::Ok;
  if (status == 429 || status == 503) {
    const uint32_t wait = parsed ? (doc["wait"] | 0U) : 0U;
    if (wait >= 3600) return "Сайт просит подождать до завтра.";
    return "Сайт занят. Попробуйте через несколько минут.";
  }
  char buf[64];
  snprintf(buf, sizeof(buf), "Сайт ответил ошибкой %d.", status);
  return buf;
}

std::string md5Hex(const std::string& data) {
  MD5Builder md5;
  md5.begin();
  md5.add(reinterpret_cast<const uint8_t*>(data.data()), data.size());
  md5.calculate();
  return md5.toString().c_str();
}

/** A folder or file name the SD card accepts. */
std::string cleanName(const std::string& raw, const char* fallback) {
  std::string out;
  for (const char ch : raw) {
    const auto c = static_cast<unsigned char>(ch);
    if (c < 0x20 || c == 0x7F) continue;
    if (std::strchr("\\/:*?\"<>|", ch)) continue;
    out += ch;
  }
  while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
  while (!out.empty() && out.front() == ' ') out.erase(out.begin());
  if (out.size() > 120) {
    // keep the extension, cut the middle at a UTF-8 boundary
    const size_t dot = out.rfind('.');
    const std::string ext = (dot != std::string::npos && out.size() - dot <= 8) ? out.substr(dot) : "";
    size_t cut = 110;
    while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
    out = out.substr(0, cut) + ext;
  }
  return out.empty() ? fallback : out;
}

/** «Философия/Античность» → /Polka/Философия/Античность (each part cleaned). */
std::string shelfDir(const std::string& shelf) {
  std::string dir = "/Polka";
  size_t start = 0;
  int depth = 0;
  while (start <= shelf.size() && depth < 2) {
    const size_t slash = shelf.find('/', start);
    const std::string part =
        cleanName(shelf.substr(start, slash == std::string::npos ? std::string::npos : slash - start), "");
    if (!part.empty()) {
      dir += "/" + part;
      ++depth;
    }
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  return dir;
}

std::string localStamp(const uint32_t unixTime) {
  const time_t local = static_cast<time_t>(unixTime) + static_cast<time_t>(SETTINGS.getTimeZoneOffsetMinutes()) * 60;
  struct tm parts {};
  gmtime_r(&local, &parts);
  char buf[32];
  strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &parts);
  return buf;
}

// --- Highlights ---------------------------------------------------------------------

/** Every highlight of a book, from its annotation files, as the site wants them. */
void collectHighlights(const std::string& bookPath, const std::string& bookId, JsonArray items) {
  const SdIoMutex::Lock sd;
  const Epub epub(bookPath, "/.metadata");
  const std::string cachePath = epub.getCachePath();
  const std::string annDir = cachePath + "/ann";
  if (!SdMan.exists(annDir.c_str())) return;
  FsFile dir = SdMan.open(annDir.c_str());
  if (!dir) return;
  std::vector<std::pair<int, int>> pages;
  FsFile entry;
  while (entry.openNext(&dir, O_RDONLY)) {
    char name[48] = {};
    entry.getName(name, sizeof(name));
    entry.close();
    int spine = 0;
    int page = 0;
    if (std::sscanf(name, "s_%d_p_%d.bin", &spine, &page) == 2) pages.emplace_back(spine, page);
    if (pages.size() >= 400) break;
  }
  dir.close();
  std::sort(pages.begin(), pages.end());
  const std::string hw = hardwareId();
  for (const auto& [spine, page] : pages) {
    std::vector<EpubAnnotationRecord> records;
    if (!EpubAnnotationStorage::load(cachePath, spine, page, records)) continue;
    for (const auto& r : records) {
      if (r.text.empty() || items.size() >= 500) continue;
      JsonObject item = items.add<JsonObject>();
      // stable for this device, book and passage
      item["id"] = md5Hex(hw + "|" + bookId + "|" + std::to_string(spine) + "|" + std::to_string(page) + "|" +
                          std::to_string(r.pageWordLo) + "|" + r.text.substr(0, 64));
      item["text"] = r.text;
      if (!r.note.empty()) item["note"] = r.note;
      if (r.timestamp >= kClockValid) item["at"] = localStamp(r.timestamp);
    }
  }
}

// --- Sync steps -----------------------------------------------------------------------

struct Outgoing {
  std::vector<std::string> placeIds;                         ///< books whose place was sent
  std::vector<std::pair<std::string, std::string>> quoteHashes;  ///< book id → hash of its highlights sent
  std::vector<std::string> quotesChecked;                    ///< books whose highlights were looked at
  std::vector<std::string> markIds;                          ///< books whose rating or line was sent
  size_t journalBytes = 0;
  size_t sessionLines = 0;                                   ///< journal lines sent
  std::string booksHash;
  bool booksSent = false;
  std::vector<const char*> listIds;                          ///< every book of the list, in order
};

/** One book of the list the site keeps for this reader. */
void addListItem(JsonArray list, const std::string& id, JsonObjectConst b) {
  const char* path = b["p"] | "";
  JsonObject item = list.add<JsonObject>();
  item["id"] = id;
  item["md5"] = id;
  item["path"] = path[0] == '/' ? path + 1 : path;
  const std::string full = path;
  const size_t slash = full.find_last_of('/');
  if (slash != std::string::npos && slash > 0) item["shelf"] = full.substr(1, slash - 1);
  // a book found on the card but never opened has no title here: the site keeps its own
  const char* title = b["ti"] | "";
  const char* authors = b["au"] | "";
  if (*title) item["title"] = title;
  if (*authors) item["authors"] = authors;
  const size_t dot = full.find_last_of('.');
  std::string fmt = dot == std::string::npos ? "epub" : full.substr(dot + 1);
  std::transform(fmt.begin(), fmt.end(), fmt.begin(), [](unsigned char c) { return std::tolower(c); });
  item["fmt"] = fmt;
}

bool bookFile(const std::string& name) {
  const size_t dot = name.find_last_of('.');
  if (dot == std::string::npos) return false;
  std::string ext = name.substr(dot + 1);
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
  return ext == "epub" || ext == "txt" || ext == "xtc" || ext == "xtch" || ext == "pdf";
}

void indexFolder(const std::string& dir, const int depth, JsonDocument& books, std::vector<std::string_view>& known,
                 int& added) {
  if (depth > kMaxIndexDepth || added >= kMaxIndexedPerSync || stopWork.load()) return;
  std::vector<std::pair<std::string, bool>> entries;  // name, is a folder
  {
    const SdIoMutex::Lock sd;
    FsFile folder = SdMan.open(dir.c_str());
    if (!folder || !folder.isDirectory()) {
      if (folder) folder.close();
      return;
    }
    char name[256] = {};
    FsFile entry;
    while (entry.openNext(&folder, O_RDONLY)) {
      entry.getName(name, sizeof(name));
      const bool isFolder = entry.isDirectory();
      entry.close();
      // hidden and system folders: caches, fonts, the recycle bin
      if (name[0] == '.' || name[0] == '$' || std::strcmp(name, "System Volume Information") == 0) continue;
      if (depth == 0 && isFolder &&
          (std::strcmp(name, "fonts") == 0 || std::strcmp(name, "dictionaries") == 0 ||
           std::strcmp(name, "firmware") == 0 || std::strcmp(name, "sleep") == 0)) {
        continue;
      }
      if (isFolder || bookFile(name)) entries.emplace_back(name, isFolder);
    }
    folder.close();
  }
  for (const auto& [name, isFolder] : entries) {
    if (added >= kMaxIndexedPerSync || stopWork.load()) return;
    const std::string full = dir == "/" ? "/" + name : dir + "/" + name;
    if (isFolder) {
      indexFolder(full, depth + 1, books, known, added);
      continue;
    }
    if (std::binary_search(known.begin(), known.end(), full) || books.as<JsonObject>().size() >= kMaxBooksIndexed) continue;
    std::string id;
    {
      const SdIoMutex::Lock sd;
      id = KOReaderDocumentId::calculate(full);
    }
    if (id.size() != 32) continue;
    JsonObject b = books[id].as<JsonObject>();
    if (!b.isNull()) {
      // the same file under another name: keep the entry, point it at a copy that exists
      const char* old = b["p"] | "";
      const SdIoMutex::Lock sd;
      if (*old && SdMan.exists(old)) continue;
    } else {
      b = books[id].to<JsonObject>();
    }
    const char* oldPath = b["p"] | "";
    if (*oldPath) {
      auto old = std::lower_bound(known.begin(), known.end(), std::string_view(oldPath));
      if (old != known.end() && *old == oldPath) known.erase(old);
    }
    b["p"] = full;
    ++added;
  }
}

/**
 * Books that were on the card before Polka, or were copied to it by cable: the site learns of
 * them, so the places the card's other devices have in them come here too.
 */
int indexBooks(JsonDocument& books) {
  std::vector<std::string_view> known;
  known.reserve(books.as<JsonObject>().size());
  for (JsonPair kv : books.as<JsonObject>()) {
    const char* path = kv.value()["p"] | "";
    if (*path) known.emplace_back(path);
  }
  std::sort(known.begin(), known.end());
  int added = 0;
  indexFolder("/", 0, books, known, added);
  return added;
}

bool buildBody(JsonDocument& books, JsonDocument& body, Outgoing& out, std::string& rejectedLines, bool light) {
  const SdIoMutex::Lock sd;
  describeDevice(body["device"].to<JsonObject>());

  // Stream a bounded prefix. A short read or an oversized damaged line leaves
  // the original untouched. A damaged ordinary line is retained separately.
  JsonArray sessions = body["sessions"].to<JsonArray>();
  if (SdMan.exists(kOldJournal) && !SdMan.exists(kJournal)) return false;
  if (SdMan.exists(kJournal)) {
    FsFile f;
    if (!SdMan.openFileForRead("PLK", kJournal, f)) return false;
    const size_t size = f.fileSize();
    std::string line;
    char buf[512];
    bool ok = true;
    while (out.journalBytes < size && out.sessionLines < kMaxSessionsPerSync && ok) {
      const int n = f.read(buf, std::min(sizeof(buf), size - out.journalBytes));
      if (n <= 0) { ok = false; break; }
      for (int i = 0; i < n && out.sessionLines < kMaxSessionsPerSync; ++i) {
        line += buf[i];
        ++out.journalBytes;
        if (line.size() > 4096) { ok = false; break; }
        if (buf[i] != '\n' && out.journalBytes != size) continue;
        JsonDocument row;
        const auto err = deserializeJson(row, line);
        if (err == DeserializationError::NoMemory) { ok = false; break; }
        const char* id = row["b"] | "";
        if (!err && std::strlen(id) == 32 && std::strspn(id,"0123456789abcdefABCDEF") == 32 &&
            (row["s"] | 0U) > 0 && row["sec"].is<uint32_t>()) {
          if (!sessions.add(row.as<JsonObject>())) { ok = false; break; }
        } else {
          if (rejectedLines.size() + line.size() > 32768) { ok = false; break; }
          rejectedLines += line;
        }
        line.clear();
        ++out.sessionLines;
      }
    }
    f.close();
    if (!ok) return false;
  }
  if (sessions.size() == 0) body.remove("sessions");

  // the books this reader knows, their progress and places
  JsonObject all = books.as<JsonObject>();
  MD5Builder digest;
  digest.begin();
  for (JsonPair kv : all) digest.add(reinterpret_cast<const uint8_t*>(kv.key().c_str()), kv.key().size());
  digest.calculate();
  out.booksHash = digest.toString().c_str();
  const bool sendList = out.booksHash != cfg.booksHash && all.size() > 0;
  JsonArray list;
  if (sendList) {
    for (JsonPair kv : all) {
      const char* id = kv.key().c_str();
      if (std::strlen(id) == 32 && *(kv.value()["p"] | "")) out.listIds.push_back(id);
    }
    if (!light || out.listIds.size() <= kMaxBooksPerSync) {
      JsonObject section = body["books"].to<JsonObject>();
      section["hash"] = out.booksHash;
      // a long list goes in parts: the first here, the rest right after (see sendListParts)
      const size_t parts = (out.listIds.size() + kMaxBooksPerSync - 1) / kMaxBooksPerSync;
      if (parts > 1) {
        section["part"] = 1;
        section["parts"] = parts;
      }
      list = section["list"].to<JsonArray>();
      out.booksSent = true;
    }
  }
  JsonArray progress = body["progress"].to<JsonArray>();
  JsonArray positions = body["positions"].to<JsonArray>();
  JsonArray highlights = body["highlights"].to<JsonArray>();
  JsonArray marks = body["marks"].to<JsonArray>();
  for (JsonPair kv : all) {
    const std::string id = kv.key().c_str();
    JsonObject b = kv.value().as<JsonObject>();
    const char* path = b["p"] | "";
    if (id.size() != 32 || !*path) continue;
    if (out.booksSent && list.size() < kMaxBooksPerSync) addListItem(list, id, b);
    const uint32_t t = b["t"] | 0U;
    if (t > (b["st"] | 0U) && !legacyEcho(b)) {
      if ((b["yb"] | false) && body["ybx_sleep"].isNull()) body["ybx_sleep"] = id;
      const float percent = b["pc"] | 0.0f;
      JsonObject pr = progress.add<JsonObject>();
      pr["id"] = id;
      pr["status"] = percent >= 0.995f ? "complete" : "reading";
      pr["percent"] = percent;
      pr["last_open"] = t;
      if (percent >= 0.995f) pr["finished"] = localStamp(t).substr(0, 10);
      JsonObject place = positions.add<JsonObject>();
      place["id"] = id;
      place["t"] = t;
      place["percent"] = percent;
      const int spine = b["sp"] | 0;
      if (spine >= 0) {
        place["spine"] = spine;
        place["frac"] = b["fr"] | 0.0f;
      }
      out.placeIds.push_back(id);
    }
    if ((b["mn"] | 0) != 0 && marks.size() < 200) {
      JsonObject mark = marks.add<JsonObject>();
      mark["id"] = id;
      if ((b["rt"] | 0U) > 0) {
        mark["rating_t"] = b["rt"] | 0U;
        const int rating = b["r"] | 0;
        if (rating >= 1 && rating <= 5) {
          mark["rating"] = rating;
        } else {
          mark["rating"] = nullptr;
        }
      }
      if ((b["lt"] | 0U) > 0) {
        mark["line_t"] = b["lt"] | 0U;
        const char* text = b["ln"] | "";
        if (*text) {
          mark["line"] = text;
        } else {
          mark["line"] = nullptr;
        }
      }
      out.markIds.push_back(id);
    }
    if (light) continue;  // keep quote flags for a full exchange
    if ((b["hn"] | 0) != 0 && (b["sp"] | 0) < 0) {
      out.quotesChecked.push_back(id);  // no chapters: Inx Pro keeps no highlights for it
    } else if ((b["hn"] | 0) != 0 && highlights.size() < 20 && SdMan.exists(path)) {
      JsonDocument group;
      group["b"] = id;
      JsonArray items = group["items"].to<JsonArray>();
      collectHighlights(path, id, items);
      std::string serialized;
      serializeJson(items, serialized);
      const std::string hash = md5Hex(serialized);
      out.quotesChecked.push_back(id);
      if (hash != (b["hs"] | "") && !(items.size() == 0 && (b["hs"] | "")[0] == '\0')) {
        highlights.add(group.as<JsonObject>());
        out.quoteHashes.emplace_back(id, hash);
      }
    }
  }
  if (progress.size() == 0) body.remove("progress");
  if (positions.size() == 0) body.remove("positions");
  if (highlights.size() == 0) body.remove("highlights");
  if (marks.size() == 0) body.remove("marks");
  body["ybx"] = true;  // optional, device-bound YBX places, separate from the card cursor
  body["positions_since"] = cfg.positionsSince;
  body["marks_since"] = cfg.marksSince;
  return true;
}

/** The parts of a long book list after the first. False when one did not go through. */
int sendListParts(JsonDocument& books, const Outgoing& out, JsonDocument& lastReply) {
  const size_t parts = (out.listIds.size() + kMaxBooksPerSync - 1) / kMaxBooksPerSync;
  for (size_t part = 2; part <= parts; ++part) {
    if (stopWork.load()) return 0;
    JsonDocument body(catalogAllocator());
    describeDevice(body["device"].to<JsonObject>());
    JsonObject section = body["books"].to<JsonObject>();
    section["hash"] = out.booksHash;
    section["part"] = part;
    section["parts"] = parts;
    JsonArray list = section["list"].to<JsonArray>();
    const size_t from = (part - 1) * kMaxBooksPerSync;
    const size_t to = std::min(out.listIds.size(), from + kMaxBooksPerSync);
    for (size_t i = from; i < to; ++i) {
      const JsonObjectConst b = books[out.listIds[i]].as<JsonObjectConst>();
      if (!b.isNull()) addListItem(list, out.listIds[i], b);
    }
    if (part == parts) {  // the last part names every book: the site drops the rest from this reader
      body["positions_since"] = 0;
      JsonArray ids = section["ids"].to<JsonArray>();
      for (const auto& id : out.listIds) ids.add(id);
    }
    std::string payload;
    if (body.overflowed()) return NoMemory;
    serializeJson(body, payload);
    std::string answer;
    const int status = httpRequest("POST", "/api/device/sync", &payload, &answer, true, nullptr, nullptr, 30000);
    if (status != 200) return status;
    lastReply.clear();
    if (deserializeJson(lastReply, answer) != DeserializationError::Ok || !(lastReply["ok"] | false)) return 502;
    if (part == parts && out.booksHash != (lastReply["books_hash"] | "")) return 409;
  }
  return 200;
}

/** The server took everything: nothing of it is sent again. */
void markSent(JsonDocument& books, const Outgoing& out) {
  const SdIoMutex::Lock sd;
  for (const auto& id : out.placeIds) {
    JsonObject b = books[id].as<JsonObject>();
    if (!b.isNull()) b["st"] = b["t"] | 0U;
  }
  for (const auto& id : out.quotesChecked) {
    JsonObject b = books[id].as<JsonObject>();
    if (!b.isNull()) b.remove("hn");
  }
  for (const auto& [id, hash] : out.quoteHashes) {
    JsonObject b = books[id].as<JsonObject>();
    if (!b.isNull()) b["hs"] = hash;
  }
  for (const auto& id : out.markIds) {
    JsonObject b = books[id].as<JsonObject>();
    if (!b.isNull()) b.remove("mn");
  }
}

/**
 * Places from the card's other devices. A book that was read further elsewhere opens there
 * next time: the place waits in books.json and the reader takes it when the book is opened
 * (see pendingPlace). The same file gives a chapter and a share of it; another edition
 * of the book, or a book without chapters, gives a share of the whole book only.
 */
int applyPlaces(JsonDocument& books, JsonArrayConst positions, bool ybx = false) {
  const SdIoMutex::Lock sd;
  int moved = 0;
  for (JsonObjectConst p : positions) {
    const char* id = p["id"] | "";
    JsonObject b = books[id].as<JsonObject>();
    if (b.isNull()) continue;
    const bool chapter = !p["spine"].isNull();
    if (!chapter && p["percent"].isNull()) continue;
    const uint32_t t = p["t"] | 0U;
    const uint32_t local = b["t"] | 0U;
    if (t < kClockValid || t <= local) continue;
    if (ybx) {
      // Never replace a newer local edit or a place just received from the card.
      if (chapter || !p["percent"].is<float>() || (p["kind"] | std::string()) != "ybx" ||
          p["percent"].as<float>() < 0 || p["percent"].as<float>() > 1 ||
          (local > (p["base"] | 0U) && (b["from"] | std::string()) != "ybx")) continue;
    } else if (t - local <= 30) continue;
    const char* path = b["p"] | "";
    if (!*path || !SdMan.exists(path)) continue;
    const int spine = chapter ? (p["spine"] | 0) : -1;
    const float frac = std::max(0.0f, std::min(0.999f, p["frac"] | 0.0f));
    const float percent = std::max(0.0f, std::min(1.0f, p["percent"] | 0.0f));
    if (spine > 0xFFFE) continue;

    b["t"] = t;
    b["st"] = t;  // it came from the card: nothing to send back
    b["pc"] = percent;
    b["sp"] = spine;
    b["fr"] = frac;
    b["from"] = p["kind"] | "";
    b["pp"] = percent;  // the place to open at: pp, ps, pf
    b["ps"] = spine;
    b["pf"] = frac;
    cfg.placesWaiting = true;
    ++moved;
  }
  return moved;
}

/** Ratings and lines set on the card's other devices, for the books this reader has. */
void applyMarks(JsonDocument& books, JsonArrayConst marks) {
  uint32_t newest = cfg.marksSince;
  size_t count = 0;
  for (JsonObjectConst m : marks) {
    ++count;
    const uint32_t rt = m["rating_t"] | 0U;
    const uint32_t lt = m["line_t"] | 0U;
    newest = std::max(newest, std::max(rt, lt));
    const char* id = m["id"] | "";
    JsonObject b = books[id].as<JsonObject>();
    if (b.isNull()) continue;
    if (rt > (b["rt"] | 0U)) {
      b["rt"] = rt;
      b["r"] = m["rating"] | 0;
    }
    if (lt > (b["lt"] | 0U)) {
      b["lt"] = lt;
      b["ln"] = m["line"] | "";
    }
  }
  // The site gives the oldest 200 changes after the cursor. While everything fits in one
  // answer the cursor stays: a mark set long ago on a device that synced late still comes.
  if (count >= 200) cfg.marksSince = newest;
}

/**
 * Downloads one file of the card, part by part, into /Polka/<shelf>/<name>.
 * @param route "/api/device/file/" (sent to this reader) or "/api/device/library/file/".
 */
bool downloadBook(const char* route, const std::string& id, const int parts, const size_t size,
                  const std::string& shelf, const std::string& name, std::string& path, std::string& md5,
                  std::string& dirOut) {
  const std::string dir = shelfDir(shelf);
  dirOut = dir;
  FsFile file;
  {
    const SdIoMutex::Lock sd;
    SdMan.mkdir(dir.c_str());
    if (SdMan.exists(kIncoming)) SdMan.remove(kIncoming);
    if (!SdMan.openFileForWrite("PLK", kIncoming, file)) return false;
  }
  size_t total = 0;
  bool ok = true;
  for (int n = 0; n < parts && ok; ++n) {
    if (stopWork.load()) {
      ok = false;
      break;
    }
    size_t got = 0;
    const int status = httpRequest("GET", route + id + "/" + std::to_string(n), nullptr, nullptr, true, &file, &got, 60000);
    ok = status == 200 && got > 0;
    total += got;
  }
  path = dir + "/" + name;
  const SdIoMutex::Lock sd;
  file.close();
  if (!ok || (size > 0 && total != size)) {
    SdMan.remove(kIncoming);
    return false;
  }
  if (SdMan.exists(path.c_str())) SdMan.remove(path.c_str());
  if (!SdMan.rename(kIncoming, path.c_str())) {
    SdMan.remove(kIncoming);
    return false;
  }
  md5 = KOReaderDocumentId::calculate(path);
  return true;
}

/** Downloads the books the site has for this reader into /Polka. */
int fetchInbox(JsonDocument& books, JsonArrayConst inbox, const Progress& progress) {
  int saved = 0;
  for (JsonObjectConst item : inbox) {
    if (stopWork.load()) break;
    const std::string id = item["id"] | "";
    const std::string name = cleanName(item["name"] | "", "book.epub");
    const size_t size = item["size"] | 0U;
    const int parts = item["parts"] | 1;
    const std::string shelf = item["shelf"] | "";
    if (id.empty() || parts < 1 || parts > 64) continue;

    if (progress) progress(("Скачиваю: " + name).c_str());
    std::string path, md5, dir;
    // a failed download stays on the site: the next sync tries again
    if (!downloadBook("/api/device/file/", id, parts, size, shelf, name, path, md5, dir)) continue;

    JsonDocument ack;
    ack["id"] = id;
    ack["ok"] = true;
    ack["path"] = path.substr(1);
    ack["md5"] = md5;
    ack["shelf"] = dir.size() > 7 ? dir.substr(7) : "";
    std::string payload;
    serializeJson(ack, payload);
    std::string answer;
    httpRequest("POST", "/api/device/ack", &payload, &answer, true);

    if (md5.size() == 32) {
      JsonObject b = bookEntry(books, md5);
      b["p"] = path;
      b["ti"] = item["title"] | "";
      b["au"] = item["authors"] | "";
    }
    ++saved;
  }
  return saved;
}

// Some older readers send last_open without a position. Read the catalog after
// activity on this card changes. The server supplies this reader's physical file ID.
bool refreshRecentCatalog(JsonDocument& books, uint32_t snapshot) {
  if (snapshot == 0 || (!cfg.recentPending && snapshot == cfg.recentSnapshot)) return true;
  std::string after;
  do {
    if (stopWork.load()) return false;
    std::string body;
    std::string path = "/api/device/library";
    if (!after.empty()) path += "?after=" + after;  // server cursors are b:hex or u:hex
    if (httpRequest("GET", path, nullptr, &body, true) != 200) return false;
    JsonDocument page(catalogAllocator());
    if (deserializeJson(page, body) != DeserializationError::Ok || !(page["ok"] | false)) return false;
    for (JsonObjectConst row : page["inbox"].as<JsonArrayConst>()) {
      const uint32_t stamp = row["last_open"] | 0U;
      if (stamp < kClockValid) continue;
      const char* id = row["device_file_id"].as<const char*>();
      if (!id || !*id) id = row["book_id"] | "";
      JsonObject b = books[id].as<JsonObject>();
      if (b.isNull() || stamp < (b["recent_at"] | 0U)) continue;
      b["recent_at"] = stamp;
      if (!row["title"].isNull()) b["ti"] = row["title"];
      if (!row["authors"].isNull()) b["au"] = row["authors"];
      if (!row["percent"].isNull()) b["recent_pc"] = row["percent"];
    }
    const std::string next = page["next"] | "";
    if (!next.empty() && (next <= after || next.size() > 100 ||
        next.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789:_-") != std::string::npos))
      return false;
    after = next;
  } while (!after.empty());
  if (!writeJson(kBooks, books)) return false;
  cfg.recentSnapshot = snapshot;
  cfg.recentPending = false;
  return true;
}

#if !defined(POLKA_HOST_TEST) && !defined(SIMULATOR)
void updateHomeRecent(JsonDocument& books) {
  const SdIoMutex::Lock lock;
  struct Candidate { uint32_t t; JsonObjectConst book; };
  std::vector<Candidate> top;
  for (JsonPairConst item : books.as<JsonObjectConst>()) {
    JsonObjectConst book = item.value().as<JsonObjectConst>();
    const uint32_t when = std::max(book["t"] | 0U, book["recent_at"] | 0U);
    if (when < kClockValid || (top.size() == 10 && when < top.back().t)) continue;
    const char* path = book["p"] | "";
    if (!*path || !SdMan.exists(path)) continue;
    auto point = std::upper_bound(top.begin(), top.end(), when,
        [](uint32_t time, const Candidate& item) { return time > item.t; });
    top.insert(point, {when, book});
    if (top.size() > 10) top.pop_back();
  }
  std::vector<RecentBook> recent;
  for (const auto& item : top) {
    const JsonObjectConst b = item.book;
    const std::string path = b["p"] | "";
    std::string title = b["ti"] | "";
    if (title.empty()) {
      title = path.substr(path.find_last_of('/') + 1);
      const size_t ext = title.find_last_of('.');
      if (ext != std::string::npos) title.resize(ext);
    }
    const float pc = (b["recent_at"] | 0U) > (b["t"] | 0U) ? (b["recent_pc"] | -1.f) : (b["pc"] | -1.f);
    recent.emplace_back(path, "", title, b["au"] | "", pc);
  }
  RECENT_BOOKS.mergeCardHistory(recent);
}
#endif

/** The card's shared numbers and quotes, kept for the Polka screen and the sleep screen. */
uint32_t fetchCardData(bool& gotReading, bool light, const SleepBudget* budget) {
  gotReading = false;
  uint32_t latest = 0;
  std::string body;
  char path[64];
  snprintf(path, sizeof(path), "/api/device/reading?tz=%d", SETTINGS.getTimeZoneOffsetMinutes());
  if (httpRequest("GET", path, nullptr, &body, true, nullptr, nullptr, light ? 4000 : 20000, budget) == 200) {
    JsonDocument doc;
    if (deserializeJson(doc, body) == DeserializationError::Ok && (doc["ok"] | false)) {
      const SdIoMutex::Lock guard;
      if ((doc["card"] | 0)==cfg.card && doc["reading"]["today_seconds"].is<uint32_t>() && (doc["time"] | 0U)>0) {
        gotReading = writeAll(kReading, body);
        if (gotReading) { savedReadingCard=-1; latest=doc["reading"]["latest_reading_at"] | 0U; }
      }
    }
  }
  if ((!light || cfg.sleepQuote) && httpRequest("GET", "/api/device/quotes?limit=8", nullptr, &body, true, nullptr, nullptr, light ? 3000 : 20000, budget) == 200) {
    JsonDocument doc;
    if (deserializeJson(doc, body) == DeserializationError::Ok && (doc["ok"] | false)) writeAll(kQuotes, body);
  }
  return latest;
}

std::string plural(const int n, const char* one, const char* few, const char* many) {
  const int d = n % 10;
  const int h = n % 100;
  const char* word = (d == 1 && h != 11) ? one : (d >= 2 && d <= 4 && (h < 12 || h > 14)) ? few : many;
  return std::to_string(n) + " " + word;
}

std::string reportLine(const SyncReport& r) {
  std::string line;
  const auto add = [&line](const std::string& part) {
    if (!line.empty()) line += ", ";
    line += part;
  };
  if (r.sessions > 0) add(plural(r.sessions, "сессия чтения", "сессии чтения", "сессий чтения"));
  if (r.books > 0) add(plural(r.books, "новая книга", "новые книги", "новых книг"));
  if (r.places > 0) add("место из " + plural(r.places, "книги", "книг", "книг"));
  if (r.quotes > 0) add("цитаты из " + plural(r.quotes, "книги", "книг", "книг"));
  return line.empty() ? "Всё на месте" : line;
}

}  // namespace

// --- Public: status -------------------------------------------------------------------

Status status() {
  loadConfig();
  Status s;
  s.paired = !cfg.token.empty();
  s.card = cfg.card;
  s.lastSync = cfg.lastSync;
  s.lastResult = cfg.lastResult;
  s.pendingSessions = countPending();
  s.autoSync = cfg.autoSync;
  s.sleepQuote = cfg.sleepQuote;
  return s;
}

bool paired() {
  loadConfig();
  return !cfg.token.empty();
}

void setAutoSync(const bool on) {
  loadConfig();
  cfg.autoSync = on;
  saveConfig();
}

void setSleepQuote(const bool on) {
  loadConfig();
  cfg.sleepQuote = on;
  saveConfig();
}

// --- Public: reader hooks ---------------------------------------------------------------

namespace {
/** A stretch of reading in any book. spine < 0: a book without chapters. */
void interval(const std::string& path, const std::string& title, const std::string& author, const uint32_t elapsedMs,
              const bool pageTurned, const int spine, const float frac, const float percent) {
  const uint32_t now = nowUnix();
  if (elapsedMs == 0 || now < kClockValid) return;  // without a clock a session has no time
  loadConfig();
  if (cfg.token.empty()) return;

  if (!cur.active || cur.path != path || now > cur.last + kSessionGapSec) {
    endSession();
    cur.path = path;
    cur.id = KOReaderDocumentId::calculate(path);
    if (cur.id.size() != 32) {
      cur = Session{};
      return;
    }
    cur.title = title;
    cur.author = author;
    cur.start = now - std::min<uint32_t>(elapsedMs / 1000, 3600);
    cur.first = percent;
    cur.active = true;
  }
  cur.ms += elapsedMs;
  cur.last = now;
  if (pageTurned) ++cur.pages;
  cur.percent = percent;
  cur.spine = spine;
  cur.frac = std::max(0.0f, std::min(0.999f, frac));
}

/** The book entry with this path, or a null object. */
JsonObject entryByPath(JsonDocument& books, const std::string& path) {
  for (JsonPair kv : books.as<JsonObject>()) {
    if (path == (kv.value()["p"] | "")) return kv.value().as<JsonObject>();
  }
  return JsonObject();
}

/** A catalog percent is an opening position too, but an undated preview must never rewind a local reader. */
bool findPlace(const std::string& path, bool atStart, uint32_t localTime, ResumeTicket& ticket, float& percent,
               int& spine, float& frac) {
  ticket = {};
  loadConfig();
  if (cfg.token.empty()) return false;
  const SdIoMutex::Lock sd;
  JsonDocument books(catalogAllocator());
  if (!loadBooks(books)) return false;
  // Use the physical EPUB identity, including when Library and Recent spell its path differently.
  const auto id = KOReaderDocumentId::calculate(path);
  const auto b = books[id].as<JsonObjectConst>();
  if (id.size() != 32 || b.isNull()) return false;
  const uint32_t exact = b["t"] | 0U, recent = b["recent_at"] | 0U, accepted = b["ra"] | 0U;
  if (localTime < kClockValid) localTime = 0;  // older progress.bin stored uptime
  const bool waiting = !b["pp"].isNull();
  const bool summary = !b["recent_pc"].isNull() && (b["recent_pc"] | -1.f) > 0.f &&
                       recent > exact && recent > accepted && recent > localTime &&
                       (atStart || localTime || accepted);
  if (atStart && !localTime && legacyEcho(b)) {
    percent=b["recent_pc"]; spine=-1; frac=0; ticket={id,exact};
  } else if (summary) {
    percent = b["recent_pc"]; spine = -1; frac = 0;
    ticket = {id, recent};
  } else if (exact > accepted && exact >= localTime &&
             (waiting || (atStart && !b["from"].isNull() && !b["pc"].isNull()))) {
    percent = waiting ? (b["pp"] | -1.f) : (b["pc"] | -1.f);
    spine = waiting ? (b["ps"] | -1) : (b["sp"] | -1);
    frac = waiting ? (b["pf"] | 0.f) : (b["fr"] | 0.f);
    ticket = {id, exact};
  } else return false;
  if (percent < 0.f || percent > 1.f || !std::isfinite(percent)) { ticket = {}; return false; }
  frac = std::clamp(frac, 0.f, 1.f);
  return true;
}
}  // namespace

void readingInterval(const Epub& epub, const uint32_t elapsedMs, const bool pageTurned, const int spineIndex,
                     const int page, const int pageCount, const float percent) {
  interval(epub.getPath(), epub.getTitle(), epub.getAuthor(), elapsedMs, pageTurned, std::max(0, spineIndex),
           pageCount > 0 ? static_cast<float>(page) / static_cast<float>(pageCount) : 0.0f, percent);
}

void pageShown(const std::string& path, const std::string& title, const std::string& author, const float percent) {
  const unsigned long now = millis();
  const bool same = pageShownAt != 0 && pagePath == path;
  const unsigned long elapsed = same ? now - pageShownAt : 0;
  pagePath = path;
  pageShownAt = now == 0 ? 1 : now;
  // The first page of a visit starts the clock. A page left open for long was not read.
  if (elapsed < 1000 || elapsed > kMaxPageMs) return;
  interval(path, title, author, static_cast<uint32_t>(elapsed), true, -1, 0.0f, percent);
  checkpoint();
}

static void fetchOpeningPlace(const std::string& path);

bool pendingPlace(const Epub& epub, bool atStart, uint32_t localTime, ResumeTicket& ticket, int& spineIndex, float& fraction) {
  float percent = 0.0f;
  int spine = -1;
  float frac = 0.0f;
  const int spines = epub.getSpineItemsCount();
  if (spines <= 0) return false;  // not loaded yet: the place keeps waiting
  fetchOpeningPlace(epub.getPath());
  if (!findPlace(epub.getPath(), atStart, localTime, ticket, percent, spine, frac)) return false;
  if (spine >= 0 && spine < spines) {
    spineIndex = spine;
    fraction = frac;
    return true;
  }
  // a share of the whole book: find the chapter by size, as «Go to percent» does
  const size_t bookSize = epub.getBookSize();
  if (bookSize == 0) { ticket = {}; return false; }
  const auto target = static_cast<size_t>(static_cast<double>(percent) * static_cast<double>(bookSize - 1));
  size_t before = 0;
  for (int i = 0; i < spines; ++i) {
    const size_t upTo = epub.getCumulativeSpineItemSize(i);
    if (target < upTo || i == spines - 1) {
      spineIndex = i;
      fraction = upTo > before ? static_cast<float>(target - std::min(target, before)) / static_cast<float>(upTo - before)
                               : 0.0f;
      fraction = std::max(0.0f, std::min(0.999f, fraction));
      return true;
    }
    before = upTo;
  }
  return false;
}

float pendingPercent(const std::string& path, bool atStart, ResumeTicket& ticket) {
  float percent = 0.0f;
  int spine = -1;
  float frac = 0.0f;
  return findPlace(path, atStart, 0, ticket, percent, spine, frac) ? percent : -1.0f;
}

void placeDisplayed(ResumeTicket& ticket) {
  if (ticket.id.empty()) return;
  const SdIoMutex::Lock sd;
  JsonDocument books(catalogAllocator());
  if (!loadBooks(books)) return;
  auto b = books[ticket.id].as<JsonObject>();
  if (!b.isNull() && ticket.stamp > (b["ra"] | 0U)) {
    b["ra"] = ticket.stamp;
    if ((b["t"] | 0U) <= ticket.stamp) {
      // A consumed remote candidate must also become the primary catalog position.
      if (ticket.stamp==(b["recent_at"] | 0U) && ticket.stamp>(b["t"] | 0U)) {
        b["pc"]=b["recent_pc"].as<float>(); b["sp"]=-1; b["fr"]=0.f;
      } else if (!b["pp"].isNull()) {
        b["pc"]=b["pp"].as<float>(); b["sp"]=b["ps"] | -1; b["fr"]=b["pf"] | 0.f;
      }
      b["t"]=ticket.stamp; b["st"]=ticket.stamp;
      b.remove("pp"); b.remove("ps"); b.remove("pf");
    }
    if (!writeJson(kBooks, books)) return;
  }
  ticket = {};
}

void reconcileDisplayed(const Epub& epub,int spine,int page,int pages,float fraction) {
  if (!paired() || pages<=0 || !std::isfinite(fraction)) return;
  const SdIoMutex::Lock guard;
  JsonDocument books(catalogAllocator());
  if (!loadBooks(books)) return;
  auto b=books[KOReaderDocumentId::calculate(epub.getPath())].as<JsonObject>();
  if (!legacyEcho(b) || std::fabs(fraction-(b["recent_pc"] | 0.f))>0.025f) return;
  b["pc"]=b["recent_pc"].as<float>(); b["sp"]=spine; b["fr"]=float(page)/pages; b["st"]=b["t"].as<uint32_t>();
  writeJson(kBooks,books);
}

void checkpoint() {
  if (!cur.active || cur.ms < kMinSessionMs) return;
  JsonDocument doc;
  sessionToJson(cur, doc);
  doc["path"] = cur.path;
  doc["title"] = cur.title;
  doc["author"] = cur.author;
  doc["first"] = cur.first;
  doc["percent"] = cur.percent;
  doc["spine"] = cur.spine;
  doc["frac"] = cur.frac;
  writeJson(kCurrent, doc);
}

void bookClosed() {
  endSession();
  pagePath.clear();
  pageShownAt = 0;
}

// --- Public: rating and a line -----------------------------------------------------------

namespace {
/** The entry of a book to put a mark on; made when the book was never read with the card. */
JsonObject markEntry(JsonDocument& books, const std::string& path, const std::string& title,
                     const std::string& author) {
  JsonObject b = entryByPath(books, path);
  if (!b.isNull()) return b;
  const std::string id = KOReaderDocumentId::calculate(path);
  if (id.size() != 32) return JsonObject();
  b = bookEntry(books, id);
  b["p"] = path;
  b["ti"] = title;
  b["au"] = author;
  return b;
}

/** The time of an edit: now, and always later than the value it replaces. */
uint32_t editTime(const uint32_t previous) {
  const uint32_t now = nowUnix() >= kClockValid ? nowUnix() : std::max<uint32_t>(cfg.lastSync, 1);
  return std::max(now, previous + 1);
}
}  // namespace

Mark mark(const std::string& path) {
  Mark out;
  loadConfig();
  if (cfg.token.empty()) return out;
  JsonDocument books(catalogAllocator());
  if (!loadBooks(books)) return out;
  const JsonObject b = entryByPath(books, path);
  if (b.isNull()) return out;
  out.rating = std::max(0, std::min(5, b["r"] | 0));
  out.line = b["ln"] | "";
  return out;
}

std::vector<ReadBook> readBooks(const size_t limit) {
  std::vector<ReadBook> out;
  loadConfig();
  if (cfg.token.empty()) return out;
  JsonDocument books(catalogAllocator());
  if (!loadBooks(books)) return out;
  for (JsonPair kv : books.as<JsonObject>()) {
    const JsonObject b = kv.value().as<JsonObject>();
    ReadBook book;
    book.path = b["p"] | "";
    book.lastRead = std::max(b["t"] | 0U, b["recent_at"] | 0U);
    // no place at all: on the card, but read neither here nor on another device of the card
    if (book.path.empty() || book.lastRead == 0) continue;
    book.title = b["ti"] | "";
    if (book.title.empty()) {  // never opened here: the file name without the extension
      const size_t slash = book.path.find_last_of('/');
      book.title = slash == std::string::npos ? book.path : book.path.substr(slash + 1);
      const size_t dot = book.title.find_last_of('.');
      if (dot != std::string::npos && dot > 0) book.title.resize(dot);
    }
    book.author = b["au"] | "";
    const float pc = (b["recent_at"] | 0U) > (b["t"] | 0U) ? (b["recent_pc"] | 0.f) : (b["pc"] | 0.f);
    book.percent = static_cast<int>(std::clamp(pc, 0.f, 1.f) * 100.f + 0.5f);
    book.rating = std::max(0, std::min(5, b["r"] | 0));
    book.line = b["ln"] | "";
    out.push_back(book);
  }
  std::sort(out.begin(), out.end(), [](const ReadBook& a, const ReadBook& b) { return a.lastRead > b.lastRead; });
  if (out.size() > limit) out.resize(limit);
  return out;
}

void setRating(const std::string& path, const std::string& title, const std::string& author, const int rating) {
  loadConfig();
  if (cfg.token.empty()) return;
  JsonDocument books(catalogAllocator());
  if (!loadBooks(books)) return;
  JsonObject b = markEntry(books, path, title, author);
  if (b.isNull()) return;
  b["r"] = std::max(0, std::min(5, rating));
  b["rt"] = editTime(b["rt"] | 0U);
  b["mn"] = 1;
  writeJson(kBooks, books);
}

void setLine(const std::string& path, const std::string& title, const std::string& author, const std::string& line) {
  loadConfig();
  if (cfg.token.empty()) return;
  JsonDocument books(catalogAllocator());
  if (!loadBooks(books)) return;
  JsonObject b = markEntry(books, path, title, author);
  if (b.isNull()) return;
  b["ln"] = line;
  b["lt"] = editTime(b["lt"] | 0U);
  b["mn"] = 1;
  writeJson(kBooks, books);
}

// --- Public: pairing ---------------------------------------------------------------------

Result pairStart(PairTicket& out, std::string& error) {
  loadConfig();
  JsonDocument body;
  body["kind"] = "xteink";
  body["hw"] = hardwareId();
  body["model"] = "Xteink X4 Pro";
  body["polka"] = kVersion;
  body["firmware"] = firmwareName();
  std::string payload;
  serializeJson(body, payload);
  std::string answer;
  const int status = httpRequest("POST", "/api/pair/start", &payload, &answer, false);
  JsonDocument doc;
  if (status != 200 || deserializeJson(doc, answer) != DeserializationError::Ok) {
    error = errorLine(status, answer);
    return status < 0 ? Result::NoNetwork : (status == 429 || status == 503) ? Result::Paused : Result::Failed;
  }
  out.code = doc["code"] | "";
  out.url = doc["url"] | "";
  out.poll = doc["poll"] | "";
  out.expires = nowUnix() + (doc["expires"] | 900U);
  if (out.code.empty() || out.poll.empty()) {
    error = "Сайт не дал код. Попробуйте ещё раз.";
    return Result::Failed;
  }
  return Result::Ok;
}

Result pairPoll(const PairTicket& ticket, std::string& error) {
  JsonDocument body;
  body["poll"] = ticket.poll;
  std::string payload;
  serializeJson(body, payload);
  std::string answer;
  const int status = httpRequest("POST", "/api/pair/poll", &payload, &answer, false);
  JsonDocument doc;
  if (status != 200 || deserializeJson(doc, answer) != DeserializationError::Ok) {
    // a lost answer is not the end of the pairing: the code is still good
    if (status < 0 || status == 429 || status == 503) return Result::Pending;
    error = errorLine(status, answer);
    return Result::Failed;
  }
  const std::string state = doc["status"] | "";
  if (state == "pending") return Result::Pending;
  if (state == "expired") return Result::Expired;
  const std::string token = doc["token"] | "";
  if (state != "ok" || token.empty()) {
    error = "Сайт ответил непонятно. Попробуйте ещё раз.";
    return Result::Failed;
  }
  cur = Session{};
  forgetCardFiles();  // another card's books and places are not this card's
  cfg.token = token;
  cfg.card = doc["card"] | 0;
  cfg.lastSync = cfg.lastFull = cfg.lastAuto = 0;
  cfg.recentSnapshot = 0;
  cfg.recentPending = false;
  cfg.positionsSince = 0;
  cfg.marksSince = 0;
  cfg.placesWaiting = false;
  cfg.booksHash.clear();
  cfg.lastResult.clear();
  saveConfig();
  return Result::Ok;
}

void unlink(const bool tellServer) {
  loadConfig();
  if (tellServer && !cfg.token.empty() && WiFi.status() == WL_CONNECTED) {
    const std::string payload = "{}";
    std::string answer;
    httpRequest("POST", "/api/device/unlink", &payload, &answer, true);
  }
  cur = Session{};
  cfg.token.clear();
  cfg.card = 0;
  cfg.lastSync = cfg.lastFull = cfg.lastAuto = 0;
  cfg.recentSnapshot = 0;
  cfg.recentPending = false;
  cfg.positionsSince = 0;
  cfg.marksSince = 0;
  cfg.placesWaiting = false;
  cfg.booksHash.clear();
  cfg.lastResult.clear();
  saveConfig();
  forgetCardFiles();
}

// --- Public: sync ---------------------------------------------------------------------------

static Result syncInternal(const Progress& progress, SyncReport& report, const bool light, const SleepBudget* budget = nullptr) {
  loadConfig();
  if (cfg.token.empty()) {
    report.error = "Читалка не подключена к билету.";
    return Result::Unauthorized;
  }
  if (WiFi.status() != WL_CONNECTED) {
    report.error = "Нет Wi-Fi.";
    return Result::NoNetwork;
  }
  endSession();
  stopWork = false;
  if (progress) progress("Собираю, что изменилось…");

  JsonDocument books(catalogAllocator());
  if (!loadBooks(books)) {
    report.error = "Не удалось прочитать каталог на карте памяти.";
    return Result::Failed;
  }
  if (!light && indexBooks(books) > 0) {
    trimBooks(books);
    if (!writeJson(kBooks, books)) {
      report.error = "Не удалось сохранить каталог на карте памяти.";
      return Result::Failed;
    }
  }
  std::string payload;
  Outgoing out;
  std::string rejectedLines;
  {
    JsonDocument body(catalogAllocator());
    if (!buildBody(books, body, out, rejectedLines, light)) {
      report.error = "Не прочитан журнал. Проверьте карту памяти.";
      return Result::Failed;
    }
    if (out.booksSent) body["positions_since"] = 0;
    if (body.overflowed()) { report.error = errorLine(NoMemory, ""); return Result::Failed; }
    report.sessions = body["sessions"].is<JsonArray>() ? static_cast<int>(body["sessions"].size()) : 0;
    report.quotes = static_cast<int>(out.quoteHashes.size());
    serializeJson(body, payload);
  }

  if (progress) progress("Отправляю на сайт…");
  std::string answer;
  const int status = httpRequest("POST", "/api/device/sync", &payload, &answer, true, nullptr, nullptr, light ? 7000 : 30000, budget);
  payload.clear();
  payload.shrink_to_fit();
  if (status == 401) {
    // the device was removed on the site: the key is dead, the unsent reading stays
    cfg.token.clear();
    cfg.card = 0;
    saveConfig();
    report.error = "Читалку отключили на сайте. Подключите её заново.";
    return Result::Unauthorized;
  }
  JsonDocument reply(catalogAllocator());
  if (status != 200 || deserializeJson(reply, answer) != DeserializationError::Ok || !(reply["ok"] | false)) {
    report.error = errorLine(status, answer);
    return status < 0 ? Result::NoNetwork : (status == 429 || status == 503) ? Result::Paused : Result::Failed;
  }
  answer.clear();
  answer.shrink_to_fit();

  // A site that does not keep ratings yet ignores them without a word: they wait for one that does.
  if (!reply["marks"].is<JsonArrayConst>()) out.markIds.clear();
  JsonDocument finalPart(catalogAllocator());
  if (out.booksSent && out.listIds.size() > kMaxBooksPerSync) {
    const int sent = sendListParts(books, out, finalPart);
    if (sent != 200) {
      report.error = sent == 0 ? "Обмен прерван." : errorLine(sent, "");
      return sent < 0 ? Result::NoNetwork : Result::Failed;
    }
  }
  // Apply pages in memory before advancing either the cursor or the local journal.
  report.places = applyPlaces(books, reply["positions"].as<JsonArrayConst>());
  report.places += applyPlaces(books, finalPart["positions"].as<JsonArrayConst>());
  std::string after = (finalPart.isNull() ? reply : finalPart)["positions_next"] | "";
  bool moreLater = false;
  for (int page = 0; !after.empty(); ++page) {
    if (light) { moreLater = true; break; }
    if (stopWork.load() || page >= 1000) { report.error = "Обмен прерван."; return Result::Failed; }
    JsonDocument request;
    request["positions_since"] = out.booksSent ? 0 : cfg.positionsSince;
    request["positions_after"] = after;
    std::string data, response;
    serializeJson(request, data);
    const int code = httpRequest("POST", "/api/device/sync", &data, &response, true);
    JsonDocument next(catalogAllocator());
    if (code != 200 || deserializeJson(next, response) || !(next["ok"] | false) || !next["positions"].is<JsonArray>()) {
      report.error = "Не все места получены. Повторите обмен.";
      return Result::Failed;
    }
    report.places += applyPlaces(books, next["positions"].as<JsonArrayConst>());
    const std::string cursor = next["positions_next"] | "";
    if (cursor == after) { report.error = "Повтор страницы обмена."; return Result::Failed; }
    after = cursor;
  }
  if (reply["ybx_books"].is<JsonArrayConst>()) {
    for (JsonPair entry : books.as<JsonObject>()) entry.value().as<JsonObject>().remove("yb");
    for (JsonVariantConst id : reply["ybx_books"].as<JsonArrayConst>()) {
      if (!id.is<const char*>()) continue;
      auto b = books[id.as<const char*>()].as<JsonObject>();
      if (!b.isNull()) b["yb"] = true;
    }
  }
  report.places += applyPlaces(books, reply["ybx_positions"].as<JsonArrayConst>(), true);
  markSent(books, out);
  const uint32_t serverTime = reply["time"] | 0U;
  setClockFromSite(serverTime);
  // One second back: the site answers with places it received *after* the given second, and
  // a place another device sent within this very second would otherwise never come. A place
  // that comes twice is harmless (see applyPlaces).
  if (reply["card"].is<int>()) cfg.card = reply["card"] | cfg.card;
  applyMarks(books, reply["marks"].as<JsonArrayConst>());
  if (!writeJson(kBooks, books)) { report.error = "Не удалось сохранить места чтения."; return Result::Failed; }
  if (moreLater) cfg.positionsSince = 0;
  else if (serverTime >= kClockValid) cfg.positionsSince = serverTime - 1;
  if (out.booksSent) { cfg.recentPending = true; cfg.booksHash = out.booksHash; }
  if (!acknowledgeJournal(out.journalBytes, rejectedLines)) {
    report.error = "Не удалось сохранить журнал. Повторите обмен.";
    return Result::Failed;
  }
  saveConfig();

  const bool pendingFiles = light && reply["inbox"].size() > 0;
  if (!light) report.books = fetchInbox(books, reply["inbox"].as<JsonArrayConst>(), progress);
  if (report.books > 0) {
    cfg.recentPending = true;
    trimBooks(books);
    writeJson(kBooks, books);
  }

  if (!stopWork.load()) {
    if (progress) progress("Получаю статистику билета…");
    bool gotReading = false;
    const uint32_t latest = fetchCardData(gotReading, light, budget);
    if (!gotReading) {
      report.error = "Чтение отправлено. Статистика билета не получена. Повторите обмен.";
      return Result::Failed;
    }
    if (progress && latest && (cfg.recentPending || latest != cfg.recentSnapshot)) progress("Сверяю недавние книги…");
    if (light && latest && latest != cfg.recentSnapshot) cfg.recentPending = true;
    if (!light && !refreshRecentCatalog(books, latest)) {
      report.error = "Обмен прошёл. Не удалось получить всю историю чтения. Повторите обновление.";
      return Result::Failed;
    }
#if !defined(POLKA_HOST_TEST) && !defined(SIMULATOR)
    updateHomeRecent(books);
#endif
  }

  cfg.lastSync = nowUnix() >= kClockValid ? nowUnix() : serverTime;
  if (!light) cfg.lastFull = cfg.lastSync;
  cfg.lastResult = reportLine(report);
  if (pendingFiles) cfg.lastResult += ". Есть книги. Нажмите «Синхронизировать».";
  if (!rejectedLines.empty()) cfg.lastResult += ". Проверьте journal-recovery.jsonl.";
  saveConfig();
#if defined(ARDUINO_ARCH_ESP32)
  INX_SERIAL.printf("[%lu] [Polka] sync ok index=%u positions=%d sessions=%d\n", millis(),
                    static_cast<unsigned>(books.size()), report.places, report.sessions);
#endif
  return Result::Ok;
}

void cancelWork() { stopWork = true; }

// --- Public: the card's library ------------------------------------------------------------

Result libraryPage(const std::string& after, LibraryPage& out, std::string& error) {
  loadConfig();
  out = LibraryPage{};
  if (cfg.token.empty()) {
    error = "Читалка не подключена к билету.";
    return Result::Unauthorized;
  }
  std::string answer;
  const int status = httpRequest("GET", "/api/device/library/queue" + (after.empty() ? "" : "?after=" + after), nullptr,
                                 &answer, true);
  JsonDocument reply;
  if (status != 200 || deserializeJson(reply, answer) != DeserializationError::Ok || !(reply["ok"] | false)) {
    error = status == 401 ? "Читалку отключили на сайте. Подключите её заново." : errorLine(status, answer);
    return status == 401 ? Result::Unauthorized : status < 0 ? Result::NoNetwork : Result::Failed;
  }
  for (JsonObjectConst item : reply["inbox"].as<JsonArrayConst>()) {
    LibraryBook book;
    book.id = item["id"] | "";
    book.name = item["name"] | "";
    book.title = item["title"] | "";
    book.authors = item["authors"] | "";
    book.shelf = item["shelf"] | "";
    book.size = item["size"] | 0U;
    book.parts = item["parts"] | 1;
    if (book.title.empty()) book.title = book.name;
    if (!book.id.empty()) out.books.push_back(book);
  }
  out.next = reply["next"] | "";
  return Result::Ok;
}

Result libraryFetch(const LibraryBook& book, std::string& savedPath, std::string& error) {
  loadConfig();
  if (cfg.token.empty()) {
    error = "Читалка не подключена к билету.";
    return Result::Unauthorized;
  }
  if (book.id.empty() || book.parts < 1 || book.parts > 64) {
    error = "Эту книгу скачать нельзя.";
    return Result::Failed;
  }
  stopWork = false;
  std::string path, md5, dir;
  if (!downloadBook("/api/device/library/file/", book.id, book.parts, book.size, book.shelf,
                    cleanName(book.name, "book.epub"), path, md5, dir) ||
      md5.size() != 32) {
    error = "Не удалось скачать. Проверьте Wi-Fi и место на карте памяти.";
    return Result::Failed;
  }

  JsonDocument ack;
  ack["id"] = book.id;
  ack["ok"] = true;
  ack["path"] = path.substr(1);
  ack["md5"] = md5;
  ack["shelf"] = dir.size() > 7 ? dir.substr(7) : "";
  ack["include_position"] = true;
  std::string payload;
  serializeJson(ack, payload);
  std::string answer;
  const int status = httpRequest("POST", "/api/device/library/ack", &payload, &answer, true);

  JsonDocument books(catalogAllocator());
  if (!loadBooks(books)) { error = "Не удалось прочитать каталог на карте памяти."; return Result::Failed; }
  JsonObject b = bookEntry(books, md5);
  b["p"] = path;
  b["ti"] = book.title;
  b["au"] = book.authors;
  // where the card's other devices are in this book: it opens there
  JsonDocument reply;
  if (status == 200 && deserializeJson(reply, answer) == DeserializationError::Ok) {
    applyPlaces(books, reply["positions"].as<JsonArrayConst>());
  }
  trimBooks(books);
  writeJson(kBooks, books);
  saveConfig();
  savedPath = path;
  return Result::Ok;
}

Result sync(const Progress& progress, SyncReport& report) {
  return syncInternal(progress, report, false);
}

static bool connectSaved(const SleepBudget& budget, bool opening) {
  const bool wasConnected = WiFi.status() == WL_CONNECTED;
  if (wasConnected) return true;
  WIFI_STORE.loadFromFile();
  const auto& known = WIFI_STORE.getCredentials();
  if (known.empty()) return false;
  if (!wasConnected) {
    WiFi.mode(WIFI_STA);
    const int found = opening && known.size() == 1 ? 0 : WiFi.scanNetworks();
    const WifiCredential* best = opening && known.size() == 1 ? &known.front() : nullptr;
    int bestRssi = -1000;
    for (int i = 0; i < found; ++i) {
      const std::string ssid = WiFi.SSID(i).c_str();
      const WifiCredential* c = WIFI_STORE.findCredential(ssid);
      if (c && WiFi.RSSI(i) > bestRssi) {
        best = c;
        bestRssi = WiFi.RSSI(i);
      }
    }
    WiFi.scanDelete();
    if (!best) {
      WiFi.mode(WIFI_OFF);
      return false;
    }
    WiFi.begin(best->ssid.c_str(), best->password.c_str());
    const unsigned long started = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - started < (opening ? 3500U : 6000U) && budget.remaining()) delay(100);
  }
  if (WiFi.status() == WL_CONNECTED && budget.remaining()) return true;
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  return false;
}

// A regular sync refreshes the list of explicitly linked physical EPUBs.
// No SD mutex is held while waiting for the network.
static void fetchOpeningPlace(const std::string& path) {
  loadConfig();
  if (!cfg.autoSync || cfg.token.empty()) return;
  std::string id;
  {
    const SdIoMutex::Lock sd;
    JsonDocument catalog(catalogAllocator());
    if (!loadBooks(catalog) || !(entryByPath(catalog, path)["yb"] | false)) return;
    id = KOReaderDocumentId::calculate(path);
    auto book = catalog[id].as<JsonObjectConst>();
    if (id.size()!=32 || !(book["yb"] | false) || (book["t"] | 0U) > (book["st"] | 0U)) return;
  }
  const bool connected = WiFi.status() == WL_CONNECTED;
  const SleepBudget budget;
  if (!connectSaved(budget, true)) return;
  const std::string body = "{\"ybx_open\":\"" + id + "\"}";
  std::string answer;
  const int status = httpRequest("POST", "/api/device/sync", &body, &answer, true, nullptr, nullptr, 4500, &budget);
  if (!connected) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
  JsonDocument reply(catalogAllocator());
  if (status != 200 || deserializeJson(reply, answer) != DeserializationError::Ok ||
      !(reply["ok"] | false) || !reply["ybx_books"].is<JsonArrayConst>()) return;
  setClockFromSite(reply["time"] | 0U);
  const SdIoMutex::Lock sd;
  JsonDocument catalog(catalogAllocator());
  if (!loadBooks(catalog)) return;
  auto book = catalog[id].as<JsonObject>();
  if (book.isNull() || !(book["yb"] | false)) return;
  if ((reply["ybx_books"][0] | std::string()) != id) {
    book.remove("yb");
    if ((book["from"] | std::string()) == "ybx") {
      book.remove("pp"); book.remove("from");
    }
    writeJson(kBooks, catalog);
    return;
  }
  auto places = reply["ybx_positions"].as<JsonArrayConst>();
  if (places.size()!=1 || (places[0]["id"] | std::string()) != id ||
      (places[0]["percent"] | -1.f) <= (book["pc"] | -1.f)) return;
  if (applyPlaces(catalog, places, true)) writeJson(kBooks, catalog);
}

bool syncBeforeSleep(GfxRenderer& renderer) {
  (void)renderer;
  loadConfig();
  if (cfg.token.empty() || !cfg.autoSync) return false;
  endSession();
  const uint32_t now = nowUnix();
  if (now < kClockValid) return false;
  {
    const SdIoMutex::Lock sd;
    bool pending = false;
    JsonDocument books(catalogAllocator());
    if (loadBooks(books)) {
      for (JsonPairConst kv : books.as<JsonObjectConst>()) {
        const auto b = kv.value();
        if ((b["yb"] | false) && (b["t"] | 0U) > (b["st"] | 0U)) { pending = true; break; }
      }
    }
    if (!pending && (!SdMan.exists(kJournal) ||
        (cfg.lastAuto && now >= cfg.lastAuto && now - cfg.lastAuto < kAutoSyncEverySec))) return false;
  }

  const SleepBudget budget;
  const bool wasConnected = WiFi.status() == WL_CONNECTED;
  if (!connectSaved(budget, false)) return false;
  cfg.lastAuto = now;
  saveConfig();
  bool synced = false;
  if (WiFi.status() == WL_CONNECTED && budget.remaining()) {
    SyncReport report;
    // Use an already connected network for a daily full refresh. Never initiate
    // a large book transfer just because auto-sync woke the radio.
    const bool full = wasConnected && (!cfg.lastFull || (now >= cfg.lastFull && now - cfg.lastFull >= 86400));
    synced = syncInternal(nullptr, report, !full, full ? nullptr : &budget) == Result::Ok;
  }
  if (!wasConnected) {
    WiFi.disconnect(true);
    delay(100);
    WiFi.mode(WIFI_OFF);
  }
  return synced;
}

// --- Public: what the card knows --------------------------------------------------------------

Reading reading() {
  const SdIoMutex::Lock guard;
  loadConfig();
  if (cfg.card<=0 || cfg.token.empty()) return {};
  if (savedReadingCard!=cfg.card) {
    savedReading = {};
    savedReadingCard = cfg.card;
    JsonDocument doc;
    if (!readJson(kReading,doc,64*1024) || !(doc["ok"] | false) || (doc["card"] | 0)!=cfg.card) return {};
    const JsonObjectConst src = doc["reading"];
    if (!src["today_seconds"].is<uint32_t>() || !src["week_seconds"].is<uint32_t>() || !(doc["time"] | 0U)) return {};
    auto& r=savedReading;
    r.timezoneMinutes = doc["timezone_minutes"] | 0;
    const JsonArrayConst days = doc["days"];
    const size_t count=std::min<size_t>(days.size(),r.days.size());
    for (size_t i=0;i<count;++i) r.days[31-count+i]=days[days.size()-count+i]["seconds"] | 0U;
    r.ok = true;
    r.time = doc["time"] | 0U;
    r.today = src["today_seconds"] | 0U;
    r.week = src["week_seconds"] | 0U;
    r.total = src["total_seconds"] | 0U;
    r.streak = src["streak"] | 0U;
    r.daysRead = src["days_read"] | 0U;
    r.finishedYear = src["finished_year"] | 0U;
    r.goal = src["goal_target"] | 0U;
    r.quotes = src["quotes"] | 0U;
  }
  auto result=savedReading;
  // After midnight (or a time-zone change), yesterday's totals must not be labelled "today".
  const int64_t now=nowUnix(), offset=int64_t(result.timezoneMinutes)*60;
  if (result.timezoneMinutes!=SETTINGS.getTimeZoneOffsetMinutes() ||
      (now>=kClockValid && (now+offset)/86400!=(int64_t(result.time)+offset)/86400)) result.ok=false;
  return result;
}

bool randomQuote(Quote& out) {
  loadConfig();
  if (cfg.card<=0 || cfg.token.empty()) return false;
  JsonDocument doc;
  if (!readJson(kQuotes, doc, 64 * 1024) || (doc["card"] | 0)!=cfg.card) return false;
  std::vector<JsonObjectConst> fit;
  for (JsonObjectConst q : doc["quotes"].as<JsonArrayConst>()) {
    const char* text = q["text_preview"] | "";
    const size_t len = std::strlen(text);
    // whole quotes only, short enough for a screen in a large face
    if (len >= 30 && len <= 460 && !(q["text_truncated"] | false)) fit.push_back(q);
  }
  if (fit.empty()) return false;
  const JsonObjectConst q = fit[randomNumber() % fit.size()];
  out.text = q["text_preview"] | "";
  out.title = q["title"] | "";
  out.authors = q["authors"] | "";
  return true;
}

void wrapText(const GfxRenderer& renderer, const int fontId, const std::string& text, const int maxWidth,
              const size_t maxLines, std::function<void(const std::string&)> line) {
  std::string current;
  size_t lines = 0;
  size_t pos = 0;
  const auto emit = [&](const std::string& s) {
    if (lines < maxLines) line(s);
    ++lines;
  };
  while (pos < text.size() && lines < maxLines) {
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\n' || text[pos] == '\r' || text[pos] == '\t')) {
      if (text[pos] == '\n' && !current.empty()) {
        emit(current);
        current.clear();
      }
      ++pos;
    }
    size_t end = pos;
    while (end < text.size() && text[end] != ' ' && text[end] != '\n' && text[end] != '\r' && text[end] != '\t') ++end;
    if (end == pos) break;
    const std::string word = text.substr(pos, end - pos);
    const std::string candidate = current.empty() ? word : current + " " + word;
    if (!current.empty() && renderer.text.getUntranslatedWidth(fontId, candidate.c_str()) > maxWidth) {
      emit(current);
      current = word;
    } else {
      current = candidate;
    }
    pos = end;
  }
  if (!current.empty()) {
    // the last line that fits says there was more
    if (lines + 1 >= maxLines && pos < text.size()) current += "…";
    emit(current);
  }
}

bool renderSleepQuote(GfxRenderer& renderer) {
  loadConfig();
  if (!cfg.sleepQuote || cfg.token.empty()) return false;
  Quote quote;
  if (!randomQuote(quote)) return false;

  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int margin = width / 10;
  const int textWidth = width - 2 * margin;
  const int quoteFont = systemFontIdForPointSize(quote.text.size() > 300 ? 12 : 14);
  const int metaFont = systemFontIdForPointSize(10);
  const int smallFont = systemFontIdForPointSize(8);
  const int lineHeight = renderer.text.getLineHeight(quoteFont) + 6;

  std::vector<std::string> lines;
  wrapText(renderer, quoteFont, "«" + quote.text + "»", textWidth, 16, [&lines](const std::string& s) {
    lines.push_back(s);
  });
  const int metaHeight = renderer.text.getLineHeight(metaFont) + 4;
  const int blockHeight = static_cast<int>(lines.size()) * lineHeight + 24 + 2 * metaHeight;
  int y = std::max(margin + 40, (height - blockHeight) / 2);

  renderer.clearScreen();
  renderer.text.renderUntranslated(smallFont, margin, y - 44, "ПОЛКА", true, EpdFontFamily::BOLD);
  for (const auto& l : lines) {
    renderer.text.renderUntranslated(quoteFont, margin, y, l.c_str(), true, EpdFontFamily::REGULAR);
    y += lineHeight;
  }
  y += 24;
  if (!quote.authors.empty()) {
    const std::string authors = renderer.text.truncate(metaFont, quote.authors.c_str(), textWidth, EpdFontFamily::BOLD);
    renderer.text.renderUntranslated(metaFont, margin, y, authors.c_str(), true, EpdFontFamily::BOLD);
    y += metaHeight;
  }
  if (!quote.title.empty()) {
    const std::string title = renderer.text.truncate(metaFont, quote.title.c_str(), textWidth);
    renderer.text.renderUntranslated(metaFont, margin, y, title.c_str(), true, EpdFontFamily::REGULAR);
  }
  renderer.displayBuffer(HalDisplay::HALF_REFRESH);
  return true;
}

}  // namespace polka
