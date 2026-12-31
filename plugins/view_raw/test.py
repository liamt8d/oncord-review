# SPDX-License-Identifier: GPL-3.0-or-later
"""ViewRaw: the menu entries put raw data on the clipboard, without private fields."""

import json
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "tests"))
from parity_common import P, menu, sent, set_setting, turn_on

import local_only


def test_view_raw():
    N, got = "ViewRaw", []
    vr = P[N]
    turn_on(N)
    vr.copy_text = lambda t: got.append(json.loads(t)) or True
    data = {
        "/users/7/profile": {"user": {"id": "7", "email": "a@b.c"}, "badges": []},
        "/guilds/5": {"id": "5", "name": "Home"},
        "/guilds/5/roles": [{"id": "8", "name": "Mod"}],
    }
    vr.api = lambda method, path, *a, **k: (200, data[path]) if path in data else (404, None)
    vr.fetch_message = (
        lambda cid, mid: ({"id": mid, "channel_id": cid, "content": "hé"}, None)
        if mid == "22"
        else (None, "No such message.")
    )

    done = "Copied the raw data."
    assert menu("message", N, "copy", "11", "22") == done and got[-1] == {
        "id": "22",
        "channel_id": "11",
        "content": "hé",
    }
    assert menu("user", N, "copy", "7", "5") == done and got[-1] == {"user": {"id": "7"}, "badges": []}, got[-1]
    assert menu("server", N, "copy", "5") == done and got[-1]["name"] == "Home"
    assert menu("role", N, "copy", "8", "5") == done and got[-1] == {"id": "8", "name": "Mod"}
    data["/users/7/profile"]["user"]["token"] = "secret"
    set_setting(N, "stripSensitiveData", False)
    set_setting(N, "sortKeys", False)
    menu("user", N, "copy", "7", "5")
    assert got[-1]["user"] == {"id": "7", "email": "a@b.c"}, got[-1]
    assert list(got[-1]) == ["user", "badges"], got[-1]
    set_setting(N, "stripSensitiveData", True)
    set_setting(N, "sortKeys", True)
    n = len(got)
    assert menu("message", N, "copy", "11", "99") == "No such message."
    assert menu("role", N, "copy", "9", "5") == "No such role."
    assert menu("server", N, "copy", "6") == "Discord said 404." and len(got) == n
    sent.clear()
    vr.oncord_native.plugin_active = lambda name: False
    assert menu("button", N, "view", "11", "22") is None
    event, msg = sent[0]
    names = [a["filename"] for a in msg["attachments"]]
    assert event == "MESSAGE_CREATE" and msg["channel_id"] == "11" and names == ["content.txt", "message-22.json"]
    raw = local_only.file_answer(msg["attachments"][1]["url"].split(".com", 1)[1]).content
    assert json.loads(raw)["content"] == "hé"

    written, notices, copied = [], [], []
    vr.oncord_native.plugin_active = lambda name: name == "view-raw"
    vr.write_atomic = lambda path, text: written.append((path.name, text))
    vr.notify = lambda text: notices.append(text)
    vr.copy_text = lambda text: copied.append(text) or True
    sent.clear()
    assert menu("button", N, "view", "11", "22") is None
    assert not sent and written and written[0][0] == "native-view-raw.txt"
    modal = written[0][1]
    assert modal.startswith("open\t") and "\nbutton\tCopy Raw JSON\tcopy-json\n" in modal
    assert "\nbutton\tCopy Content\tcopy-content\n" in modal and "\nbutton\tCopy ID\tcopy-id\n" in modal
    assert "\nsection\tCONTENT\nline\thé\nsection\tRAW JSON\n" in modal
    vr.on_command("copy-json")
    vr.on_command("copy-content")
    vr.on_command("copy-id")
    assert json.loads(copied[0])["content"] == "hé" and copied[1] == "hé" and copied[2] == "22"
    assert notices == ["Copied the raw data.", "Copied the message content.", "Copied ID: 22"]

    # Paragraph longer than 240 chars is preserved intact (no truncation in feed)
    long_para = "a" * 320 + "\u2028b\u0085c"
    vr.fetch_message = lambda cid, mid: ({"id": mid, "channel_id": cid, "content": long_para}, None)
    written.clear()
    assert menu("button", N, "view", "11", "33") is None
    modal_long = written[0][1]
    assert f"\nsection\tCONTENT\nline\t{long_para}\nsection\tRAW JSON\n" in modal_long

    # Huge content leaves room for RAW JSON section, preview line, and truncation notices within MAX_LINES
    many_lines = "\n".join(f"row {i}" for i in range(350))
    vr.fetch_message = lambda cid, mid: ({"id": mid, "channel_id": cid, "content": many_lines}, None)
    written.clear()
    assert menu("button", N, "view", "11", "44") is None
    body_records = [ln for ln in written[0][1].splitlines() if ln.startswith(("section\t", "line\t"))]
    assert len(body_records) <= vr.MAX_LINES
    assert "section\tRAW JSON" in body_records
    assert any("use Copy Content for all" in ln for ln in body_records)
    assert any("use Copy Raw JSON for all" in ln for ln in body_records)

    # Failed write_atomic leaves _LAST unchanged
    prev = dict(vr._LAST)

    def fail_write(_path, _text):
        raise OSError("disk full")

    vr.write_atomic = fail_write
    vr.fetch_message = lambda cid, mid: ({"id": mid, "channel_id": cid, "content": "new"}, None)
    sent.clear()
    assert menu("button", N, "view", "11", "55") is None
    assert sent and vr._LAST == prev

    vr.copy_text = lambda t: False
    assert menu("server", N, "copy", "5") == "Couldn't reach the clipboard."
    print("ViewRaw ok")


if __name__ == "__main__":
    test_view_raw()
