"""Coordinate cooperative agents across linked Git worktrees."""

import argparse
from contextlib import closing
import json
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
from uuid import uuid4


class ClaimConflict(Exception):
    """A requested resource is held or has changed ownership."""


def agent_id(value):
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,39}-[0-9a-f]{32}", value):
        raise argparse.ArgumentTypeError("Use an ID returned by new-id.")
    return value


def nonempty(value):
    value = value.strip()
    if not value:
        raise argparse.ArgumentTypeError("Enter a nonempty message or reason.")
    return value


def resource_key(value):
    kind, _, name = value.partition(":")
    if kind == "worktree" and name:
        return f"worktree:{os.path.normcase(str(Path(name).resolve()))}"
    if kind in {"branch", "hardware", "shared"} and name and not any(
        character.isspace() for character in name
    ):
        if kind == "branch" and name.casefold().startswith(("refs/", "origin/")):
            raise argparse.ArgumentTypeError("Use the short local branch name.")
        return f"{kind}:{name.casefold()}"
    raise argparse.ArgumentTypeError("Use branch:NAME, worktree:PATH, hardware:NAME, or shared:NAME.")


def database_path():
    result = subprocess.run(
        ["git", "rev-parse", "--path-format=absolute", "--git-common-dir"],
        capture_output=True,
        text=True,
        encoding="utf-8",
        check=False,
    )
    if result.returncode:
        raise ValueError(result.stderr.strip() or "Run from a Git working tree.")
    return Path(result.stdout.rstrip("\r\n")) / "player-piano-agent-coordination.sqlite3"


def initialize(db):
    db.execute(
        """CREATE TABLE IF NOT EXISTS claims (
            resource TEXT PRIMARY KEY,
            owner TEXT NOT NULL,
            claimed_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
        )"""
    )
    db.execute(
        """CREATE TABLE IF NOT EXISTS messages (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            sender TEXT NOT NULL,
            recipient TEXT,
            body TEXT NOT NULL,
            sent_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
        )"""
    )


def post(db, sender, recipient, body):
    message = db.execute(
        "INSERT INTO messages (sender, recipient, body) VALUES (?, ?, ?)",
        (sender, recipient, body),
    )
    return {"message_id": message.lastrowid}


def manage_claims(db, args):
    resources = sorted(set(args.resources))
    owners = {}
    for resource in resources:
        row = db.execute("SELECT owner FROM claims WHERE resource = ?", (resource,)).fetchone()
        owners[resource] = row["owner"] if row else None

    if args.command == "claim":
        conflicts = [
            f"{resource} is held by {owner}"
            for resource, owner in owners.items()
            if owner is not None and owner != args.agent
        ]
        if conflicts:
            raise ClaimConflict("; ".join(conflicts))
        db.executemany(
            "INSERT INTO claims (resource, owner) VALUES (?, ?) ON CONFLICT(resource) DO NOTHING",
            [(resource, args.agent) for resource in resources],
        )
        return {"claimed": resources}

    expected_owner = args.owner if args.command == "recover" else args.agent
    conflicts = [
        f"{resource} is held by {owner or 'nobody'} (expected {expected_owner})"
        for resource, owner in owners.items()
        if owner != expected_owner
    ]
    if conflicts:
        raise ClaimConflict("; ".join(conflicts))
    db.executemany("DELETE FROM claims WHERE resource = ?", [(resource,) for resource in resources])

    result = {"released": resources}
    if args.command == "recover":
        body = f"Recovered claims from {expected_owner} for {', '.join(resources)}. {args.reason}"
        result.update(post(db, args.agent, None, body))
    elif args.message:
        result.update(post(db, args.agent, args.to, args.message))
    return result


def execute(db, args):
    if args.command in {"claim", "release", "recover"}:
        return manage_claims(db, args)
    if args.command == "post":
        return post(db, args.agent, args.to, args.message)
    if args.command == "status":
        return [dict(row) for row in db.execute("SELECT * FROM claims ORDER BY resource")]

    rows = db.execute(
        """SELECT id, sender, recipient, body, sent_at
           FROM messages
           WHERE id > ? AND (recipient IS NULL OR recipient = ?)
           ORDER BY id""",
        (args.after, args.agent),
    )
    return [dict(row) for row in rows]


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("new-id", help="Generate an ID for one agent session.").add_argument("label")
    commands.add_parser("status", help="Show all current claims.")

    claim = commands.add_parser("claim", help="Claim all requested resources atomically.")
    release = commands.add_parser("release", help="Release owned resources and optionally post a handoff.")
    recover = commands.add_parser("recover", help="Clear abandoned claims after confirming the owner stopped.")
    for command in (claim, release, recover):
        command.add_argument("--agent", type=agent_id, required=True)
        command.add_argument("resources", nargs="+", type=resource_key)
    release.add_argument("--message", type=nonempty)
    release.add_argument("--to", type=agent_id)
    recover.add_argument("--owner", type=agent_id, required=True)
    recover.add_argument("--reason", type=nonempty, required=True)

    send = commands.add_parser("post", help="Send a direct message or broadcast to all agents.")
    send.add_argument("--agent", type=agent_id, required=True)
    send.add_argument("--to", type=agent_id)
    send.add_argument("message", type=nonempty)

    inbox = commands.add_parser("inbox", help="Read broadcasts and messages addressed to you.")
    inbox.add_argument("--agent", type=agent_id, required=True)
    inbox.add_argument("--after", type=int, default=0, help="Last processed message ID.")

    args = parser.parse_args()
    if args.command == "new-id" and not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,39}", args.label):
        parser.error("Use a label with 1–40 letters, digits, dots, underscores, or hyphens.")
    if args.command == "release" and args.to and args.message is None:
        parser.error("release --to requires --message.")
    if args.command == "inbox" and not 0 <= args.after <= (1 << 63) - 1:
        parser.error("Use a nonnegative SQLite message ID.")
    return args


def main():
    args = parse_args()
    if args.command == "new-id":
        print(f"{args.label}-{uuid4().hex}")
        return 0
    try:
        with closing(sqlite3.connect(database_path(), timeout=10)) as db, db:
            db.row_factory = sqlite3.Row
            db.execute("BEGIN IMMEDIATE")
            initialize(db)
            result = execute(db, args)
    except ClaimConflict as error:
        print(error, file=sys.stderr)
        return 3
    except (OSError, ValueError, sqlite3.Error) as error:
        print(error, file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
