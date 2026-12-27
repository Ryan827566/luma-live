"""Drive two owned, English Studio clients. Only exercise() joins a room."""
from contextlib import contextmanager
import re
import time

import test_account_lookup_ui as ui


CAMERA, MIC, SHARE = 101, 102, 124
JOIN, HOST, ROOM, CALLS, ALIAS, PEERS = range(114, 120)
DIAL, ACCEPT, DECLINE, END, RECONNECT = 120, 121, 122, 123, 125
SETTINGS, ACCOUNT, QUALITY = 128, 129, 131
PROFILE, USERNAME, PASSWORD = 2100, 2120, 2121
PRIMARY, NOTICE, DETAIL, SECTION, CONTACTS, INVITE = 2160, 2163, 2164, 2165, 2181, 2183
WM_COMMAND, CB_GETCOUNT, CB_GETCURSEL, CB_SETCURSEL = 0x111, 0x146, 0x147, 0x14E


class _Client:
    def __init__(self, process, window):
        self.process = process
        self.window = ui.wait(self._find) if window is None else self._own(window)
        self.panel = self._own(ui.wait(lambda: ui.u.FindWindowExW(
            self._own(self.window), None, 'LumaAccountPage', None)))
        ui.wait(lambda: all(ui.owned(ui.u.GetDlgItem(self._own(self.panel), i))
                            for i in (USERNAME, PASSWORD, PRIMARY, SECTION, CONTACTS, INVITE)))

    def _target(self):
        if self.process.poll() is not None:
            raise AssertionError('Studio client exited')
        ui.CLIENT_PID = self.process.pid

    def _own(self, handle):
        # The shared helpers use one PID at a time. Select it before each operation.
        self._target()
        if not ui.owned(handle):
            raise AssertionError('Missing or unrelated Studio control')
        return handle

    def _find(self):
        self._target()
        found = []

        @ui.cb
        def visit(handle, _):
            if ui.owned(handle) and ui.u.GetDlgItem(handle, ACCOUNT):
                found.append(handle)
            return True

        ui.u.EnumWindows(visit, 0)
        assert len(found) <= 1, 'Ambiguous Studio window'
        return found[0] if found else None

    def _parent(self, ident):
        return self._own(self.panel if ident >= PROFILE else self.window)

    def control(self, ident):
        return self._own(ui.u.GetDlgItem(self._parent(ident), ident))

    def read(self, ident):
        return ui.text(self.control(ident))

    def visible(self, ident):
        return bool(ui.u.IsWindowVisible(self.control(ident)))

    def enabled(self, ident):
        return bool(ui.u.IsWindowEnabled(self.control(ident)))

    def click(self, ident, label):
        assert self.enabled(ident) and self.read(ident) == label
        assert self.visible(ident) or (ident == PRIMARY and label == 'Sign in'
                                       and not ui.u.IsWindowVisible(self._own(self.window)))
        ui.message(self._parent(ident), WM_COMMAND, ident, self.control(ident))

    def select(self, ident, index):
        assert self.visible(ident) and self.enabled(ident)
        combo = self.control(ident)
        assert ui.message(combo, CB_SETCURSEL, index) == index
        ui.message(self._own(self.panel), WM_COMMAND, (1 << 16) | ident, combo)

    def no_capture(self):
        assert [self.read(i) for i in (CAMERA, MIC, SHARE)] == [
            'Start camera', 'Start microphone', 'Share screen']

    def login(self, username, name, password, endpoint):
        ui.wait(lambda: self.enabled(PRIMARY) and self.read(PRIMARY) == 'Sign in')
        ui.put(self.control(USERNAME), username)
        ui.put(self.control(PASSWORD), password)
        self.click(PRIMARY, 'Sign in')
        ui.wait(lambda: self.enabled(PRIMARY) and 'signed in' in self.read(NOTICE)
                and self.read(PROFILE) == 'Profile')
        # Contact actions require a visible account panel. Reveal only after login.
        ui.u.ShowWindow(self._own(self.window), ui.SW_SHOWNOACTIVATE)
        assert ui.u.SetWindowPos(self._own(self.window), ui.HWND_BOTTOM, 0, 0, 0, 0,
                                 ui.SWP_NOMOVE | ui.SWP_NOSIZE | ui.SWP_NOACTIVATE)
        ui.wait(lambda: self.visible(ACCOUNT) and self.read(ACCOUNT) == name and self.visible(JOIN))
        if not self.visible(HOST):
            self.click(SETTINGS, 'Connection settings')
        assert self.visible(HOST) and self.enabled(HOST)
        ui.put(self.control(HOST), endpoint)
        assert self.read(HOST) == endpoint and self.offline()
        self.no_capture()
        self.click(ACCOUNT, name)
        ui.wait(lambda: self.visible(PROFILE) and self.visible(DETAIL))
        self.click(PROFILE, 'Profile')
        assert self.read(USERNAME) == username
        profile = self.read(DETAIL).splitlines()
        assert profile[0] == name and profile.count('User ID') == 1
        user_id = profile[profile.index('User ID') + 1]
        assert user_id
        return user_id

    def open_invite(self, peer_id, name, incoming=False):
        self.select(SECTION, 3)
        self.click(PRIMARY, 'Refresh contacts')
        ui.wait(lambda: self.enabled(PRIMARY) and self.read(NOTICE) == 'Contacts refreshed. Page 1.')
        label = ('[Incoming call] ' if incoming else '') + name
        assert self.read(DETAIL) == label + '\r\nUser ID\r\n' + peer_id
        assert ui.message(self.control(CONTACTS), CB_GETCOUNT) == 1 and not self.enabled(INVITE)
        self.select(CONTACTS, 0)
        assert self.read(CONTACTS) == label + '  (' + peer_id + ')'
        self.click(INVITE, 'Open invite' if incoming else 'Invite to call')
        ui.wait(lambda: self.visible(JOIN) and not ui.u.IsWindowVisible(self._own(self.panel))
                and self.read(END) == 'Clear setup' and self.enabled(END))

    def buttons(self, *enabled):
        return all(self.enabled(i) == (i in enabled) for i in (DIAL, ACCEPT, DECLINE, END, RECONNECT))

    def offline(self):
        return (self.read(JOIN) == 'Join room' and self.enabled(JOIN)
                and self.read(ROOM) == 'luma-demo' and self.read(ALIAS) == f'studio-{self.process.pid}'
                and all(self.enabled(i) for i in (HOST, ROOM, ALIAS))
                and self.read(END) == 'End call' and self.buttons() and not self.enabled(PEERS)
                and ui.message(self.control(PEERS), CB_GETCOUNT) == 0)

    def prepared(self):
        self.no_capture()
        assert all(self.visible(i) and self.enabled(i) for i in (JOIN, HOST, ROOM, ALIAS, END))
        assert self.read(JOIN) == 'Join room' and self.read(END) == 'Clear setup' and self.buttons(END)
        assert not self.enabled(PEERS) and ui.message(self.control(PEERS), CB_GETCOUNT) == 0
        return self.read(ROOM), self.read(ALIAS)

    def ready(self, peer_alias):
        return (self.read(JOIN) == 'Leave room' and self.buttons(DIAL) and self.read(END) == 'End call'
                and not any(self.enabled(i) for i in (HOST, ROOM, ALIAS, PEERS))
                and ui.message(self.control(PEERS), CB_GETCOUNT) == 1
                and ui.message(self.control(PEERS), CB_GETCURSEL) == 0 and self.read(PEERS) == peer_alias)


