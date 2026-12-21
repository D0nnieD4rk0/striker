#!/usr/bin/env python3
"""Test the real PTY and notification worker against a disposable D-Bus daemon."""
from contextlib import contextmanager, ExitStack
import os
from pathlib import Path
import select
import socket
import subprocess
import sys
import time

from gi.repository import Gio, GLib


NAME = "org.freedesktop.Notifications"
OBJECT = "/org/freedesktop/Notifications"
INTERFACE = Gio.DBusNodeInfo.new_for_xml(f"""<node><interface name="{NAME}">
  <method name="GetCapabilities"><arg type="as" direction="out"/></method>
  <method name="Notify">
    <arg type="s"/><arg type="u"/><arg type="s"/><arg type="s"/><arg type="s"/>
    <arg type="as"/><arg type="a{{sv}}"/><arg type="i"/>
    <arg type="u" direction="out"/>
  </method>
</interface></node>""")


class Desktop:
    def __init__(self, address):
        self.bus = Gio.DBusConnection.new_for_address_sync(
            address, Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT
            | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
        self.calls, self.hold, self.clients = [], [], []
        self.markup, self.slow = True, False
        self.bus.register_object(OBJECT, INTERFACE.interfaces[0], self.call, None, None)
        self.bus.signal_subscribe("org.freedesktop.DBus", "org.freedesktop.DBus",
                                  "NameOwnerChanged", "/org/freedesktop/DBus", None,
                                  Gio.DBusSignalFlags.NONE, self.owner_changed)
        assert self.name("RequestName", "(su)", (NAME, 0)) == (1,)

    def name(self, method, signature, args):
        return self.bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                  "org.freedesktop.DBus", method, GLib.Variant(signature, args),
                                  None, Gio.DBusCallFlags.NONE, 1000, None).unpack()

    def owner_changed(self, _conn, _sender, _path, _iface, _signal, params):
        name, old, new = params.unpack()
        if name.startswith(":") and new and not old:
            self.clients.append(name)

    def call(self, _conn, _sender, _path, _iface, method, params, invocation):
        self.calls.append((method, params.unpack()))
        if method == "GetCapabilities":
            invocation.return_value(GLib.Variant("(as)", (["body", "body-markup"] if self.markup else ["body"],)))
        elif self.slow:
            self.hold.append(invocation)
        else:
            invocation.return_value(GLib.Variant("(u)", (1,)))


def until(check, seconds=1.0):
    deadline = time.monotonic() + seconds
    context = GLib.MainContext.default()
    while True:
        while context.pending():
            context.iteration(False)
        if check():
            return True
        if time.monotonic() >= deadline:
            return False
        time.sleep(0.005)


def notify(title, body):
    return ("Notify", ("Striker", 0, "", title, body, [], {}, -1))


