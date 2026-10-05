"""SQLite durable inbox (RT-12). Survives bridge restarts.

Tables
  messages   every thread line (agent->user and the operator->agent)
  approvals  yes/no decisions the operator can make; single-use
  reads      per-agent last-read message id (drives unread badges)
"""
from __future__ import annotations

import secrets
import sqlite3
import threading
import time
from typing import Any

SCHEMA = """
PRAGMA journal_mode=WAL;
CREATE TABLE IF NOT EXISTS messages (
  id          INTEGER PRIMARY KEY AUTOINCREMENT,
  agent       TEXT NOT NULL,
  direction   TEXT NOT NULL CHECK (direction IN ('agent','user')),
  kind        TEXT NOT NULL CHECK (kind IN ('message','question','approval','reply','info','error')),
  text        TEXT NOT NULL,
  needs_you   INTEGER NOT NULL DEFAULT 0,
  approval_id TEXT,
  dedupe_key  TEXT,
  dismissed   INTEGER NOT NULL DEFAULT 0,
  created     REAL NOT NULL
);
CREATE INDEX IF NOT EXISTS ix_messages_agent ON messages(agent, id);
CREATE TABLE IF NOT EXISTS approvals (
  id            TEXT PRIMARY KEY,
  agent         TEXT NOT NULL,
  message_id    INTEGER NOT NULL,
  upstream_ref  TEXT,
  risk          TEXT NOT NULL CHECK (risk IN ('low','high')),
  status        TEXT NOT NULL CHECK (status IN ('pending','yes','no','expired')),
  note          TEXT,
  forwarded     TEXT NOT NULL DEFAULT 'no',
  created       REAL NOT NULL,
  decided       REAL,
  expires       REAL
);
CREATE TABLE IF NOT EXISTS reads (
  agent        TEXT PRIMARY KEY,
  last_read_id INTEGER NOT NULL DEFAULT 0
);
"""