@contextmanager
def _pair(process_a, process_b, windows=(None, None)):
    if not __debug__:
        raise RuntimeError('Contact pair UI requires Python assertions')
    assert process_a.pid != process_b.pid
    previous = ui.CLIENT_PID
    try:
        yield _Client(process_a, windows[0]), _Client(process_b, windows[1])
    finally:
        ui.CLIENT_PID = previous


def _check_pair(a, b):
    room_a, alias_a = a.prepared()
    room_b, alias_b = b.prepared()
    assert room_a == room_b and len({room_a, alias_a, alias_b}) == 3
    assert all(re.fullmatch('[0-9a-f]{32}', value) for value in (room_a, alias_a, alias_b))
    return alias_a, alias_b


def prepare(process_a, process_b, password, signal_port, stage):
    """Open the invitation on both clients. Leave both at the explicit Join room step."""
    assert 0 < int(signal_port) <= 65535
    endpoint = f'127.0.0.1:{int(signal_port)}'
    stage('find_pair_windows')
    with _pair(process_a, process_b) as (a, b):
        stage('login_first_client')
        first = a.login('pair.alice', 'Alice', password, endpoint)
        stage('login_second_client')
        second = b.login('pair.bob', 'Bob', password, endpoint)
        assert first != second
        stage('open_outgoing_invite')
        a.open_invite(second, 'Bob')
        stage('open_incoming_invite')
        b.open_invite(first, 'Alice', incoming=True)
        assert a.read(HOST) == b.read(HOST) == endpoint
        aliases = _check_pair(a, b)
        assert {first, second}.isdisjoint((*aliases, a.read(ROOM)))
        stage('pair_prepared')
        return a.window, b.window


