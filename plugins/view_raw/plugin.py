# SPDX-License-Identifier: GPL-3.0-or-later
# Parts are based on Vencord's ViewRaw (index.tsx), GPL-3.0-or-later,
# Copyright (c) 2022 Vendicated and contributors.
# Other parts are based on phoecord's view_raw.rs, GPL-3.0-or-later,
# Copyright (C) 2026 Cheterin Group. Changed for oncord, December 2026.
"""A button on messages that shows their raw data, as a text file on a message that only this PC has, and "Copy Raw
Data" in menus. Private fields (SENSITIVE) are left out, unless a setting says otherwise."""

import json
import re
import threading
import time

import host
import oncord_native
import paths
from files import write_atomic
from oncord_api import (
    api,
    copy_text,
    define_settings,
    fetch_message,
    local_file,
    local_message,
    message_button,
    message_menu,
    notify,
    role_menu,
    send_event,
    server_menu,
    user_menu,
)
from texts import one_line

NAME = "ViewRaw"
DESCRIPTION = "Shows the raw data of messages, and copies that of people, servers and roles"
LABEL = "Copy Raw Data"
CATEGORY = "Developer"
HOW = None
NATIVE = True
PARTLY_NATIVE = True
RESTART_NEEDED = False

FILE = "native-view-raw.txt"
MAX_LINES = 300  # as in native.c
_LOCK = threading.Lock()
_LAST = {"json": "", "content": "", "id": ""}

SETTINGS = define_settings(
    NAME,
    {
        "sortKeys": {
            "type": "bool",
            "label": "Sort by name",
            "description": "Puts the fields in alphabetical order",
            "default": True,
        },
        "stripSensitiveData": {
            "type": "bool",
            "label": "Leave out private data",
            "description": "Leaves out things like your email address and phone number",
            "default": True,
        },
    },
)

SENSITIVE = (
    "email",
    "phone",
    "personal_connection_id",
    "fingerprint",
    "token",
    "mfa_enabled",
    "verified",
    "purchased_flags",
    "premium_usage_flags",
    "nsfw_allowed",
    "authenticator_types",
)
NEVER = ("token", "fingerprint")  # whoever has them has your account


def strip(node, fields):
    if isinstance(node, dict):
        return {k: strip(v, fields) for k, v in node.items() if k not in fields}
    if isinstance(node, list):
        return [strip(v, fields) for v in node]
    return node


def get(path):
    status, data = api("GET", path)
    if status != 200:
        return None, "Discord said {}.".format(status or "nothing")
    return data, None


def pretty(data):
    store = SETTINGS.store
    data = strip(data, SENSITIVE if store.stripSensitiveData else NEVER)
    return json.dumps(data, indent=4, sort_keys=store.sortKeys, ensure_ascii=False)


def _line(kind, *parts):
    return "\t".join([kind, *(str(p or "").replace("\r", " ").replace("\n", " ").replace("\t", "    ") for p in parts)]) + "\n"


def _size_label(text):
    size = len(text.encode("utf-8"))
    return f"{size / 1024:.1f} KB" if size >= 1024 else f"{size} B"


def _physical_lines(text):
    return re.split(r"\r\n|\r|\n", text)


def _open_modal(title, sub, raw, content="", item_id=""):
    if not oncord_native.plugin_active("view-raw"):
        return False
    lines = [_line("open", time.time_ns(), one_line(title), one_line(sub))]
    lines.append(_line("button", "Copy Raw JSON", "copy-json"))
    if content:
        lines.append(_line("button", "Copy Content", "copy-content"))
    if item_id:
        lines.append(_line("button", "Copy ID", "copy-id"))

    json_lines = _physical_lines(raw)
    body = []
    if content:
        content_lines = _physical_lines(content) or [content]
        # Keep room for CONTENT header, RAW JSON header, a JSON line preview, and its notice if truncated.
        reserve_json = 1 + (1 if len(json_lines) > 1 else 0)
        max_content = MAX_LINES - 2 - reserve_json
        content_truncated = len(content_lines) > max_content
        shown_content = max(1, max_content - 1) if content_truncated else len(content_lines)
        body.append(_line("section", "CONTENT"))
        body.extend(_line("line", row) for row in content_lines[:shown_content])
        if content_truncated:
            body.append(
                _line("line", f"... (showing first {shown_content} of {len(content_lines)} lines — use Copy Content for all)")
            )
    body.append(_line("section", "RAW JSON"))
    room = MAX_LINES - len(body)
    truncated = len(json_lines) > room
    shown_json = max(1, room - 1) if truncated else len(json_lines)
    body.extend(_line("line", row) for row in json_lines[:shown_json])
    if truncated:
        body.append(_line("line", f"... (showing first {shown_json} of {len(json_lines)} lines — use Copy Raw JSON for all)"))
    lines.extend(body)
    payload = "".join(lines)
    with _LOCK:
        try:
            write_atomic(paths.config_dir() / FILE, payload)
        except OSError as e:
            host.log_line(f"couldn't write {FILE}: {e}")
            return False
        _LAST["json"] = raw
        _LAST["content"] = content
        _LAST["id"] = str(item_id or "")
    return True


def on_command(args):
    cmd = (args or "").strip()
    with _LOCK:
        if cmd == "copy-json":
            text, ok = _LAST["json"], "Copied the raw data."
        elif cmd == "copy-content":
            text, ok = _LAST["content"], "Copied the message content."
        elif cmd == "copy-id":
            text, ok = _LAST["id"], f"Copied ID: {_LAST['id']}"
        else:
            return
    if not text:
        return
    notify(ok if copy_text(text) else "Couldn't reach the clipboard.")


def view(cid, mid):
    data, problem = fetch_message(cid, mid)
    if problem:
        return problem
    raw = pretty(data)
    content = str(data.get("content") or "")
    sub = f"message {mid} · {len(_physical_lines(raw))} lines · {_size_label(raw)}"
    if _open_modal("Raw Message Data", sub, raw, content=content, item_id=mid):
        return None
    msg = local_message(cid, "The raw data of a message. Only you see this.")
    if content:
        local_file(msg, "content.txt", content)
    local_file(msg, f"message-{mid}.json", raw)
    send_event("MESSAGE_CREATE", msg)
    return None


def copied(data, problem):
    if problem:
        return problem
    return "Copied the raw data." if copy_text(pretty(data)) else "Couldn't reach the clipboard."


def copy_role(gid, role_id):
    if not gid:
        return "oncord hasn't seen which server that role is in."
    data, problem = get(f"/guilds/{gid}/roles")
    role = next((r for r in data or [] if isinstance(r, dict) and r.get("id") == role_id), None)
    return copied(role, problem or (None if role else "No such role."))


message_button(NAME, "view", "View Raw", view, icon="AngleBrackets")
message_menu(NAME, "copy", "Copy Raw Data", lambda cid, mid: copied(*fetch_message(cid, mid)), icon="Copy")
user_menu(NAME, "copy", "Copy Raw Data", lambda uid, gid: copied(*get(f"/users/{uid}/profile")))
server_menu(NAME, "copy", "Copy Raw Data", lambda gid: copied(*get(f"/guilds/{gid}")))
role_menu(NAME, "copy", "Copy Raw Data", copy_role)
