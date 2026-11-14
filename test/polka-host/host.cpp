// polka-host: src/polka/Polka.cpp on a computer, against a local copy of the card's site.
// One run is one boot of the reader; the SD card is the folder POLKA_SD. See run.mjs.
#include <Arduino.h>
#include <ArduinoJson.h>
#include <Epub.h>
#include <GfxRenderer.h>
#include <KOReaderDocumentId.h>
#include <SDCardManager.h>
#include <WiFi.h>

#include <md5.h>

#include <chrono>
#include <iostream>
#include <vector>

#include "activity/reader/Epub/EpubAnnotationStorage.h"
#include "polka/Polka.h"
#include "state/NetworkCredential.h"
#include "state/SystemSetting.h"

namespace polka {
int hostHttp(const char* method, const std::string& path, const std::string* body, std::string* out,
             const std::string& token, FsFile* file, size_t* received);
uint32_t hostNow();
}  // namespace polka

HostSerial INX_SERIAL;
HostEsp ESP;
SDCardManager SdMan;
HostWiFi WiFi;
HostWifiStore WIFI_STORE;
HostSettings SETTINGS;

static std::string env(const char* name, const char* fallback = "") {
  const char* v = getenv(name);
  return v && *v ? v : fallback;
}

std::string sdRoot() { return env("POLKA_SD", "/tmp/polka-sd"); }

static uint32_t clockOffset = 0;  // seconds the test moved the clock within this boot

unsigned long millis() {
  using namespace std::chrono;
  static const auto start = steady_clock::now();
  return 5000UL + static_cast<unsigned long>(duration_cast<milliseconds>(steady_clock::now() - start).count()) +
         static_cast<unsigned long>(clockOffset) * 1000UL;
}

uint32_t polka::hostNow() {
  const std::string fixed = env("POLKA_NOW");
  return (fixed.empty() ? static_cast<uint32_t>(time(nullptr)) : static_cast<uint32_t>(std::stoul(fixed))) + clockOffset;
}

static std::string quoted(const std::string& s) {
  std::string out = "'";
  for (const char c : s) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return out + "'";
}

int polka::hostHttp(const char* method, const std::string& path, const std::string* body, std::string* out,
                    const std::string& token, FsFile* file, size_t* received) {
  const std::string tmp = sdRoot() + "/.host-http";
  const std::string bodyFile = tmp + ".req";
  const std::string outFile = tmp + ".res";
  std::string cmd = "curl -s --max-time 30 -o " + quoted(outFile) + " -w '%{http_code}' -X " + method;
  cmd += " -H 'Accept: application/json' -H " + quoted("CF-Connecting-IP: " + env("POLKA_IP", "10.9.8.7"));
  if (!token.empty()) cmd += " -H " + quoted("Authorization: Bearer " + token);
  if (body) {
    FILE* f = fopen(bodyFile.c_str(), "wb");
    fwrite(body->data(), 1, body->size(), f);
    fclose(f);
    cmd += " -H 'Content-Type: application/json' --data-binary @" + quoted(bodyFile);
    if (!env("POLKA_TRACE").empty()) fprintf(stderr, ">> %s %s %s\n", method, path.c_str(), body->c_str());
  }
  cmd += " " + quoted(env("POLKA_SERVER", "http://127.0.0.1:8787") + path);
  FILE* p = popen(cmd.c_str(), "r");
  if (!p) return -1;
  char code[16] = {};
  const size_t n = fread(code, 1, sizeof(code) - 1, p);
  const int rc = pclose(p);
  if (rc != 0 || n == 0) return -1;
  const int status = atoi(code);
  std::string data;
  if (FILE* f = fopen(outFile.c_str(), "rb")) {
    char buf[8192];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) data.append(buf, got);
    fclose(f);
  }
  if (!env("POLKA_TRACE").empty() && !file) fprintf(stderr, "<< %d %s\n", status, data.substr(0, 2000).c_str());
  if (file) {
    if (status == 200) file->write(reinterpret_cast<const uint8_t*>(data.data()), data.size());
  } else if (out) {
    *out = data;
  }
  if (received) *received = (file && status != 200) ? 0 : data.size();
  return status;
}

