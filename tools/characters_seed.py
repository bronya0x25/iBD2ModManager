#!/usr/bin/env python3
"""Seed a manager.db with character rows from a JSON file, for tools/ui_preview.sh --cache (the preview host has no
game, so this is the only way to see the Characters tab with data).

    tools/characters_seed.py <characters.json> <manager.db>

Accepts the legacy characters.json cache shape (keys "characters": rows with character_name / costume_name maps keyed
kr/en/jp/cn/tw, "dating": {dating_id: costume_id}, "version", "source") or a plain list of such rows; rows with
"table": false are skipped. A row may also carry "skin_of" and "skin_type" (a skin of that costume) or "art_of" (art
named by another id than its costume's, which it names). Replaces the rows of the tables the core writes (characters, character_dating) and sets
the meta keys the UI reads; other tables in <manager.db> are left alone.
"""
import json, sqlite3, sys, datetime

LANGS = ("en", "kr", "jp", "cn", "tw")
SCHEMA = (
    "CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS settings(key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS disabled_mods(rel TEXT PRIMARY KEY) WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS characters(id TEXT PRIMARY KEY, character_id INTEGER NOT NULL DEFAULT 0, grade INTEGER NOT NULL DEFAULT 0,"
    " element TEXT, standing INTEGER NOT NULL DEFAULT 0, cutscene INTEGER NOT NULL DEFAULT 0, icon TEXT, portrait TEXT,"
    " name_en TEXT, name_kr TEXT, name_jp TEXT, name_cn TEXT, name_tw TEXT, char_en TEXT, char_kr TEXT, char_jp TEXT, char_cn TEXT, char_tw TEXT,"
    " skin_of TEXT, skin_type INTEGER, art_of TEXT) WITHOUT ROWID;"
    "CREATE TABLE IF NOT EXISTS character_dating(dating_id INTEGER PRIMARY KEY, costume_id TEXT NOT NULL) WITHOUT ROWID;")


def text(v):
    v = (v or "").strip() if isinstance(v, str) else ""
    return v or None


def main(src, dbp):
    d = json.load(open(src, encoding="utf-8"))
    rows = d.get("characters", d) if isinstance(d, dict) else d
    dating = d.get("dating", {}) if isinstance(d, dict) else {}
    db = sqlite3.connect(dbp)
    db.executescript(SCHEMA)
    have = {r[1] for r in db.execute("PRAGMA table_info(characters)")}   # a table made by an older build or seed
    for col, kind in (("skin_of", "TEXT"), ("skin_type", "INTEGER"), ("art_of", "TEXT")):
        if col not in have:
            db.execute("ALTER TABLE characters ADD COLUMN %s %s" % (col, kind))
    db.execute("DELETE FROM characters"); db.execute("DELETE FROM character_dating")
    n = skipped = 0
    for r in rows:
        if not isinstance(r, dict) or not r.get("id"):
            continue
        if r.get("table", True) is False:
            skipped += 1
            continue
        cid = r["id"] if isinstance(r["id"], str) else "%06d" % int(r["id"])
        cn, chn = r.get("costume_name") or {}, r.get("character_name") or {}
        skin = text(r.get("skin_of"))
        db.execute("INSERT OR REPLACE INTO characters(id,character_id,grade,element,standing,cutscene,icon,portrait,"
                   "name_en,name_kr,name_jp,name_cn,name_tw,char_en,char_kr,char_jp,char_cn,char_tw,skin_of,skin_type,art_of)"
                   " VALUES(" + ",".join("?" * 21) + ")", (
            cid, int(r.get("character_id") or 0), int(r.get("grade") or 0), text(r.get("element")),
            1 if r.get("standing") else 0, 1 if r.get("cutscene") else 0, text(r.get("icon")), text(r.get("portrait")),
            *[text(cn.get(l)) or (text(r.get("costume")) if l == "en" else None) for l in LANGS],
            *[text(chn.get(l)) or (text(r.get("character")) if l == "en" else None) for l in LANGS],
            skin, int(r["skin_type"]) if skin and r.get("skin_type") is not None else None, text(r.get("art_of"))))
        n += 1
    for k, v in (dating or {}).items():
        db.execute("INSERT OR REPLACE INTO character_dating VALUES(?, ?)", (int(k), str(v)))
    src_info = d.get("source", {}) if isinstance(d, dict) else {}
    label = d.get("version") if isinstance(d, dict) else None
    meta = {"characters_label": label or "seeded from %s" % src,
            "characters_source": "seed|%s" % src,
            "characters_built": src_info.get("built") or datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "characters_language": str(src_info.get("game_language", 0) or 0),
            "characters_skipped": str(skipped)}
    for k, v in meta.items():
        db.execute("INSERT INTO meta(key,value) VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value", (k, v))
    db.commit(); db.close()
    print("characters_seed: %d costume(s), %d dating row(s), %d skipped -> %s" % (n, len(dating or {}), skipped, dbp))


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print(__doc__); sys.exit(2)
    main(sys.argv[1], sys.argv[2])
