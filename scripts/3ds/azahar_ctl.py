#!/usr/bin/env python3
"""Drives an Azahar window that a test script started, through the accessibility bus (AT-SPI).

Azahar joins a multiplayer room (the only way it emulates local wireless) from its GUI only:
Multiplayer > Direct Connect to Room. Qt exposes its widgets over AT-SPI when the app runs with
QT_LINUX_ACCESSIBILITY_ALWAYS_ON=1, so this presses the menu items and fills the dialog without
keyboard / mouse injection (works on Wayland, needs no focus, touches no other window).

  azahar_ctl.py apps                         a11y ids of the running Azahar instances, one per line
  azahar_ctl.py new <known ids...>           waits for an Azahar instance not in the list, prints its id
  azahar_ctl.py join <id> <nick> <ip> <port> Direct Connect to a room, waits until connected
  azahar_ctl.py menu <id> <item>             presses a menu item ("Pause", "Leave Room", "Capture Screenshot")
  azahar_ctl.py confirm <id>                 presses OK / Yes in the message box an action opened
  azahar_ctl.py room <id>                    the status bar's room text

The id is the process id the accessibility bus reports (the instance's D-Bus proxy under flatpak):
use only ids of instances this test started (`new`).
"""
import sys
import time

import pyatspi


def apps():
    out = {}
    for a in pyatspi.Registry.getDesktop(0):
        try:
            if a and a.name == "Azahar":
                out[a.get_process_id()] = a
        except Exception:
            pass
    return out


def app(pid):
    a = apps().get(pid)
    if not a:
        sys.exit(f"azahar_ctl: no Azahar instance {pid}")
    return a


def walk(a, depth=0):
    if depth > 10:
        return
    yield a
    try:
        for c in a:
            if c is not None:
                yield from walk(c, depth + 1)
    except Exception:
        return


def find(root, role, name=None, pred=None):
    for x in walk(root):
        try:
            if x.getRoleName() == role and (name is None or x.name == name) and (pred is None or pred(x)):
                return x
        except Exception:
            pass
    return None


def text(x):
    try:
        return x.queryText().getText(0, -1)
    except Exception:
        return ""


def press(x):
    try:
        x.queryAction().doAction(0)
    except Exception as e:   # a modal dialog opened by the action keeps the reply back
        print(f"azahar_ctl: no reply ({e.__class__.__name__}): a dialog is probably open", file=sys.stderr)


def room_text(a):
    frame = a[0]
    sb = find(frame, "status bar")
    if not sb:
        return ""
    for x in walk(sb):
        try:
            if x.getRoleName() == "label" and ("onnect" in x.name or "Room" in x.name or "room" in x.name):
                return x.name
        except Exception:
            pass
    return ""


def main():
    cmd, args = sys.argv[1], sys.argv[2:]
    if cmd == "apps":
        for p in apps():
            print(p)
    elif cmd == "new":
        # a fresh process per look: a running one keeps the registry's first list of applications
        import subprocess
        known = {x for x in args}
        for _ in range(90):
            out = subprocess.run([sys.executable, __file__, "apps"], capture_output=True, text=True).stdout.split()
            new = [p for p in out if p not in known]
            if new:
                time.sleep(2)   # the main window's widgets
                print(new[0])
                return
            time.sleep(1)
        sys.exit("azahar_ctl: no new Azahar instance appeared")
    elif cmd == "join":
        # each step in a fresh process: a running one does not see new windows or changed labels
        import subprocess
        pid, nick, ip, port = args[0], args[1], args[2], args[3]
        me = [sys.executable, __file__]
        if subprocess.run(me + ["menu", pid, "Direct Connect to Room"]).returncode:
            sys.exit(1)
        for _ in range(40):
            time.sleep(0.5)
            r = subprocess.run(me + ["fill-dc", pid, nick, ip, port], capture_output=True, text=True)
            if r.returncode == 0:
                break
        else:
            sys.exit(f"azahar_ctl: Direct Connect: {r.stderr.strip()}")
        for _ in range(60):
            time.sleep(0.5)
            t = subprocess.run(me + ["room", pid], capture_output=True, text=True).stdout.strip()
            if t and "Not Connected" not in t:
                print(t)
                return
        sys.exit(f"azahar_ctl: not connected to the room ({t!r})")
    elif cmd == "fill-dc":
        pid, nick, ip, port = int(args[0]), args[1], args[2], args[3]
        dlg = next((w for w in app(pid) if w.getRoleName() == "dialog" and w.name == "Direct Connect"), None)
        if not dlg:
            sys.exit("the dialog is not open")
        fields = [x for x in walk(dlg) if x.getRoleName() == "text" and x.getState().contains(pyatspi.STATE_EDITABLE)]
        if len(fields) < 3:
            sys.exit(f"{len(fields)} text fields")
        # order on the dialog: server address, port, nickname, password
        for f, v in zip(fields, [ip, port, nick]):
            f.queryEditableText().setTextContents(v)
        press(find(dlg, "push button", "Connect") or find(dlg, "button", "Connect"))
    elif cmd == "menu":
        pid, name = int(args[0]), args[1]
        item = find(app(pid)[0], "menu item", name)
        if not item:
            sys.exit(f"azahar_ctl: no menu item {name!r}")
        press(item)
    elif cmd == "confirm":
        # presses OK / Yes in the message box an action opened (Leave Room asks "You are about to close
        # the room"); message boxes are "alert"s, the room window is a "dialog" with its own Leave Room
        for w in app(int(args[0])):
            if w.getRoleName() == "alert":
                for name in ("OK", "Yes", "&OK", "&Yes"):
                    b = find(w, "push button", name) or find(w, "button", name)
                    if b:
                        print(f"{w.name!r}: {name}")
                        press(b)
                        return
        sys.exit("azahar_ctl: no message box to confirm")
    elif cmd == "room":
        print(room_text(app(int(args[0]))))
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