// KOReader's partial MD5, as lib/KOReaderSync/KOReaderDocumentId.cpp computes it.
std::string KOReaderDocumentId::calculate(const std::string& filePath) {
  FILE* f = fopen(hostPath(filePath.c_str()).c_str(), "rb");
  if (!f) return "";
  fseek(f, 0, SEEK_END);
  const size_t size = static_cast<size_t>(ftell(f));
  Md5 md5;
  uint8_t buffer[1024];
  for (int i = -1; i < 11; i++) {
    const size_t offset = i < 0 ? 0 : (static_cast<size_t>(1024) << (2 * i));
    if (offset >= size) continue;
    fseek(f, static_cast<long>(offset), SEEK_SET);
    const size_t got = fread(buffer, 1, std::min<size_t>(1024, size - offset), f);
    if (got > 0) md5.add(buffer, got);
  }
  fclose(f);
  return md5.hex();
}

// Highlights: one per line, "timestamp\ttext\tnote", in the file the firmware would use.
static std::string annFile(const std::string& cachePath, int spine, int page) {
  char name[48];
  snprintf(name, sizeof(name), "/ann/s_%05d_p_%05d.bin", spine, page);
  return cachePath + name;
}

bool EpubAnnotationStorage::load(const std::string& cachePath, int spine, int page,
                                 std::vector<EpubAnnotationRecord>& records) {
  FILE* f = fopen(hostPath(annFile(cachePath, spine, page).c_str()).c_str(), "rb");
  if (!f) return false;
  char line[4096];
  while (fgets(line, sizeof(line), f)) {
    std::string s = line;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    const size_t a = s.find('\t');
    const size_t b = s.find('\t', a + 1);
    if (a == std::string::npos || b == std::string::npos) continue;
    EpubAnnotationRecord r;
    r.timestamp = static_cast<uint32_t>(std::stoul(s.substr(0, a)));
    r.text = s.substr(a + 1, b - a - 1);
    r.note = s.substr(b + 1);
    r.pageWordLo = static_cast<uint16_t>(records.size());
    records.push_back(r);
  }
  fclose(f);
  return true;
}

static const char* name(polka::Result r) {
  switch (r) {
    case polka::Result::Ok: return "ok";
    case polka::Result::Pending: return "pending";
    case polka::Result::Expired: return "expired";
    case polka::Result::NoNetwork: return "no-network";
    case polka::Result::Unauthorized: return "unauthorized";
    case polka::Result::Paused: return "paused";
    default: return "failed";
  }
}

static void print(const JsonDocument& doc) {
  std::string out;
  serializeJson(doc, out);
  std::cout << out << std::endl;
}

