// The Polka layer against a local copy of the card's site (the `server` repository):
//   (server) PORT=8790 ./test/reset-local.sh
//   (here)   ./build.sh && POLKA_SERVER_REPO=<path to server> POLKA_BASE=http://127.0.0.1:8790 node run.mjs
// polka-host is src/polka/Polka.cpp with the SD card in a folder; every call is one boot.
import { execFileSync } from 'node:child_process';
import { mkdtempSync, mkdirSync, writeFileSync, readFileSync, existsSync, readdirSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { randomBytes } from 'node:crypto';

const here = dirname(fileURLToPath(import.meta.url));
const repo = process.env.POLKA_SERVER_REPO;
if (!repo) throw new Error('POLKA_SERVER_REPO is not set');
const { BASE, Browser, Phone, Kindle, title, check, finish } = await import(join(repo, 'test/lib.mjs'));

const sd = mkdtempSync(join(tmpdir(), 'polka-sd-'));
let now = Math.floor(Date.now() / 1000) - 3 * 3600;  // the reader's clock; moved by hand below
const ip = `10.77.${randomBytes(1)[0]}.${randomBytes(1)[0] || 1}`;
function reader(args, more = {}) {
  const out = execFileSync(join(here, 'out/polka-host'), args.map(String), {
    env: { ...process.env, POLKA_SD: sd, POLKA_SERVER: BASE, POLKA_NOW: String(now), POLKA_IP: ip, ...more },
    encoding: 'utf8',
    stdio: ['ignore', 'pipe', process.env.POLKA_TRACE ? 'inherit' : 'ignore'],
  });
  return JSON.parse(out.trim().split('\n').pop());
}

// ------------------------------------------------------------------ pairing
title('pairing');
let r = reader(['status']);
check(r.paired === false && r.pending === 0, 'a new reader has no card', r);
const BOOK = '/Books/Толстой/Анна Каренина.epub';
mkdirSync(join(sd, 'Books/Толстой'), { recursive: true });
writeFileSync(join(sd, BOOK), randomBytes(70000));
r = reader(['read', BOOK, 'Анна Каренина', 'Лев Толстой', 300, 1, 2, 1, 3, 20]);
check(r.pending === 0, 'reading without a card is not recorded', r);

const ticket = reader(['pair-start']);
check(ticket.result === 'ok' && /^\d{6}$/.test(ticket.code) && /^https?:\/\//.test(ticket.url) && ticket.poll, 'the site gives a code', ticket);
r = reader(['pair-poll', ticket.poll]);
check(r.result === 'pending', 'not confirmed yet', r);
const browser = new Browser();
const password = 'reader-secret-1';
r = await browser.req('/api/pair/claim', { method: 'POST', json: { code: ticket.code, mode: 'new', password } });
check(r.status === 200 && r.data.card > 0, 'the browser makes a card with the code', r.data);
const card = r.data.card;
r = reader(['pair-poll', ticket.poll]);
check(r.result === 'ok', 'the reader got its key', r);
r = reader(['status']);
check(r.paired === true && r.card === card, 'the key survives a restart', r);
r = await browser.req('/api/account');
const me = r.data.devices.find((d) => d.kind === 'xteink');
check(me && /X4 Pro/.test(me.model || me.name || ''), 'the card lists an Xteink X4 Pro', r.data.devices);

// ------------------------------------------------------------------ reading
title('reading time and place');
const bookId = reader(['id', BOOK]).id;
r = reader(['read', BOOK, 'Анна Каренина', 'Лев Толстой', 10, 2, 2.1, 1, 3, 20]);
check(r.pending === 0, 'ten seconds are not a session', r);
now += 700;
r = reader(['read', BOOK, 'Анна Каренина', 'Лев Толстой', 600, 10, 12, 3, 5, 40]);
check(r.pending === 1, 'ten minutes are one session', r);
now += 900;
r = reader(['read', BOOK, 'Анна Каренина', 'Лев Толстой', 240, 12, 13, 3, 30, 40, 'crash']);
check(r.crashed && r.pending === 1, 'a session is running when the power goes', r);
now += 300;
r = reader(['status']);
check(r.pending === 2, 'the checkpointed session is kept at the next boot', r);

now += 60;
r = reader(['sync']);
check(r.result === 'ok' && r.sessions === 2 && r.books === 0 && r.pending === 0, 'sync sends two sessions', r);
r = await browser.req('/api/books');
const onSite = (r.data.books || []).find((b) => b.id === bookId);
check(onSite && onSite.title === 'Анна Каренина' && /Толстой/.test(onSite.authors || ''), 'the site knows the book', r.data.books);
check(onSite && Math.abs((onSite.percent ?? onSite.progress?.percent ?? 0) - 0.13) < 0.011, 'and how far it is read', onSite);
r = await browser.req('/api/overview');
const total = r.data.total_seconds ?? r.data.totals?.seconds ?? r.data.reading?.total_seconds;
check(total === 840, 'the card counts 14 minutes', { total, keys: Object.keys(r.data) });
r = reader(['sync']);
check(r.result === 'ok' && r.sessions === 0 && r.last === 'Всё на месте', 'nothing is sent twice', r);
r = await browser.req('/api/overview');
check((r.data.total_seconds ?? r.data.totals?.seconds ?? r.data.reading?.total_seconds) === 840, 'still 14 minutes');

// ------------------------------------------------------------------ highlights
title('highlights');
const QUOTE = 'Проверочная выделенная строка, достаточно длинная для экрана сна.';
reader(['annotate', BOOK, 3, 31, now - 100, QUOTE, 'моя заметка']);
reader(['annotate', BOOK, 4, 2, 5000, 'Вторая строка без верных часов.']);
now += 60;
reader(['read', BOOK, 'Анна Каренина', 'Лев Толстой', 60, 13, 13.5, 4, 2, 30]);
r = reader(['sync']);
check(r.result === 'ok' && r.quotes === 1 && r.sessions === 1, 'highlights go with the next sync', r);
r = await browser.req('/api/quotes');
const q = r.data.quotes || [];
check(q.length === 2 && q.some((x) => x.text === QUOTE && x.note === 'моя заметка'), 'the site has both, with the note', q);
r = reader(['sync']);
check(r.quotes === 0, 'unchanged highlights are not sent again', r);

// ------------------------------------------------------------------ the card's numbers and the sleep screen
title('card numbers and sleep quote');
r = reader(['reading']);
check(r.ok && r.total === 900 && r.quotes === 2 && r.goal > 0, 'the reader keeps the card\'s numbers', r);
r = reader(['sleep']);
check(r.drawn === false, 'no quote on the sleep screen until it is turned on', r);
reader(['set', 'quote', 'on']);
r = reader(['sleep']);
check(r.drawn === true && r.text.includes('ПОЛКА') && r.text.includes('Анна Каренина') && /выделенная строка|Вторая строка/.test(r.text.replace(/\n/g, ' ')), 'a quote of the card is drawn', r);

// ------------------------------------------------------------------ a place from another device
title('place from another device');
const phone = new Phone();
r = await phone.login({ card, password }, 'host-test-phone');
check(r.status === 200, 'an iPhone joins the card', r.data);
now += 120;
r = await phone.req('/api/device/sync', { method: 'POST', json: { positions: [{ id: bookId, t: now, percent: 0.4, spine: 7, frac: 0.5 }] } });
check(r.status === 200, 'the iPhone reads further', r.data);
now += 60;
r = reader(['sync']);
check(r.result === 'ok' && r.places === 1, 'the reader takes the newer place', r);
r = reader(['sync']);
check(r.places === 0, 'the same place is not applied twice', r);
r = reader(['open', BOOK]);
check(r.taken === true && r.spine === 7 && Math.abs(r.frac - 0.5) < 0.001, 'the book opens there: the same chapter', r);
r = reader(['open', BOOK]);
check(r.taken === false, 'and only once', r);
now += 60;
reader(['read', BOOK, 'Анна Каренина', 'Лев Толстой', 120, 40, 41, 7, 520, 1000]);
r = reader(['sync']);
check(r.sessions === 1, 'reading on from there', r);
r = await phone.req('/api/device/sync', { method: 'POST', json: { positions_since: now - 600 } });
const back = (r.data.positions || []).find((p) => p.id === bookId);
check(back && back.spine === 7 && Math.abs(back.percent - 0.41) < 0.005 && back.kind === 'xteink', 'the iPhone sees the Xteink\'s place', r.data.positions);

// ------------------------------------------------------------------ another edition: only a share of the book travels
title('place from another edition');
now += 300;
r = await phone.req('/api/device/sync', { method: 'POST', json: { positions: [{ id: bookId, t: now, percent: 0.62 }] } });
check(r.status === 200, 'a place without a chapter arrives on the card', r.data);
now += 60;
r = reader(['sync']);
check(r.result === 'ok' && r.places === 1, 'the reader takes it', r);
r = reader(['open', BOOK]);
check(r.taken === true && r.spine === 6 && Math.abs(r.frac - 0.199) < 0.01, 'and finds the chapter by the share of the book', r);
now += 60;
reader(['read', BOOK, 'Анна Каренина', 'Лев Толстой', 60, 62, 62.5, 6, 20, 100]);
reader(['sync']);

// ------------------------------------------------------------------ books that were on the card before Polka
title('books already on the card');
const OLD = '/Старое/Чехов - Каштанка.epub';
mkdirSync(join(sd, 'Старое'), { recursive: true });
mkdirSync(join(sd, '.metadata/epub'), { recursive: true });
writeFileSync(join(sd, OLD), randomBytes(50000));
writeFileSync(join(sd, '.metadata/epub/cache.epub'), randomBytes(3000));
writeFileSync(join(sd, 'Старое/картинка.jpg'), randomBytes(3000));
const oldId = reader(['id', OLD]).id;
r = reader(['sync']);
check(r.result === 'ok', 'a sync finds the book on the card', r);
r = await browser.req('/api/account');
r = await browser.req('/api/books');
check((r.data.books || []).some((b) => b.id === oldId), 'the site learns of it', (r.data.books || []).map((b) => b.id));
check(!(r.data.books || []).some((b) => /cache|картинка/.test(b.path || '')), 'caches and pictures are not books');
now += 120;
r = await phone.req('/api/device/sync', { method: 'POST', json: { positions: [{ id: oldId, t: now, percent: 0.3, spine: 2, frac: 0.25 }] } });
now += 60;
r = reader(['sync']);
check(r.places === 1, 'and a place another device has in it comes here', r);
r = reader(['open', OLD]);
check(r.taken === true && r.spine === 2 && Math.abs(r.frac - 0.25) < 0.001, 'the book opens there', r);
r = reader(['books']);
check(r.books.some((b) => b.path === OLD && b.title === 'Чехов - Каштанка' && b.percent === 30), 'it can be rated here: it was read with the card', r.books);

// ------------------------------------------------------------------ TXT, XTC, PDF: no chapters
title('a book without chapters');
const NOTES = '/Books/Заметки.txt';
writeFileSync(join(sd, NOTES), randomBytes(40000));
const notesId = reader(['id', NOTES]).id;
now += 60;
r = reader(['page', NOTES, 'Заметки', '', 40, 6, 10, 16]);
check(r.pending === 1, 'six pages of a TXT are a session', r);
r = reader(['page', NOTES, 'Заметки', '', 900, 2, 16, 18]);
check(r.pending === 1, 'a page left open for a quarter of an hour is not reading', r);
r = reader(['sync']);
check(r.result === 'ok' && r.sessions === 1, 'the session is sent', r);
r = await browser.req('/api/books');
const notes = (r.data.books || []).find((b) => b.id === notesId);
check(notes && notes.title === 'Заметки' && Math.abs((notes.percent ?? 0) - 0.16) < 0.011, 'the site knows the TXT and its place', notes);
r = await browser.req(`/api/books/${notesId}`);
check(r.status === 200 && r.data.stats.seconds === 240, 'and its four minutes', r.data.stats);
now += 300;
r = await phone.req('/api/device/sync', { method: 'POST', json: { positions: [{ id: notesId, t: now, percent: 0.5 }] } });
now += 60;
r = reader(['sync']);
check(r.places === 1, 'a place for the TXT comes from the iPhone', r);
r = reader(['open-flat', NOTES]);
check(Math.abs(r.percent - 0.5) < 0.001, 'the TXT opens in the middle', r);
r = reader(['open-flat', NOTES]);
check(r.percent === -1, 'once', r);

// ------------------------------------------------------------------ a rating and a line
title('rating and a line');
r = reader(['mark', BOOK]);
check(r.rating === 0 && r.line === '', 'a book starts without a mark', r);
r = reader(['rate', BOOK, 'Анна Каренина', 'Лев Толстой', 4]);
check(r.rating === 4, 'four stars on the reader', r);
r = reader(['line', BOOK, 'Анна Каренина', 'Лев Толстой', 'Перечитать зимой']);
check(r.line === 'Перечитать зимой', 'and a line', r);
r = reader(['sync']);
check(r.result === 'ok', 'sync', r);
r = await browser.req(`/api/books/${bookId}`);
const siteMark = r.data.mark || r.data.book?.mark;
check(siteMark && siteMark.rating === 4 && siteMark.line === 'Перечитать зимой', 'the site shows them', siteMark);
r = await browser.req(`/api/books/${bookId}/mark`, { method: 'POST', json: { rating: 5 } });
check(r.status === 200, 'the rating is changed on the site', r.data);
r = reader(['sync']);
r = reader(['mark', BOOK]);
check(r.rating === 5 && r.line === 'Перечитать зимой', 'the reader takes the newer rating, the line stays', r);
r = reader(['rate', NOTES, 'Заметки', '', 3]);
check(r.rating === 3, 'a TXT can be rated too', r);
r = reader(['books']);
const anna = r.books.find((b) => b.title === 'Анна Каренина');
check(r.books.length === 3 && r.books[0].title === 'Заметки' && r.books[0].rating === 3 && r.books[0].percent === 50 &&
  anna && anna.author === 'Лев Толстой' && anna.rating === 5 && anna.line === 'Перечитать зимой',
  'the list of books read with the card, the last read first, with their marks', r.books);
r = reader(['rate', BOOK, 'Анна Каренина', 'Лев Толстой', 0]);
reader(['sync']);
r = await browser.req(`/api/books/${bookId}`);
check((r.data.mark || r.data.book?.mark).rating === null, 'a rating can be taken away', r.data.mark);

// ------------------------------------------------------------------ the card's library
title("the card's library");
const kindle = new Kindle();
r = await kindle.req('/api/pair/start', { method: 'POST', json: { kind: 'kindle', hw: 'host-test-kindle-' + randomBytes(4).toString('hex'), model: 'Kindle' } });
const kindleCode = r.data;
r = await browser.req('/api/pair/claim', { method: 'POST', json: { code: kindleCode.code, mode: 'existing' } });
check(r.status === 200, 'a Kindle joins the card', r.data);
await kindle.req('/api/pair/poll', { method: 'POST', json: { poll: kindleCode.poll } });
r = await browser.req('/api/account');
const kindleId = r.data.devices.find((d) => d.kind === 'kindle').id;
const shelfBooks = [];
for (const [name, bookTitle, authors] of [['Гоголь - Нос.epub', 'Нос', 'Николай Гоголь'], ['Лесков - Левша.txt', 'Левша', 'Николай Лесков'], ['Скан.pdf', 'Скан', '']]) {
  const bytes = randomBytes(90000);
  r = await browser.req('/api/upload/start', { method: 'POST', json: { name, size: bytes.length, title: bookTitle, authors, shelf: 'Проза', targets: [kindleId] } });
  const id = r.data.id;
  const size = r.data.part_size || bytes.length;
  for (let n = 0; n < r.data.parts; n++) await browser.req(`/api/upload/${id}/part/${n}`, { method: 'PUT', body: bytes.subarray(n * size, Math.min(bytes.length, (n + 1) * size)) });
  r = await browser.req(`/api/upload/${id}/finish`, { method: 'POST', json: {} });
  shelfBooks.push({ id, name, bytes });
}
r = reader(['sync']);
check(r.books === 0, 'books sent to the Kindle do not come by themselves', r);
r = reader(['library']);
check(r.result === 'ok' && r.books.length === 2 && r.next === '', 'the library lists what this reader can open and does not have', r);
const nose = r.books.find((b) => b.title === 'Нос');
check(nose && nose.authors === 'Николай Гоголь' && nose.shelf === 'Проза' && nose.size === 90000, 'with titles, authors and shelves', nose);
r = reader(['fetch', nose.id, nose.name, nose.title, nose.authors, nose.shelf, nose.size, nose.parts]);
check(r.result === 'ok' && r.path === '/Polka/Проза/Гоголь - Нос.epub', 'a book is downloaded on request', r);
check(readFileSync(join(sd, r.path)).equals(shelfBooks[0].bytes), 'the file is whole');
r = reader(['library']);
check(r.books.length === 1 && r.books[0].title === 'Левша', 'it leaves the list', r);
now += 60;
reader(['read', '/Polka/Проза/Гоголь - Нос.epub', 'Нос', 'Николай Гоголь', 120, 0, 30, 2, 5, 10]);
r = reader(['sync']);
check(r.sessions === 1, 'and is read with the card', r);

// ------------------------------------------------------------------ a book from the site
title('a book from the site');
const file = randomBytes(300000);
r = await browser.req('/api/upload/start', { method: 'POST', json: { name: 'Чехов - Степь.epub', size: file.length, title: 'Степь', authors: 'Антон Чехов', shelf: 'Проза', targets: [me.id] } });
check(r.status === 200, 'upload started', r.data);
const up = r.data.id;
const parts = r.data.parts;
const partSize = r.data.part_size || Math.ceil(file.length / parts);
for (let n = 0; n < parts; n++) {
  const pr = await browser.req(`/api/upload/${up}/part/${n}`, { method: 'PUT', body: file.subarray(n * partSize, Math.min(file.length, (n + 1) * partSize)) });
  if (pr.status !== 200) check(false, `part ${n}`, pr.data);
}
r = await browser.req(`/api/upload/${up}/finish`, { method: 'POST', json: {} });
check(r.status === 200, 'upload finished', r.data);
r = reader(['sync']);
check(r.result === 'ok' && r.books === 1 && /новая книга/.test(r.last), 'the reader downloads it', r);
const saved = join(sd, 'Polka/Проза/Чехов - Степь.epub');
check(existsSync(saved) && readFileSync(saved).equals(file), 'the file is whole, on its shelf', existsSync(saved) ? readdirSync(dirname(saved)) : 'missing');
check(!existsSync(join(sd, 'Polka/.incoming')), 'nothing is left half-downloaded');
r = await browser.req('/api/books');
check(!(r.data.pending || []).some((x) => x.title === 'Степь'), 'the site knows it arrived', r.data.pending);
r = reader(['sync']);
check(r.books === 0, 'it is not downloaded twice', r);

// ------------------------------------------------------------------ sync on the way to sleep
title('sync before sleep');
now += 60;
r = reader(['sleep-sync'], { POLKA_WIFI: 'off' });
check(r.synced === false, 'nothing read: the reader just sleeps', r);
reader(['read', BOOK, 'Анна Каренина', 'Лев Толстой', 90, 41, 42, 7, 600, 1000]);
r = reader(['sleep-sync'], { POLKA_WIFI: 'off' });
check(r.synced === true && r.wifi_after === 'off' && r.pending === 0, 'after reading: Wi-Fi on, sync, Wi-Fi off', r);
reader(['set', 'auto', 'off']);
now += 60;
reader(['read', BOOK, 'Анна Каренина', 'Лев Толстой', 90, 42, 43, 7, 700, 1000]);
r = reader(['sleep-sync'], { POLKA_WIFI: 'off' });
check(r.synced === false && r.pending === 1, 'turned off: the reading waits', r);
reader(['set', 'auto', 'on']);

// ------------------------------------------------------------------ a long list of books goes in parts
title('many books on the card');
mkdirSync(join(sd, 'Много'), { recursive: true });
for (let i = 0; i < 270; i++) writeFileSync(join(sd, `Много/Книга ${String(i).padStart(3, '0')}.epub`), randomBytes(1500));
r = reader(['sync']);
check(r.result === 'ok', 'the first 200 new books are looked at', r);
r = reader(['sync']);
check(r.result === 'ok', 'the rest at the next sync; the list goes in two parts', r);
const farId = reader(['id', '/Много/Книга 265.epub']).id;
now += 120;
r = await phone.req('/api/device/sync', { method: 'POST', json: { positions: [{ id: farId, t: now, percent: 0.8, spine: 8, frac: 0.1 }] } });
now += 60;
r = reader(['sync']);
check(r.places === 1, 'a book from the second part of the list gets its place', r);
r = reader(['open', '/Много/Книга 265.epub']);
check(r.taken === true && r.spine === 8, 'and opens there', r);
r = reader(['books']);
check(r.books.length >= 2 && r.books.length < 10 && !r.books.some((b) => b.path === '/Много/Книга 000.epub'), 'books nobody read are not in «Оценить книгу»', r.books.length);
now += 60;
reader(['read', BOOK, 'Анна Каренина', 'Лев Толстой', 90, 63, 64, 6, 30, 100]);

// ------------------------------------------------------------------ removed on the site
title('removed on the site');
r = await browser.req(`/api/account/devices/${me.id}`, { method: 'DELETE' });
check(r.status === 200, 'the reader is removed on the site', r.data);
r = reader(['sync']);
check(r.result === 'unauthorized' && /Подключите/.test(r.error), 'the reader says so', r);
r = reader(['status']);
check(r.paired === false && r.pending === 1, 'the key is gone, the unsent reading is kept', r);
r = reader(['unlink']);
check(r.paired === false && reader(['status']).pending === 0, 'unlinking forgets the card', r);

finish();