class Store:
    def __init__(self, path: str):
        self.path = path
        self._lock = threading.Lock()
        self._db = sqlite3.connect(path, check_same_thread=False, isolation_level=None)
        self._db.row_factory = sqlite3.Row
        self._db.executescript(SCHEMA)

    def close(self) -> None:
        with self._lock:
            self._db.close()

    def _q(self, sql: str, args: tuple = ()) -> list[sqlite3.Row]:
        with self._lock:
            return self._db.execute(sql, args).fetchall()

    def _x(self, sql: str, args: tuple = ()) -> int:
        with self._lock:
            cur = self._db.execute(sql, args)
            return cur.lastrowid

    # ---- messages -------------------------------------------------------
    def add_message(self, agent: str, direction: str, kind: str, text: str,
                    needs_you: bool = False, approval_id: str | None = None,
                    dedupe_key: str | None = None) -> int:
        return self._x(
            "INSERT INTO messages(agent,direction,kind,text,needs_you,approval_id,dedupe_key,created)"
            " VALUES (?,?,?,?,?,?,?,?)",
            (agent, direction, kind, text, int(needs_you), approval_id, dedupe_key, time.time()))

    def find_recent_dedupe(self, agent: str, dedupe_key: str, window_s: float = 600) -> sqlite3.Row | None:
        rows = self._q(
            "SELECT * FROM messages WHERE agent=? AND dedupe_key=? AND created>? AND dismissed=0"
            " ORDER BY id DESC LIMIT 1", (agent, dedupe_key, time.time() - window_s))
        return rows[0] if rows else None

    def get_message(self, mid: int) -> sqlite3.Row | None:
        rows = self._q("SELECT * FROM messages WHERE id=?", (mid,))
        return rows[0] if rows else None

    def inbox(self, since: int, limit: int = 20) -> list[sqlite3.Row]:
        return self._q(
            "SELECT * FROM messages WHERE direction='agent' AND id>? AND dismissed=0 ORDER BY id ASC LIMIT ?",
            (since, limit))

    def max_id(self) -> int:
        return int(self._q("SELECT COALESCE(MAX(id),0) AS m FROM messages")[0]["m"])

    def thread(self, agent: str, limit: int = 20) -> list[sqlite3.Row]:
        rows = self._q("SELECT * FROM messages WHERE agent=? ORDER BY id DESC LIMIT ?", (agent, limit))
        return list(reversed(rows))

    def dismiss(self, mid: int) -> bool:
        with self._lock:
            cur = self._db.execute("UPDATE messages SET dismissed=1, needs_you=0 WHERE id=?", (mid,))
            return cur.rowcount > 0

    # ---- reads / badges -------------------------------------------------
    def mark_read(self, agent: str) -> None:
        with self._lock:
            m = self._db.execute(
                "SELECT COALESCE(MAX(id),0) FROM messages WHERE agent=?", (agent,)).fetchone()[0]
            self._db.execute(
                "INSERT INTO reads(agent,last_read_id) VALUES(?,?) ON CONFLICT(agent)"
                " DO UPDATE SET last_read_id=MAX(last_read_id, excluded.last_read_id)", (agent, m))
            # plain messages stop nagging once read; open approvals keep needs_you
            self._db.execute(
                "UPDATE messages SET needs_you=0 WHERE agent=? AND id<=? AND (approval_id IS NULL OR"
                " approval_id NOT IN (SELECT id FROM approvals WHERE status='pending'))", (agent, m))

    def counts(self) -> dict[str, dict[str, int]]:
        rows = self._q(
            "SELECT m.agent AS agent,"
            " SUM(CASE WHEN m.direction='agent' AND m.dismissed=0 AND m.id>COALESCE(r.last_read_id,0) THEN 1 ELSE 0 END) AS unread,"
            " SUM(CASE WHEN m.needs_you=1 AND m.dismissed=0 THEN 1 ELSE 0 END) AS needs_you"
            " FROM messages m LEFT JOIN reads r ON r.agent=m.agent GROUP BY m.agent")
        return {r["agent"]: {"unread": int(r["unread"] or 0), "needs_you": int(r["needs_you"] or 0)} for r in rows}

    # ---- approvals ------------------------------------------------------
    def add_approval(self, agent: str, message_id: int, risk: str,
                     upstream_ref: str | None, ttl_s: float | None) -> str:
        aid = "ap_" + secrets.token_urlsafe(12)
        now = time.time()
        self._x(
            "INSERT INTO approvals(id,agent,message_id,upstream_ref,risk,status,created,expires)"
            " VALUES (?,?,?,?,?,'pending',?,?)",
            (aid, agent, message_id, upstream_ref, risk, now, (now + ttl_s) if ttl_s else None))
        with self._lock:
            self._db.execute("UPDATE messages SET approval_id=? WHERE id=?", (aid, message_id))
        return aid

    def get_approval(self, aid: str) -> sqlite3.Row | None:
        rows = self._q("SELECT * FROM approvals WHERE id=?", (aid,))
        return rows[0] if rows else None

    def pending_approval_for(self, agent: str) -> sqlite3.Row | None:
        self.expire_approvals()
        rows = self._q("SELECT * FROM approvals WHERE agent=? AND status='pending' ORDER BY created DESC LIMIT 1",
                       (agent,))
        return rows[0] if rows else None

    def expire_approvals(self) -> None:
        with self._lock:
            self._db.execute("UPDATE approvals SET status='expired' WHERE status='pending' AND expires IS NOT NULL"
                             " AND expires<?", (time.time(),))

    def decide(self, aid: str, decision: str, note: str | None) -> bool:
        """Atomically move pending -> yes/no. False if already decided/expired (single use)."""
        self.expire_approvals()
        with self._lock:
            cur = self._db.execute(
                "UPDATE approvals SET status=?, note=?, decided=? WHERE id=? AND status='pending'",
                (decision, note, time.time(), aid))
            if cur.rowcount:
                self._db.execute("UPDATE messages SET needs_you=0 WHERE approval_id=?", (aid,))
            return cur.rowcount > 0

    def set_forwarded(self, aid: str, state: str) -> None:
        self._x("UPDATE approvals SET forwarded=? WHERE id=?", (state, aid))


def row_to_dict(row: sqlite3.Row | None) -> dict[str, Any] | None:
    return dict(row) if row is not None else None