int main(int argc, char** argv) {
  const std::vector<std::string> a(argv + 1, argv + argc);
  const std::string cmd = a.empty() ? "" : a[0];
  if (env("POLKA_WIFI") == "off") WiFi.state = WL_DISCONNECTED;
  SdMan.mkdir("/");
  JsonDocument out;

  if (cmd == "pair-start") {
    polka::PairTicket t;
    std::string error;
    out["result"] = name(polka::pairStart(t, error));
    out["code"] = t.code;
    out["url"] = t.url;
    out["poll"] = t.poll;
    out["error"] = error;
  } else if (cmd == "pair-poll") {
    polka::status();
    polka::PairTicket t;
    t.poll = a.at(1);
    std::string error;
    out["result"] = name(polka::pairPoll(t, error));
    out["error"] = error;
  } else if (cmd == "read") {
    // read <path> <title> <author> <seconds> <from%> <to%> <spine> <page> <pageCount> [crash]
    const Epub epub(a.at(1), a.at(2), a.at(3));
    const int seconds = std::stoi(a.at(4));
    const float from = std::stof(a.at(5));
    const float to = std::stof(a.at(6));
    const int spine = std::stoi(a.at(7));
    const int page = std::stoi(a.at(8));
    const int count = std::stoi(a.at(9));
    const int step = 30;
    const int turns = std::max(1, seconds / step);
    for (int i = 1; i <= turns; ++i) {
      const int span = i == turns ? seconds - step * (turns - 1) : step;
      clockOffset += static_cast<uint32_t>(span);
      const float pct = from + (to - from) * i / turns;
      polka::readingInterval(epub, static_cast<uint32_t>(span) * 1000U, true, spine, page, count, pct);
      polka::checkpoint();
    }
    if (a.size() > 10 && a[10] == "crash") {
      out["crashed"] = true;  // the process ends with the session only checkpointed
    } else {
      polka::bookClosed();
    }
    out["pending"] = polka::status().pendingSessions;
    out["now"] = polka::hostNow();
  } else if (cmd == "sync" || cmd == "sleep-sync") {
    if (cmd == "sync") {
      polka::SyncReport r;
      JsonArray steps = out["steps"].to<JsonArray>();
      const polka::Result res = polka::sync([&steps](const char* s) { steps.add(s); }, r);
      out["result"] = name(res);
      out["sessions"] = r.sessions;
      out["places"] = r.places;
      out["quotes"] = r.quotes;
      out["books"] = r.books;
      out["error"] = r.error;
    } else {
      GfxRenderer renderer;
      out["synced"] = polka::syncBeforeSleep(renderer);
      out["wifi_after"] = WiFi.state == WL_CONNECTED ? "on" : "off";
    }
    const polka::Status s = polka::status();
    out["last"] = s.lastResult;
    out["pending"] = s.pendingSessions;
  } else if (cmd == "status") {
    const polka::Status s = polka::status();
    out["paired"] = s.paired;
    out["card"] = s.card;
    out["last_sync"] = s.lastSync;
    out["last"] = s.lastResult;
    out["pending"] = s.pendingSessions;
    out["auto"] = s.autoSync;
    out["sleep_quote"] = s.sleepQuote;
  } else if (cmd == "reading") {
    const polka::Reading r = polka::reading();
    out["ok"] = r.ok;
    out["today"] = r.today;
    out["week"] = r.week;
    out["total"] = r.total;
    out["streak"] = r.streak;
    out["days"] = r.daysRead;
    out["finished_year"] = r.finishedYear;
    out["goal"] = r.goal;
    out["quotes"] = r.quotes;
  } else if (cmd == "set") {
    if (a.at(1) == "auto") polka::setAutoSync(a.at(2) == "on");
    if (a.at(1) == "quote") polka::setSleepQuote(a.at(2) == "on");
    out["ok"] = true;
  } else if (cmd == "sleep") {
    GfxRenderer renderer;
    out["drawn"] = polka::renderSleepQuote(renderer);
    out["text"] = renderer.text.drawn;
  } else if (cmd == "unlink") {
    polka::unlink(a.size() > 1 && a[1] == "tell");
    out["paired"] = polka::status().paired;
  } else if (cmd == "annotate") {
    // annotate <path> <spine> <page> <timestamp> <text> [note]
    const Epub epub(a.at(1), "");
    const std::string file = annFile(epub.getCachePath(), std::stoi(a.at(2)), std::stoi(a.at(3)));
    SdMan.mkdir(file.substr(0, file.find_last_of('/')).c_str());
    FILE* f = fopen(hostPath(file.c_str()).c_str(), "ab");
    fprintf(f, "%s\t%s\t%s\n", a.at(4).c_str(), a.at(5).c_str(), a.size() > 6 ? a[6].c_str() : "");
    fclose(f);
    out["ok"] = true;
  } else if (cmd == "page") {
    // page <path> <title> <author> <seconds per page> <pages> <from%> <to%>: a book without chapters
    const int seconds = std::stoi(a.at(4));
    const int pages = std::stoi(a.at(5));
    const float from = std::stof(a.at(6));
    const float to = std::stof(a.at(7));
    polka::pageShown(a.at(1), a.at(2), a.at(3), from);
    for (int i = 1; i <= pages; ++i) {
      clockOffset += static_cast<uint32_t>(seconds);
      polka::pageShown(a.at(1), a.at(2), a.at(3), from + (to - from) * i / pages);
    }
    polka::bookClosed();
    out["pending"] = polka::status().pendingSessions;
  } else if (cmd == "open") {
    // open <path>: the reader opens an EPUB of ten equal chapters
    const Epub epub(a.at(1), "");
    int spine = -1;
    float frac = 0.0f;
    polka::ResumeTicket ticket;
    const uint32_t localTime = a.size() > 3 ? static_cast<uint32_t>(std::stoul(a.at(3))) : 0;
    const bool atStart = a.size() < 3 || a.at(2) != "local";
    out["taken"] = polka::pendingPlace(epub, atStart, localTime, ticket, spine, frac);
    if (out["taken"] == true && a.size() == 2) polka::placeDisplayed(ticket);
    out["spine"] = spine;
    out["frac"] = frac;
  } else if (cmd == "open-flat") {
    polka::ResumeTicket ticket;
    out["percent"] = polka::pendingPercent(a.at(1), true, ticket);
    if (a.size() == 2) polka::placeDisplayed(ticket);
  } else if (cmd == "rate") {
    polka::setRating(a.at(1), a.at(2), a.at(3), std::stoi(a.at(4)));
    out["rating"] = polka::mark(a.at(1)).rating;
  } else if (cmd == "line") {
    polka::setLine(a.at(1), a.at(2), a.at(3), a.at(4));
    out["line"] = polka::mark(a.at(1)).line;
  } else if (cmd == "mark") {
    const polka::Mark m = polka::mark(a.at(1));
    out["rating"] = m.rating;
    out["line"] = m.line;
  } else if (cmd == "books") {
    JsonArray list = out["books"].to<JsonArray>();
    for (const auto& b : polka::readBooks(70)) {
      JsonObject item = list.add<JsonObject>();
      item["path"] = b.path;
      item["title"] = b.title;
      item["author"] = b.author;
      item["percent"] = b.percent;
      item["rating"] = b.rating;
      item["line"] = b.line;
    }
  } else if (cmd == "library") {
    polka::LibraryPage page;
    std::string error;
    out["result"] = name(polka::libraryPage(a.size() > 1 ? a[1] : "", page, error));
    out["error"] = error;
    out["next"] = page.next;
    JsonArray list = out["books"].to<JsonArray>();
    for (const auto& b : page.books) {
      JsonObject item = list.add<JsonObject>();
      item["id"] = b.id;
      item["name"] = b.name;
      item["title"] = b.title;
      item["authors"] = b.authors;
      item["shelf"] = b.shelf;
      item["size"] = b.size;
      item["parts"] = b.parts;
    }
  } else if (cmd == "fetch") {
    // fetch <id> <name> <title> <authors> <shelf> <size> <parts>
    polka::LibraryBook b;
    b.id = a.at(1);
    b.name = a.at(2);
    b.title = a.at(3);
    b.authors = a.at(4);
    b.shelf = a.at(5);
    b.size = static_cast<uint32_t>(std::stoul(a.at(6)));
    b.parts = std::stoi(a.at(7));
    std::string path, error;
    out["result"] = name(polka::libraryFetch(b, path, error));
    out["path"] = path;
    out["error"] = error;
  } else if (cmd == "id") {
    out["id"] = KOReaderDocumentId::calculate(a.at(1));
  } else {
    std::cerr << "unknown command" << std::endl;
    return 2;
  }
  print(out);
  return 0;
}