@contextmanager
def client(binary, address, *args):
    env = dict(os.environ, DBUS_SESSION_BUS_ADDRESS=address)
    with subprocess.Popen([binary, "--test-notifications", *args], env=env,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
        def ack(wait=0.75):
            assert select.select([proc.stdout], [], [], wait)[0], "PTY stopped responding"
            assert proc.stdout.read(1) == b"\x06", "missing PTY acknowledgment"

        def chunk(data, wait=0.75):
            assert 0 < len(data) < 256
            proc.stdin.write(bytes([len(data)]) + data)
            proc.stdin.flush()
            ack(wait)

        try:
            ack()
            yield chunk
            proc.stdin.close()
            assert proc.wait(timeout=2) == 0, "test client failed"
            assert proc.stdout.read() == b"" and proc.stderr.read() == b"", "unexpected client output"
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.wait()
            error = proc.stderr.read()
            if error:
                sys.stderr.buffer.write(error)


def check(binary, scratch, address):
    desktop = Desktop(address)
    esc = b"\x1b"
    with client(binary, address) as chunk:
        assert not until(lambda: desktop.clients, 0.12), "connected at startup"
        for data in (
            b"regular output\r\nOSC 9;not an escape\x07",
            esc+b"]0;title\x07"+esc+b"]99;i=1;kitty\x07"+esc+b"]1337;SetMark\x07",
            esc+b"]9;4;1;50\x07"+esc+b"]9;4;0\x07"+esc+b"]9;9;/path\x07",
            esc+b"]9;1;10\x07"+esc+b"]9;7;command\x07"+esc+b"]9;5\x07"+esc+b"]9;10\x07",
            esc+b"]777;other;title;body\x07"+esc+b"]777;notify;missing-body-separator\x07",
            esc+b"]777;notify;;empty-title\x07"+esc+b"]9;\x07"+esc+b"]9missing-semicolon\x07",
            esc+b"]777notify;title;body\x07"+esc+b"]09;noncanonical\x07",
            esc+esc+b"]9;repeated opening escape\x07",
            esc+b"]9;invalid\xff\x07"+esc+b"]9;overlong\xc0\xaf\x07"+esc+b"]9;C1\xc2\x85\x07",
            esc+b"]9;bidi\xe2\x80\xae\x07"+esc+b"]9;left\x00right\x07"+esc+b"]9;left\x7fright\x07",
            esc+b"]9;left\tright\x07"+esc+b"]9;left\x1aright\x07"+esc+b"]9;left\x18right\x07",
            esc+b"]9;left"+esc+b"[0mright\x07",
            esc+b"]9;left"+esc+esc+b"\\",
            esc+b"]9;split repeated escape"+esc,
            esc,
            b"\\",
            esc+b"]9\x00;invalid header\x07",
            esc+b"]777;notify;"+b"T"*129+b";body\x07",
            esc+b"]9;",
            *([b"x"*250] * 8),
            b"\x07",
        ):
            chunk(data)
        assert not until(lambda: desktop.clients, 0.15), "an ignored request opened the bus"

        # Every boundary is forced across separate PTY writes/reads, including
        # the OSC header, UTF-8, and the two bytes of the string terminator.
        sequence = '\x1b]777;notify;<Title & café>;<b>body</b>; <img src="https://example.invalid/a"/> &amp;\x1b'.encode()
        for byte in sequence:
            chunk(bytes([byte]))
        assert not until(lambda: desktop.clients, 0.10), "sent before the terminator"
        chunk(b"\\")
        assert until(lambda: len(desktop.calls) >= 2), desktop.calls
        assert desktop.calls == [
            ("GetCapabilities", ()),
            notify("<Title & café>", "&lt;b&gt;body&lt;/b&gt;; &lt;img src=&quot;https://example.invalid/a&quot;/&gt; &amp;amp;"),
        ], desktop.calls

        chunk((esc+b"]9;flood\x07") * 20)
        chunk(esc+b"]777;notify;throttled;still within interval\x07")
        assert not until(lambda: len(desktop.calls) > 2, 0.2), "not rate limited"
        time.sleep(2)
        chunk(esc+b"]9;Done; really\x07")
        assert until(lambda: len(desktop.calls) >= 3), desktop.calls
        assert desktop.calls[2:] == [notify("Striker", "Done; really")], desktop.calls

    desktop.markup = False
    with client(binary, address) as chunk:
        chunk(esc+"]777;notify;No markup;<b>literal</b> & café\x07".encode())
        assert until(lambda: len(desktop.calls) >= 5), desktop.calls
        assert desktop.calls[3:] == [("GetCapabilities", ()), notify("No markup", "<b>literal</b> & café")]

    conf = scratch / "disabled.toml"
    conf.write_text("[terminal]\nnotifications = false\n")
    connections = len(desktop.clients)
    with client(binary, address, "--config-file", str(conf)) as chunk:
        chunk(esc+b"]9;disabled\x07")
        chunk(esc+b"]777;notify;disabled;too\x07")
    assert not until(lambda: len(desktop.clients) > connections, 0.15), "disabled notifications connected"

    desktop.slow = True
    with client(binary, address) as chunk:
        chunk(esc+b"]9;Slow server\x07")
        assert until(lambda: desktop.hold), "Notify did not reach the slow server"
        chunk(b"still responsive", 0.45)
        chunk(esc+b"]9;must not queue\x07", 0.45)
        time.sleep(2.1)
        chunk(esc+b"]9;failure backoff\x07")
        assert not until(lambda: len(desktop.calls) > 6, 0.15), "retried after timeout too soon"
    assert desktop.calls[5:] == [notify("Striker", "Slow server")], desktop.calls
    desktop.hold[0].return_value(GLib.Variant("(u)", (1,)))
    desktop.hold.clear()

    assert desktop.name("ReleaseName", "(s)", (NAME,)) == (1,)
    with client(binary, address) as chunk:
        chunk(esc+b"]9;No notification recipient\x07")
        chunk(b"quiet after no server", 0.45)
    with client(binary, "unix:path="+str(scratch / "missing-bus")) as chunk:
        chunk(esc+b"]9;No bus\x07")
        chunk(b"quiet after no bus", 0.45)
    # A socket that never answers D-Bus authentication must also be bounded.
    with socket.socket(socket.AF_UNIX) as stalled:
        path = str(scratch / "stalled-bus")
        stalled.bind(path)
        stalled.listen(1)
        stalled.settimeout(0.75)
        # Keep the accepted socket open until the client exits, without
        # replying to the authentication handshake.
        with ExitStack() as sockets:
            with client(binary, "unix:path="+path) as chunk:
                chunk(esc+b"]9;Bus stuck authenticating\x07")
                conn, _ = stalled.accept()
                sockets.enter_context(conn)
                chunk(b"responsive during authentication", 0.45)
    desktop.bus.close_sync(None)
    print("Notifications: private D-Bus args, literal text, fragmented PTY, rate limit, opt-out and slow/absent bus verified")


def main(binary, scratch):
    # No inherited bus addresses or service activation directories. The daemon,
    # mock and child processes share only this test's disposable workspace.
    config = scratch / "dbus.conf"
    config.write_text("<busconfig><type>session</type>"
                      f"<listen>unix:tmpdir={scratch}</listen>"
                      '<policy context="default"><allow send_destination="*"/>'
                      '<allow receive_sender="*"/><allow own="*"/></policy></busconfig>')
    with subprocess.Popen(["dbus-daemon", "--nofork", "--print-address=1", "--config-file="+str(config)],
                          stdout=subprocess.PIPE, text=True) as daemon:
        try:
            assert select.select([daemon.stdout], [], [], 1)[0], "private bus did not start"
            address = daemon.stdout.readline().strip()
            assert address.startswith("unix:") and str(scratch) in address, address
            check(binary, scratch, address)
        finally:
            if daemon.poll() is None:
                daemon.terminate()
            daemon.wait(timeout=2)


if __name__ == "__main__":
    main(sys.argv[1], Path(sys.argv[2]))