def exercise(process_a, process_b, windows, stage):
    """Automatic checks only. Both processes remain owned by the caller."""
    assert len(windows) == 2 and all(windows) and windows[0] != windows[1]
    with _pair(process_a, process_b, windows) as (a, b):
        alias_a, alias_b = _check_pair(a, b)
        endpoint = a.read(HOST)
        assert b.read(HOST) == endpoint and re.fullmatch(r'127\.0\.0\.1:[0-9]{1,5}', endpoint)
        assert 0 < int(endpoint.rsplit(':', 1)[1]) <= 65535
        room = a.read(ROOM)

        def no_quality():
            assert all(not client.visible(QUALITY) and not client.read(QUALITY) for client in (a, b))

        def wait_ready():
            ui.wait(lambda: a.ready(alias_b) and b.ready(alias_a))
            no_quality()
            a.no_capture()
            b.no_capture()

        def ring(caller, receiver):
            caller.click(DIAL, 'Start call')
            ui.wait(lambda: caller.buttons(END) and caller.read(END) == 'Cancel call'
                    and receiver.buttons(ACCEPT, DECLINE) and receiver.read(CALLS) == 'Incoming call')
            no_quality()
            caller.no_capture()
            receiver.no_capture()

        def check_connected():
            # Allow a stats poll on a capture-free call. Either measurement can
            # independently be unavailable. The native test checks actual media.
            ui.wait(lambda: all(client.buttons(END, RECONNECT) and client.read(END) == 'End call'
                                and client.visible(QUALITY) and client.read(QUALITY) != 'Reconnecting'
                                for client in (a, b)), timeout=30)
            time.sleep(1.2)
            for client, own, peer in ((a, alias_a, alias_b), (b, alias_b, alias_a)):
                assert client.buttons(END, RECONNECT) and client.visible(QUALITY)
                label = re.fullmatch(r'RTT (?:--|[0-9]+ ms)   Loss (?:--|([0-9]+\.[0-9])%)',
                                     client.read(QUALITY))
                assert label and (label[1] is None or 0 <= float(label[1]) <= 100)
                assert client.read(HOST) == endpoint and client.read(ROOM) == room
                assert client.read(ALIAS) == own and client.read(PEERS) == peer
                assert not any(client.enabled(i) for i in (HOST, ROOM, ALIAS, PEERS))
                client.no_capture()

        stage('join_contact_room')
        no_quality()
        a.click(JOIN, 'Join room')
        ui.wait(lambda: a.read(JOIN) == 'Leave room' and a.buttons())
        b.click(JOIN, 'Join room')
        wait_ready()
        stage('dial_first_call')
        ring(a, b)
        stage('decline_first_call')
        b.click(DECLINE, 'Decline')
        wait_ready()
        stage('dial_return_call')
        ring(b, a)
        stage('accept_return_call')
        a.click(ACCEPT, 'Accept')
        check_connected()
        stage('connected_quality')
        for initiator, side in ((a, 'callee'), (b, 'caller')):
            stage('reconnect_from_' + side)
            initiator.click(RECONNECT, 'Reconnect')
            # Read these immediately, before another UI timer can complete ICE.
            assert initiator.read(QUALITY) == 'Reconnecting' and not initiator.enabled(RECONNECT)
            assert initiator.visible(QUALITY) and initiator.enabled(END)
            stage('reconnecting_' + side)
            check_connected()
            stage('quality_restored_' + side)
        stage('hang_up_return_call')
        b.click(END, 'End call')
        wait_ready()
        stage('quality_cleared_after_hangup')
        stage('leave_contact_room')
        a.click(JOIN, 'Leave room')
        ui.wait(lambda: a.offline() and b.buttons() and ui.message(b.control(PEERS), CB_GETCOUNT) == 0)
        b.click(JOIN, 'Leave room')
        ui.wait(lambda: a.offline() and b.offline())
        assert a.read(HOST) == b.read(HOST) == endpoint
        no_quality()
        a.no_capture()
        b.no_capture()
        stage('pair_left_room')
