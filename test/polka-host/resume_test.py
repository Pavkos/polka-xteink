#!/usr/bin/env python3
"""Offline regressions for the card's position protocol (after ./build.sh)."""
import json
import os
import subprocess
import tempfile
from pathlib import Path

exe = Path(__file__).resolve().parent / "out" / "polka-host"
stamp = 1794637586
book = "/Books/Тест.epub"

with tempfile.TemporaryDirectory() as root:
    sd = Path(root)
    db = sd / ".system/polka"
    db.mkdir(parents=True)
    (db / "config.json").write_text(json.dumps({"token": "offline-test", "card": 1, "places_waiting": False}))
    local = sd / book.lstrip("/")
    local.parent.mkdir()
    local.write_bytes(bytes(range(256)) * 32)
    env = dict(os.environ, POLKA_SD=root, POLKA_WIFI="off", POLKA_NOW=str(stamp))

    def host(*args):
        return json.loads(subprocess.check_output([str(exe), *args], env=env))

    book_id = host("id", book)["id"]
    assert len(book_id) == 32

    def entry(data, key=book_id):
        (db / "books.json").write_text(json.dumps({key: {"p": book, **data}}))

    def saved():
        return json.loads((db / "books.json").read_bytes())[book_id]

    pending = {"t": stamp, "pc": 0.55, "pp": 0.55, "ps": 5, "pf": 0.65}
    entry(pending)
    for _ in range(2):
        result = host("open", book, "preview")
        assert result["taken"] and result["spine"] == 5 and "pp" in saved()
    assert host("open", book)["taken"] and "pp" not in saved()
    assert not host("open", book)["taken"]

    entry({"recent_at": stamp, "recent_pc": 0.8154})
    result = host("open", book, "preview")
    assert result["taken"] and result["spine"] == 8 and 0.14 < result["frac"] < 0.16
    assert host("open", book)["taken"] and not host("open", book)["taken"]

    entry({"t": stamp, "pc": 0.52, "sp": 5, "fr": 0.65, "from": "xteink"})
    assert host("open", book)["spine"] == 5

    entry({**pending, "p": "/old-path", "ps": 22})
    assert host("open", book)["spine"] == 5  # old path, invalid chapter: available file + whole percent

    entry({"recent_at": stamp, "pc": 0})
    assert not host("open", book)["taken"]

    entry(pending, "0" * 32)
    assert not host("open", book)["taken"]

    entry(pending)
    assert not host("open", book, "local", str(stamp + 60))["taken"]
    assert host("open", book, "local", str(stamp - 60))["taken"]

    entry({"recent_at": stamp, "recent_pc": 0.81})
    assert not host("open", book, "local", "0")["taken"]  # undated but non-initial local bookmark
    assert not host("open", book, "local", str(stamp + 60))["taken"]

    entry(pending)
    assert 0.54 < host("open-flat", book, "preview")["percent"] < 0.56 and "pp" in saved()
    assert host("open-flat", book)["percent"] > 0 and "pp" not in saved()

    entry(pending)
    local.write_bytes(b"another edition at the same path")
    assert not host("open", book)["taken"] and "pp" in saved()
print("Offline resume checks passed.")
