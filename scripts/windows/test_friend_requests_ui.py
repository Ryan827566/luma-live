"""Exercise real Win32 friend requests, contacts and call invites on a private loopback fixture."""
import argparse
import ctypes
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
from select import select as wait_sockets
import socket
import subprocess
import sys
import time
import uuid

import manage_account_service as jobs
from run_account_lookup_ui import hashes, remove_profile
import test_account_lookup_ui as ui

SCRIPT = Path(__file__).resolve()
ROOT = SCRIPT.parents[2]
DEFAULT_WORK = ROOT / 'output/codex-work/friend-requests-ui'
TIMEOUT = 180
PREFIX = 'Local\\LumaLive.FriendRequestsUI.'
PERMIT = b'LumaLive friend requests UI 1\n'
SENDER = ('friends.ui.sender', 'sender.friends@example.invalid', 'Public Sender')
RECIPIENT = ('friends.ui.recipient', 'recipient.friends@example.invalid', 'Public Recipient')
PAGER = ('friends.ui.previous', 'previous.friends@example.invalid', 'Public Pager')
# register() in the shared lookup test uses this synthetic credential.
PASSWORD = 'lookup UI fixture password'
EXPECTED = (
    'isolated_accounts', 'sender_login', 'self_blocked', 'lookup_public_only',
    'edit_invalidates_send', 'missing_user_blocked', 'storage_error_clears_target',
    'request_sent', 'duplicate_pending', 'sender_inbox_empty', 'sender_logout',
    'recipient_login', 'one_incoming_public_only', 'navigation_clears_inbox',
    'reverse_request_pending', 'recipient_logout', 'sender_relogin_empty', 'final_logout',
    'recipient_contacts_empty', 'decision_requires_selection', 'navigation_clears_selection',
    'decision_storage_error_preserves_request', 'reject_clears_inbox', 'rejected_pair_not_contacts',
    'sender_can_reapply', 'accept_new_request', 'recipient_contact_public_only',
    'navigation_clears_contacts', 'recipient_already_friends', 'recipient_contacts_logout',
    'sender_contact_public_only', 'sender_already_friends', 'sender_contacts_logout',
    'paging_fixture_ready', 'first_page_exact_100', 'last_page_exact_2_and_stop',
    'refresh_restarts_page_one', 'page_error_clears_cursor', 'paging_recovers_after_refresh',
    'section_clears_cursor', 'navigation_clears_cursor', 'logout_and_other_account_isolation',
    'removal_requires_selection', 'cancel_preserves_contact', 'refresh_discards_confirmation',
    'navigation_discards_confirmation', 'removal_storage_error_preserves_contact',
    'confirmed_removal_clears_selection', 'recipient_refresh_empty_after_removal',
    'sender_refresh_keeps_all_other_contacts', 'reapply_after_removal', 'new_request_pending_only',
    'call_pair_reaccepted', 'invite_requires_current_selection', 'removal_prompt_blocks_invite',
    'invite_storage_failure_stays_offline', 'sender_prepares_call', 'sender_reopens_same_invite',
    'sender_clears_setup', 'sender_reopens_after_clear',
    'sender_logout_clears_call', 'recipient_refresh_shows_incoming_only',
    'recipient_opens_same_room_distinct_alias', 'recipient_logout_clears_call',
    'removed_contact_cannot_reopen', 'new_relationship_has_no_old_invite',
    'new_invite_uses_fresh_room_and_alias', 'no_signaling_connection',
    'previous_unloaded_and_layout', 'previous_first_page_blocked', 'previous_three_pages',
    'previous_reloads_changed_page', 'previous_returns_to_first_and_forwards',
    'previous_empty_tail_recovers', 'previous_error_clears_history',
    'previous_refresh_and_navigation_reset', 'previous_late_click_ignored_in_profile',
    'previous_logout_isolation',
)


def exercise(process, server, sender, recipient, report, stage, passed):
    pager = None

    def find():
        assert process.poll() is None, 'Owned studio exited before login'
        found = []

        @ui.cb
        def visit(handle, _):
            if ui.owned(handle) and ui.u.GetDlgItem(handle, 129):
                found.append(handle)
            return True

        ui.u.EnumWindows(visit, 0)
        return found[0] if found else None

    stage('finding_window')
    window = ui.wait(find)
    panel = ui.wait(lambda: ui.u.FindWindowExW(window, None, 'LumaAccountPage', None))
    assert ui.owned(window) and ui.owned(panel)

    def control(i):
        return ui.u.GetDlgItem(panel, i)

    def visible(i):
        return bool(ui.u.IsWindowVisible(control(i)))

    def enabled(i):
        return bool(ui.u.IsWindowEnabled(control(i)))

    def read(i):
        return ui.text(control(i))

    request_list, accept, reject = 2178, 2179, 2180
    contact_list, remove, invite, confirm, cancel = 2181, 2182, 2183, 2166, 2167
    previous = 2184
    controls = (2100, 2120, 2121, 2160, 2161, 2162, previous, 2163, 2164, 2165, request_list, accept, reject,
                contact_list, remove, invite, confirm, cancel)
    ui.wait(lambda: all(ui.owned(control(i)) for i in controls))

    def click(button):
        assert enabled(button) and (visible(button) or not ui.u.IsWindowVisible(window))
        ui.message(panel, 0x111, button, control(button))  # WM_COMMAND / BN_CLICKED

    def select(index, combo=2165):
        assert visible(combo) and enabled(combo)
        assert ui.message(control(combo), 0x14E, index) == index  # CB_SETCURSEL
        ui.message(panel, 0x111, (1 << 16) | combo, control(combo))  # CBN_SELCHANGE

    def done(notice):
        ui.wait(lambda: enabled(2160) and notice in read(2163))

    def login(account, user_id):
        ui.wait(lambda: enabled(2160) and read(2160) == 'Sign in')
        ui.put(control(2120), account[0])
        ui.put(control(2121), PASSWORD)
        click(2160)
        done('signed in')
        ui.wait(lambda: read(2100) == 'Profile')
        # Studio completes the workspace transition on its next timer tick.
        assert ui.owned(window)
        ui.u.ShowWindow(window, ui.SW_SHOWNOACTIVATE)
        assert ui.owned(window) and ui.u.SetWindowPos(
            window, ui.HWND_BOTTOM, 0, 0, 0, 0, ui.SWP_NOMOVE | ui.SWP_NOSIZE | ui.SWP_NOACTIVATE)
        ui.wait(lambda: all(ui.u.IsWindowVisible(ui.u.GetDlgItem(window, i)) for i in (117, 129)))
        ui.message(window, 0x111, 129)
        ui.wait(lambda: visible(2100) and visible(2164))
        assert 'User ID\r\n' + user_id + '\r\n' in read(2164)
        click(2100)

    def no_accounts():
        values = (sender, recipient, *SENDER, *RECIPIENT, *PAGER, PASSWORD, 'Page User ', 'page-peer-', 'pageuser')
        shown = read(2164) + read(2163) + read(request_list) + read(contact_list)
        assert not any(value in shown for value in values), 'Stale account information'
        assert not pager or pager not in shown
        for picker in (request_list, contact_list):
            assert ui.message(control(picker), 0x146) == 0  # CB_GETCOUNT
        assert all(not visible(i) or not enabled(i) for i in (accept, reject, remove, invite))
        assert not visible(confirm) and not visible(cancel)

    def logout():
        select(0)
        assert read(2161) == 'Sign out'
        click(2161)
        done('signed out')
        ui.wait(lambda: not ui.u.IsWindowVisible(ui.u.GetDlgItem(window, 117)) and visible(2120))
        assert read(2100) == 'Sign in' and not visible(2164) and not visible(2161)
        assert not visible(previous)
        # Windows protects password edits from cross-process WM_GETTEXT.
        # Verify only the identifier and public surfaces, never read password fields.
        assert not read(2120)
        no_accounts()

    def public_only(user_id, name, other_id, other_name):
        assert visible(2164)
        detail = read(2164)
        assert detail.count(user_id) == 1 and detail.count(name) == 1
        private = (*SENDER[:2], *RECIPIENT[:2], PASSWORD, other_id, other_name)
        shown = detail + read(2163)
        assert not any(value in shown for value in private), 'Unrelated or private account field'

    def lookup(target, account, other_id, other_account):
        assert read(2160) == 'Find user' and visible(2120) and visible(2161)
        assert read(2161) == 'Send friend request'
        ui.put(control(2120), target)
        click(2160)
        done('User found')
        public_only(target, account[2], other_id, other_account[2])

    def find_recipient():
        lookup(recipient, RECIPIENT, sender, SENDER)
        assert enabled(2161)

    def send(expected):
        click(2161)
        done(expected)
        assert visible(2163) and not enabled(2161)

    def inbox(empty):
        select(2)
        assert read(2160) == 'Refresh requests' and not visible(2161)
        assert 'Refresh to see incoming friend requests.' in read(2164)
        no_accounts()
        click(2160)
        done('Friend requests refreshed.')
        assert visible(2164)
        if empty:
            assert 'No pending friend requests.' in read(2164)
            no_accounts()
        else:
            assert read(2164) == SENDER[2] + '\r\nUser ID\r\n' + sender
            public_only(sender, SENDER[2], recipient, RECIPIENT[2])
            assert visible(request_list) and ui.message(control(request_list), 0x146) == 1
            assert ctypes.c_int(ui.message(control(request_list), 0x147)).value == -1  # CB_GETCURSEL
            assert read(accept) == 'Accept' and read(reject) == 'Reject'
            assert not enabled(accept) and not enabled(reject)

    def choose_request():
        select(0, request_list)
        assert all(visible(i) and enabled(i) for i in (accept, reject))
        assert read(request_list) == SENDER[2] + '  (' + sender + ')'
        assert read(2164) == SENDER[2] + '\r\nUser ID\r\n' + sender

    def decide(button, notice):
        choose_request()
        click(button)
        done(notice)
        assert visible(2163) and 'Refresh to see incoming friend requests.' in read(2164)
        no_accounts()

    def contacts_cleared():
        assert visible(2160) and enabled(2160) and read(2160) == 'Refresh contacts'
        assert visible(2161) and not enabled(2161) and read(2161) == 'Next page'
        assert not visible(2162)
        assert visible(previous) and not enabled(previous) and read(previous) == 'Previous page'
        assert read(2164) == 'Refresh to see your contacts.'
        assert not any(visible(i) for i in (request_list, accept, reject))
        no_accounts()

    def unselected_contacts(count):
        assert visible(contact_list) and enabled(contact_list) == bool(count)
        assert ui.message(control(contact_list), 0x146) == count
        assert ctypes.c_int(ui.message(control(contact_list), 0x147)).value == -1
        assert visible(remove) and read(remove) == 'Remove contact' and not enabled(remove)
        assert visible(invite) and read(invite) == 'Invite to call' and not enabled(invite)
        assert not visible(confirm) and not visible(cancel)

    def refresh_contacts(peer=None, prefix=''):
        click(2160)
        done('Contacts refreshed. Page 1.')
        assert visible(2164) and not enabled(2161)
        assert visible(previous) and not enabled(previous)
        unselected_contacts(0 if peer is None else 1)
        if peer is None:
            assert 'No contacts yet.' in read(2164)
            no_accounts()
        else:
            assert peer in (sender, recipient)
            if peer == sender:
                name, other, other_name = SENDER[2], recipient, RECIPIENT[2]
            else:
                name, other, other_name = RECIPIENT[2], sender, SENDER[2]
            assert read(2164) == prefix + name + '\r\nUser ID\r\n' + peer
            public_only(peer, name, other, other_name)

    def contacts(peer=None):
        select(3)
        contacts_cleared()
        refresh_contacts(peer)

    def start_removal(peer, name, index=0):
        select(index, contact_list)
        assert read(contact_list) == name + '  (' + peer + ')'
        stale_confirm_ignored()  # Selection alone must never authorize removal.
        click(remove)
        assert visible(2163) and read(2163) == 'Remove contact ' + peer + '?'
        assert all(visible(i) and enabled(i) for i in (confirm, cancel))
        assert read(confirm) == 'Confirm' and read(cancel) == 'Cancel'
        assert not enabled(contact_list) and not enabled(remove) and not enabled(invite)

    def stale_confirm_ignored():
        assert not visible(confirm) and not visible(cancel)
        notice = read(2163)
        ui.message(panel, 0x111, confirm, control(confirm))
        assert enabled(2160) and read(2163) == notice

    def leave_and_return():
        ui.message(window, 0x111, 117)
        ui.wait(lambda: not ui.u.IsWindowVisible(panel))
        no_accounts()
        ui.message(window, 0x111, 129)
        ui.wait(lambda: visible(2164))
        no_accounts()

    def storage(command):
        server.stdin.write(command + '\n')
        server.stdin.flush()
        assert ui.readline(server.stdout) == 'OK'

    stage('sender_login')
    login(SENDER, sender)
    passed()
    stage('self_blocked')
    select(1)
    assert not enabled(2161)
    lookup(sender, SENDER, recipient, RECIPIENT)
    assert 'This is your own profile.' in read(2164) and not enabled(2161)
    # Guard against a command reaching the handler even while the button is disabled.
    ui.message(panel, 0x111, 2161, control(2161))
    assert enabled(2160) and 'User found' in read(2163)
    passed()
    stage('lookup_public_only')
    find_recipient()
    passed()
    stage('edit_invalidates_send')
    ui.put(control(2120), 'missing-friends-ui')
    assert not enabled(2161)
    no_accounts()
    passed()
    stage('missing_user_blocked')
    click(2160)
    done('User not found')
    assert not enabled(2161)
    no_accounts()
    passed()
    stage('storage_error_clears_target')
    find_recipient()
    storage('reject-storage')
    try:
        send('The service could not process friend requests. Try again later.')
        no_accounts()
    finally:
        storage('accept-storage')
    passed()
    stage('request_sent')
    find_recipient()
    send('Friend request sent. Waiting for a response.')
    passed()
    stage('duplicate_pending')
    find_recipient()
    send('Your friend request is already pending.')
    passed()
    stage('sender_inbox_empty')
    inbox(True)
    passed()
    stage('sender_logout')
    logout()
    passed()
    stage('recipient_login')
    login(RECIPIENT, recipient)
    passed()
    stage('one_incoming_public_only')
    inbox(False)
    passed()
    stage('navigation_clears_inbox')
    leave_and_return()
    passed()
    stage('reverse_request_pending')
    select(1)
    lookup(sender, SENDER, recipient, RECIPIENT)
    send('This user has already sent you a friend request.')
    passed()
    stage('recipient_logout')
    inbox(False)
    logout()
    passed()
    stage('sender_relogin_empty')
    login(SENDER, sender)
    inbox(True)
    passed()
    stage('final_logout')
    logout()
    passed()

    # Reuse the pending row from the original 18 checks across fresh logins.
    stage('recipient_contacts_empty')
    login(RECIPIENT, recipient)
    contacts()
    passed()
    stage('decision_requires_selection')
    inbox(False)
    for button in (accept, reject):
        ui.message(panel, 0x111, button, control(button))
        assert enabled(2160) and 'Friend requests refreshed.' in read(2163)
        assert not enabled(button)
    passed()
    stage('navigation_clears_selection')
    choose_request()
    leave_and_return()
    assert 'Refresh to see incoming friend requests.' in read(2164)
    passed()
    stage('decision_storage_error_preserves_request')
    inbox(False)
    storage('reject-storage')
    try:
        decide(accept, 'The service could not process friend requests. Try again later.')
    finally:
        storage('accept-storage')
    contacts()
    inbox(False)
    passed()
    stage('reject_clears_inbox')
    decide(reject, 'Friend request rejected.')
    inbox(True)
    passed()
    stage('rejected_pair_not_contacts')
    contacts()
    logout()
    login(SENDER, sender)
    contacts()
    passed()
    stage('sender_can_reapply')
    select(1)
    find_recipient()
    send('Friend request sent. Waiting for a response.')
    logout()
    passed()
    stage('accept_new_request')
    login(RECIPIENT, recipient)
    inbox(False)
    decide(accept, 'Friend request accepted.')
    inbox(True)
    passed()
    stage('recipient_contact_public_only')
    contacts(sender)
    passed()
    stage('navigation_clears_contacts')
    leave_and_return()
    assert 'Refresh to see your contacts.' in read(2164)
    passed()
    stage('recipient_already_friends')
    select(1)
    lookup(sender, SENDER, recipient, RECIPIENT)
    send('You are already friends.')
    passed()
    stage('recipient_contacts_logout')
    contacts(sender)
    logout()
    passed()
    stage('sender_contact_public_only')
    login(SENDER, sender)
    inbox(True)
    contacts(recipient)
    passed()
    stage('sender_already_friends')
    select(1)
    find_recipient()
    send('You are already friends.')
    passed()
    stage('sender_contacts_logout')
    contacts(recipient)
    logout()
    passed()

    # Keep the original pair. The generated recipient ID can sort before or
    # after the 101 synthetic peers. Compare every displayed field, in order.
    stage('paging_fixture_ready')
    storage('seed-contacts ' + sender)
    rows = [(f'page-peer-{i:03}', f'Page User {i:03}') for i in range(101)]
    rows.append((recipient, RECIPIENT[2]))
    rows.sort(key=lambda row: row[0].encode('ascii'))
    assert len({peer for peer, _ in rows}) == 102
    login(SENDER, sender)
    select(3)
    contacts_cleared()
    passed()

    def check_page_content(number, expected_rows, notice):
        done(notice)
        assert visible(2163) and read(2163) == notice
        start = 100 * (number - 1)
        page = expected_rows[start:start + 100]
        unselected_contacts(len(page))
        expected = '\r\n\r\n'.join(name + '\r\nUser ID\r\n' + peer for peer, name in page)
        assert visible(2164) and read(2164) == expected, 'Contact page content or order mismatch'
        assert not visible(2162)
        assert visible(previous) and read(previous) == 'Previous page' and enabled(previous) == (number > 1)
        report.setdefault('verified_page_sizes', []).append(len(page))

    def check_page(number, expected_rows=rows):
        notice = 'Contacts refreshed. Page 1.' if number == 1 else 'Next page loaded. Page 2.'
        check_page_content(number, expected_rows, notice)
        assert visible(2161) and read(2161) == 'Next page' and enabled(2161) == (number == 1)

    stage('first_page_exact_100')
    click(2160)
    check_page(1)
    passed()
    stage('last_page_exact_2_and_stop')
    # A pending removal on the old page must not carry over to a new row.
    start_removal(*rows[1], index=1)
    click(2161)
    check_page(2)
    stale_confirm_ignored()
    # A direct command on the disabled Next button must leave the last page intact.
    ui.message(panel, 0x111, 2161, control(2161))
    assert enabled(2160)
    check_page(2)
    passed()
    stage('refresh_restarts_page_one')
    click(2160)
    check_page(1)
    passed()
    stage('page_error_clears_cursor')
    storage('reject-storage')
    try:
        click(2161)
        done('Could not load contacts. Try again later.')
        contacts_cleared()
    finally:
        storage('accept-storage')
    passed()
    stage('paging_recovers_after_refresh')
    click(2160)
    check_page(1)
    click(2161)
    check_page(2)
    passed()
    stage('section_clears_cursor')
    select(2)
    no_accounts()
    select(3)
    contacts_cleared()
    click(2160)
    check_page(1)
    passed()
    stage('navigation_clears_cursor')
    leave_and_return()
    contacts_cleared()
    click(2160)
    check_page(1)
    passed()
    stage('logout_and_other_account_isolation')
    logout()
    login(RECIPIENT, recipient)
    contacts(sender)
    logout()
    passed()

    # Only the recipient has exactly one contact. Removing that relationship
    # must leave all 101 unrelated contacts on the sender's two pages intact.
    stage('removal_requires_selection')
    login(RECIPIENT, recipient)
    contacts(sender)
    ui.message(panel, 0x111, remove, control(remove))
    unselected_contacts(1)
    stale_confirm_ignored()
    passed()
    stage('cancel_preserves_contact')
    start_removal(sender, SENDER[2])
    click(cancel)
    assert read(2163) == 'Cancelled.'
    stale_confirm_ignored()
    refresh_contacts(sender)
    passed()
    stage('refresh_discards_confirmation')
    start_removal(sender, SENDER[2])
    refresh_contacts(sender)
    stale_confirm_ignored()
    passed()
    stage('navigation_discards_confirmation')
    start_removal(sender, SENDER[2])
    leave_and_return()
    contacts_cleared()
    stale_confirm_ignored()
    refresh_contacts(sender)
    passed()
    stage('removal_storage_error_preserves_contact')
    start_removal(sender, SENDER[2])
    storage('reject-storage')
    try:
        click(confirm)
        done('Could not remove contact. Refresh to try again.')
        contacts_cleared()
    finally:
        storage('accept-storage')
    stale_confirm_ignored()
    refresh_contacts(sender)
    passed()
    stage('confirmed_removal_clears_selection')
    start_removal(sender, SENDER[2])
    click(confirm)
    done('Contact removed. Refresh to see your contacts.')
    contacts_cleared()
    stale_confirm_ignored()
    passed()
    stage('recipient_refresh_empty_after_removal')
    refresh_contacts()
    logout()
    passed()
    stage('sender_refresh_keeps_all_other_contacts')
    login(SENDER, sender)
    remaining = [row for row in rows if row[0] != recipient]
    assert len(remaining) == 101
    select(3)
    contacts_cleared()
    click(2160)
    check_page(1, remaining)
    # Simulate a mismatched selection despite the disabled picker. Neither
    # the originally confirmed row nor the replacement may be removed.
    start_removal(*remaining[0])
    assert ui.message(control(contact_list), 0x14E, 1) == 1
    click(confirm)
    contacts_cleared()
    stale_confirm_ignored()
    click(2160)
    check_page(1, remaining)
    click(2161)
    check_page(2, remaining)
    passed()
    stage('reapply_after_removal')
    select(1)
    find_recipient()
    send('Friend request sent. Waiting for a response.')
    logout()
    passed()
    stage('new_request_pending_only')
    login(RECIPIENT, recipient)
    inbox(False)
    contacts()
    logout()
    passed()

    # Compare temporary room and participant IDs in memory only. Never send
    # Join, Dial or any capture command. A passive listener catches even a
    # short-lived connection attempt to the configured TCP signaling endpoint.
    def studio(i):
        handle = ui.u.GetDlgItem(window, i)
        assert ui.owned(handle)
        return handle

    join, host, room, identity, end_call = map(studio, (114, 115, 116, 118, 123))
    original_room = 'fixture-manual-room'
    manual_alias = 'manual-test-alias'
    default_alias = f'studio-{process.pid}'
    incoming, outgoing = '[Incoming call] ', '[Invite sent] '
    page, index = divmod(rows.index((recipient, RECIPIENT[2])), 100)

    def load_sender_page(prefix=''):
        expected = [(peer, prefix + name if peer == recipient else name) for peer, name in rows]
        click(2160)
        check_page(1, expected)
        if page:
            click(2161)
            check_page(2, expected)

    def choose_invitee(peer, name, position=0, prefix=''):
        select(position, contact_list)
        assert read(contact_list) == prefix + name + '  (' + peer + ')'
        assert visible(invite) and enabled(invite)
        assert read(invite) == ('Open invite' if prefix else 'Invite to call')

    def ignored_invite():
        notice = read(2163)
        ui.message(panel, 0x111, invite, control(invite))
        assert visible(2160) and enabled(2160) and read(2163) == notice
        assert ui.text(room) == original_room and ui.text(identity) == default_alias

    def check_offline_call_view():
        assert not wait_sockets([probe], [], [], .3)[0], 'Unexpected signaling connection'
        assert all(ui.u.IsWindowVisible(h) and ui.u.IsWindowEnabled(h) for h in (join, host, room, identity))
        assert ui.text(host) == endpoint and ui.u.IsWindowVisible(end_call)
        assert ui.text(join) == 'Join room' and ui.message(studio(119), 0x146) == 0
        assert all(not ui.u.IsWindowEnabled(studio(i)) for i in (119, 120, 121, 122, 125))
        assert [ui.text(studio(i)) for i in (101, 102, 124)] == ['Start camera', 'Start microphone', 'Share screen']

    def return_to_contacts():
        ui.message(window, 0x111, 129)
        ui.wait(lambda: visible(2164))
        contacts_cleared()

    def open_invite(*, stay_in_call_view=False):
        click(invite)
        ui.wait(lambda: not ui.u.IsWindowVisible(panel) and ui.u.IsWindowVisible(join))
        no_accounts()
        check_offline_call_view()
        assert ui.u.IsWindowEnabled(end_call) and ui.text(end_call) == 'Clear setup'
        values = ui.text(room), ui.text(identity)
        assert all(re.fullmatch('[0-9a-f]{32}', value) for value in values)
        assert len({sender, recipient, *values}) == 4
        if not stay_in_call_view:
            return_to_contacts()
        return values

    def check_restored(alias=default_alias):
        assert ui.text(room) == original_room and ui.text(identity) == alias
        assert ui.text(host) == endpoint and ui.text(join) == 'Join room'
        assert not ui.u.IsWindowEnabled(end_call) and ui.text(end_call) == 'End call'

    with socket.socket() as probe:
        probe.bind(('127.0.0.1', 0))
        probe.listen(1)
        endpoint = f'127.0.0.1:{probe.getsockname()[1]}'
        stage('call_pair_reaccepted')
        login(RECIPIENT, recipient)
        inbox(False)
        decide(accept, 'Friend request accepted.')
        contacts(sender)
        logout()
        login(SENDER, sender)
        ui.message(window, 0x111, 117)  # Video calls
        if not ui.u.IsWindowVisible(host):
            ui.message(window, 0x111, 128)  # Connection settings
        assert ui.u.IsWindowVisible(host)
        ui.put(host, endpoint)
        ui.put(room, original_room)
        check_restored()
        ui.message(window, 0x111, 128)
        assert not ui.u.IsWindowVisible(host)  # The invitation must reveal it again.
        ui.message(window, 0x111, 129)
        select(3)
        contacts_cleared()
        load_sender_page()
        passed()

        stage('invite_requires_current_selection')
        ignored_invite()
        choose_invitee(recipient, RECIPIENT[2], index)
        # A native combo selection that no longer matches the selected row
        # must not target either user, even if WM_COMMAND is delivered.
        other = 0 if index else 1
        assert ui.message(control(contact_list), 0x14E, other) == other
        ignored_invite()
        load_sender_page()
        passed()
        stage('removal_prompt_blocks_invite')
        start_removal(recipient, RECIPIENT[2], index)
        ignored_invite()
        click(cancel)
        assert enabled(invite) and read(2163) == 'Cancelled.'
        passed()
        stage('invite_storage_failure_stays_offline')
        storage('reject-storage')
        try:
            click(invite)
            done('Could not open call invite. Refresh to try again.')
            contacts_cleared()
            check_restored()
        finally:
            storage('accept-storage')
        load_sender_page()
        passed()

        stage('sender_prepares_call')
        choose_invitee(recipient, RECIPIENT[2], index)
        shared_room, sender_alias = open_invite()
        passed()
        stage('sender_reopens_same_invite')
        # Manually changing the alias cancels local preparation. This ensures
        # reopening really restores both fields from the same invitation.
        ui.message(window, 0x111, 117)
        assert ui.u.IsWindowVisible(identity)
        ui.put(identity, manual_alias)
        check_restored(manual_alias)
        return_to_contacts()
        load_sender_page(outgoing)
        choose_invitee(recipient, RECIPIENT[2], index, outgoing)
        assert open_invite(stay_in_call_view=True) == (shared_room, sender_alias)
        passed()
        stage('sender_clears_setup')
        ui.message(end_call, 0xF5)  # BM_CLICK on the visible, enabled Clear setup button
        check_restored(manual_alias)
        check_offline_call_view()
        passed()
        stage('sender_reopens_after_clear')
        return_to_contacts()
        load_sender_page(outgoing)
        choose_invitee(recipient, RECIPIENT[2], index, outgoing)
        assert open_invite() == (shared_room, sender_alias)
        passed()
        stage('sender_logout_clears_call')
        logout()
        check_restored()
        passed()
        stage('recipient_refresh_shows_incoming_only')
        login(RECIPIENT, recipient)
        check_restored()
        select(3)
        contacts_cleared()
        refresh_contacts(sender, incoming)
        choose_invitee(sender, SENDER[2], prefix=incoming)
        passed()
        stage('recipient_opens_same_room_distinct_alias')
        recipient_room, recipient_alias = open_invite()
        assert recipient_room == shared_room and recipient_alias != sender_alias
        passed()
        stage('recipient_logout_clears_call')
        logout()
        check_restored()
        passed()

        stage('removed_contact_cannot_reopen')
        login(RECIPIENT, recipient)
        select(3)
        refresh_contacts(sender, incoming)
        choose_invitee(sender, SENDER[2], prefix=incoming)
        assert open_invite() == (shared_room, recipient_alias)
        refresh_contacts(sender, incoming)
        start_removal(sender, incoming + SENDER[2])
        click(confirm)
        done('Contact removed. Refresh to see your contacts.')
        contacts_cleared()
        check_restored()
        refresh_contacts()
        ignored_invite()
        logout()
        passed()
        stage('new_relationship_has_no_old_invite')
        login(SENDER, sender)
        select(1)
        find_recipient()
        send('Friend request sent. Waiting for a response.')
        logout()
        login(RECIPIENT, recipient)
        inbox(False)
        decide(accept, 'Friend request accepted.')
        contacts(sender)
        choose_invitee(sender, SENDER[2])
        passed()
        stage('new_invite_uses_fresh_room_and_alias')
        fresh_room, fresh_alias = open_invite()
        assert len({shared_room, sender_alias, recipient_alias, fresh_room, fresh_alias}) == 5
        logout()
        check_restored()
        passed()
        stage('no_signaling_connection')
        assert not wait_sockets([probe], [], [], .3)[0]
        passed()

        def ignored_previous(source=previous, notification=0):
            def snapshot():
                return (read(2163), read(2164), read(contact_list), visible(confirm), visible(cancel),
                        enabled(2161), enabled(previous), ui.message(control(contact_list), 0x147))

            before = snapshot()
            ui.message(panel, 0x111, (notification << 16) | previous, control(source) if source else 0)
            assert enabled(2160) and snapshot() == before

        def check_pager_page(number, expected_rows, *, back=False):
            if back:
                notice = f'Previous page loaded. Page {number}.'
            else:
                notice = 'Contacts refreshed. Page 1.' if number == 1 else f'Next page loaded. Page {number}.'
            check_page_content(number, expected_rows, notice)
            assert visible(2161) and read(2161) == 'Next page' and enabled(2161) == (number * 100 < len(expected_rows))

        def paging_layout():
            def bounds(handle):
                result = ui.w.RECT()
                assert ui.owned(handle) and ui.u.GetWindowRect(handle, ctypes.byref(result))
                return result

            outer = bounds(panel)
            boxes = [bounds(control(i)) for i in (2160, previous, 2161, contact_list, invite, remove)]
            for i, r in enumerate(boxes):
                assert outer.left <= r.left < r.right <= outer.right
                assert outer.top <= r.top < r.bottom <= outer.bottom
                for other in boxes[:i]:
                    assert (r.right <= other.left or other.right <= r.left or
                            r.bottom <= other.top or other.bottom <= r.top)
            assert boxes[1].right <= boxes[2].left or boxes[1].bottom <= boxes[2].top
            if enabled(previous) and enabled(2161):
                ui.u.GetNextDlgTabItem.argtypes = [ui.w.HWND, ui.w.HWND, ui.w.BOOL]
                ui.u.GetNextDlgTabItem.restype = ui.w.HWND
                for first, second in ((2160, previous), (previous, 2161)):
                    assert ui.u.GetNextDlgTabItem(panel, control(first), False) == control(second)
                    assert ui.u.GetNextDlgTabItem(panel, control(second), True) == control(first)

        # Give this scenario its own account and rate-limit budget. Neither member
        # of the original pair gains or loses any contacts in the three-page test.
        stage('previous_unloaded_and_layout')
        pager = ui.register(report['loopback_port'], *PAGER)
        assert pager not in (sender, recipient)
        storage('seed-previous-pages')
        complete = [(f'page-peer-{i:03}', f'Page User {i:03}') for i in range(202)]
        initial = complete[:150] + complete[151:]
        login(PAGER, pager)
        select(3)
        contacts_cleared()
        paging_layout()
        ignored_previous()
        passed()

        stage('previous_first_page_blocked')
        click(2160)
        check_pager_page(1, initial)
        start_removal(*initial[0])
        ignored_previous()  # A disabled command must not dismiss a legitimate prompt.
        assert visible(confirm) and visible(cancel)
        click(cancel)
        passed()

        stage('previous_three_pages')
        click(2161)
        check_pager_page(2, initial)
        paging_layout()
        ignored_previous(notification=1)  # Not BN_CLICKED.
        ignored_previous(source=2161)     # Wrong control.
        ignored_previous(source=None)     # No button origin.
        click(2161)
        check_pager_page(3, initial)
        passed()

        stage('previous_reloads_changed_page')
        start_removal(*initial[200])
        storage('insert-previous-contact')  # The old second page is now out of date.
        assert visible(previous) and enabled(previous)
        ui.message(control(previous), 0xF5)  # BM_CLICK on the actual Previous button.
        check_pager_page(2, complete, back=True)
        stale_confirm_ignored()
        passed()

        stage('previous_returns_to_first_and_forwards')
        start_removal(*complete[150], index=50)
        click(previous)
        check_pager_page(1, complete, back=True)
        stale_confirm_ignored()
        ignored_previous()
        click(2161)
        check_pager_page(2, complete)
        click(2161)
        check_pager_page(3, complete)
        click(previous)
        check_pager_page(2, complete, back=True)
        passed()

        stage('previous_empty_tail_recovers')
        storage('empty-previous-tail')  # The two remaining peers disappear after page 2 was shown.
        click(2161)
        done('Next page loaded. Page 3.')
        assert read(2164) == 'No contacts on this page. Go back one page or refresh.'
        unselected_contacts(0)
        assert not enabled(2161) and enabled(previous)
        click(previous)
        remaining_pages = complete[:200]
        check_pager_page(2, remaining_pages, back=True)
        passed()

        stage('previous_error_clears_history')
        start_removal(*remaining_pages[100])
        storage('reject-storage')
        try:
            click(previous)
            done('Could not load contacts. Try again later.')
            contacts_cleared()
            ignored_previous()
            stale_confirm_ignored()
        finally:
            storage('accept-storage')
        passed()

        stage('previous_refresh_and_navigation_reset')
        click(2160)
        check_pager_page(1, remaining_pages)
        click(2161)
        check_pager_page(2, remaining_pages)
        click(2160)
        check_pager_page(1, remaining_pages)
        ignored_previous()
        click(2161)
        check_pager_page(2, remaining_pages)
        leave_and_return()
        contacts_cleared()
        ignored_previous()
        passed()

        stage('previous_late_click_ignored_in_profile')
        click(2160)
        check_pager_page(1, remaining_pages)
        click(2161)
        check_pager_page(2, remaining_pages)
        old_button = control(previous)
        select(0)
        assert not visible(previous) and visible(2162) and read(2162) == 'Delete account'
        assert not visible(confirm) and not visible(cancel)
        before = read(2163), read(2164)
        # Deliver only the old pagination notification, never a profile action.
        ui.message(panel, 0x111, previous, old_button)
        assert not visible(confirm) and not visible(cancel) and enabled(2165)
        assert (read(2163), read(2164)) == before
        select(3)
        contacts_cleared()
        passed()

        stage('previous_logout_isolation')
        click(2160)
        check_pager_page(1, remaining_pages)
        click(2161)
        check_pager_page(2, remaining_pages)
        logout()
        login(RECIPIENT, recipient)
        select(3)
        contacts_cleared()
        ignored_previous()
        logout()
        assert not wait_sockets([probe], [], [], .3)[0]
        passed()

    assert ui.owned(window) and ui.u.PostMessageW(window, 0x10, 0, 0)
    assert process.wait(timeout=8) == 0
    report['studio_closed'] = True


def driver(binary, work, job_name):
    # The controller sends the permit only after Job assignment. Check specific membership too.
    if not job_name.startswith(PREFIX) or sys.stdin.buffer.readline(64) != PERMIT:
        return 2
    kernel = jobs.kernel
    handle = kernel.OpenJobObjectW(4, False, job_name)
    if not handle:
        return 2
    try:
        member = jobs.w.BOOL()
        if not kernel.IsProcessInJob(kernel.GetCurrentProcess(), handle, ctypes.byref(member)) or not member.value:
            return 2
    finally:
        kernel.CloseHandle(handle)
    profile = Path(os.environ['TEMP']).resolve().parent
    assert profile.parent == work and profile.name.startswith('private-')
    report = dict(status='running', in_owned_job=True, checks=[])
    evidence = work / 'driver.json'

    def save():
        evidence.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')

    def stage(name):
        report['stage'] = name
        save()

    def passed():
        report['checks'].append(report['stage'])
        save()

    stage('isolated_accounts')
    env = dict(os.environ, LUMALIVE_AUTH_BIND_ADDRESS='127.0.0.1', LUMALIVE_AUTH_ENV='test',
               LUMALIVE_UI_LANGUAGE='en-US', LUMALIVE_AUTH_TLS_CA_FILE='', LUMALIVE_AUTH_TLS_CERT_FILE='',
               LUMALIVE_AUTH_TLS_KEY_FILE='')
    fixture = binary.with_name('luma_account_ui_fixture.exe')
    process = server = None
    try:
        with socket.socket() as reservation:
            reservation.bind(('127.0.0.1', 0))
            port = reservation.getsockname()[1]
        fixture_env = dict(env, LUMALIVE_TEST_PAGING='1', LUMALIVE_TEST_PREVIOUS_PAGE='1')
        server = subprocess.Popen([str(fixture), str(port)], cwd=ROOT, env=fixture_env, stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  text=True, creationflags=subprocess.CREATE_NO_WINDOW)
        assert int(ui.readline(server.stdout)) == port and server.poll() is None
        report['loopback_port'] = port
        sender = ui.register(port, *SENDER)
        recipient = ui.register(port, *RECIPIENT)
        assert sender != recipient
        passed()
        stage('starting_studio')
        settings = profile / 'account-connection.conf'
        settings.write_text(f'LumaLiveAccountConnection 1\nhost=127.0.0.1\nport={port}\n', encoding='utf-8')
        env['LUMALIVE_ACCOUNT_SETTINGS_PATH'] = str(settings)
        startup = subprocess.STARTUPINFO()
        startup.dwFlags = subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = ui.SW_HIDE
        process = subprocess.Popen([str(binary), '--account'], cwd=ROOT, env=env, startupinfo=startup,
                                   stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        ui.CLIENT_PID = process.pid
        exercise(process, server, sender, recipient, report, stage, passed)
        server.stdin.close()
        assert server.wait(timeout=8) == 0
        report['status'] = 'passed'
    except Exception as error:
        # Never persist UI data, fixture frames, credentials, or raw exceptions.
        report.update(status='failed', error_type=type(error).__name__)
        frame = error.__traceback__
        while frame:
            if Path(frame.tb_frame.f_code.co_filename).resolve() == SCRIPT:
                report['driver_line'] = frame.tb_lineno
            frame = frame.tb_next
        if isinstance(error, OSError):
            report['os_error'] = getattr(error, 'winerror', None) or error.errno
    finally:
        for child in (process, server):
            if child is not None and child.poll() is None:
                child.terminate()
                child.wait(timeout=5)
        if server:
            server.stdin.close()
            server.stdout.close()
        report['children_exited'] = all(p is None or p.poll() is not None for p in (process, server))
        save()
    return 0 if report['status'] == 'passed' else 1


def run(binary, work):
    started = time.monotonic()
    fixture = binary.with_name('luma_account_ui_fixture.exe')
    source = ROOT / 'LumaLive/client/ui/studio-preview/src'
    inputs = (binary, fixture, SCRIPT, Path(ui.__file__), Path(jobs.__file__),
              SCRIPT.with_name('run_account_lookup_ui.py'), source / 'AccountPanel.cpp', source / 'StudioPreview.cpp',
              source.parent / 'include/AccountPanel.hpp', source.parent / 'include/PreviewCall.hpp',
              ROOT / 'LumaLive/client/account/include/IAccountService.hpp',
              ROOT / 'LumaLive/server/auth/include/IAuthStore.hpp',
              source.parent / 'tests/AccountUiFixture.cpp', ROOT / 'LumaLive/client/account/src/AccountService.cpp',
              ROOT / 'LumaLive/shared/contracts/auth/AuthWire.hpp', ROOT / 'LumaLive/server/auth/src/AuthServiceImpl.cpp',
              ROOT / 'LumaLive/server/auth/src/AuthStore.cpp')
    profile = work / ('private-' + uuid.uuid4().hex)
    result = dict(status='failed', started_utc=datetime.now(timezone.utc).isoformat(), timeout_seconds=TIMEOUT,
                  timed_out=False, job_empty=False, private_profile_removed=False)
    profile.mkdir()
    try:
        result['sha256_before'] = hashes(inputs)
        for name in ('Local', 'Roaming', 'Temp', 'Cache'):
            (profile / name).mkdir()
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith(('LUMALIVE_', 'OPENAI_', 'ANTHROPIC_'))}
        env.update(TEMP=str(profile / 'Temp'), TMP=str(profile / 'Temp'), LOCALAPPDATA=str(profile / 'Local'),
                   APPDATA=str(profile / 'Roaming'), XDG_CACHE_HOME=str(profile / 'Cache'), PYTHONDONTWRITEBYTECODE='1')
        job_name = PREFIX + uuid.uuid4().hex
        command = [sys.executable, '-B', str(SCRIPT), str(binary), '--evidence-dir', str(work), '--owned-job', job_name]
        with subprocess.Popen(command, cwd=ROOT, env=env, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW) as process:
            job = jobs.child_job(process, job_name)
            try:
                process.communicate(PERMIT, timeout=TIMEOUT)
                result['driver_exit_code'] = process.returncode
            finally:
                try:
                    jobs.terminate_startup(job, process, timeout=10)
                    result['job_empty'] = True
                finally:
                    jobs.kernel.CloseHandle(job)
        result['sha256_after'] = hashes(inputs)
        report = json.loads((work / 'driver.json').read_text(encoding='utf-8'))
        result.update(stage=report.get('stage'), checks=report.get('checks', []))
        assert result['sha256_before'] == result['sha256_after']
        assert result['driver_exit_code'] == 0 and report['status'] == 'passed'
        assert report['in_owned_job'] and report['studio_closed'] and report['children_exited']
        assert tuple(report['checks']) == EXPECTED
        result['status'] = 'passed'
    except Exception as error:
        result.update(error_type=type(error).__name__, timed_out=isinstance(error, subprocess.TimeoutExpired))
    finally:
        try:
            remove_profile(profile, work)
            result['private_profile_removed'] = True
        except Exception as error:
            result.update(status='failed', cleanup_error=type(error).__name__)
        result['elapsed_seconds'] = round(time.monotonic() - started, 3)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path, help='luma_studio.exe with luma_account_ui_fixture.exe beside it')
    parser.add_argument('--evidence-dir', type=Path, help='New or empty D: directory')
    parser.add_argument('--owned-job', help=argparse.SUPPRESS)
    args = parser.parse_args()
    if sys.version_info < (3, 12) or not __debug__:
        parser.error('Use Python 3.12+ with assertions enabled')
    binary = args.binary.resolve()
    work = (args.evidence_dir or DEFAULT_WORK / ('run-' + uuid.uuid4().hex)).resolve()
    if any(p.drive.lower() != 'd:' for p in (ROOT, work, binary)) or binary.name.lower() != 'luma_studio.exe':
        parser.error('Project, luma_studio.exe and evidence must be on D')
    if args.owned_job:
        return driver(binary, work, args.owned_job)
    work.mkdir(parents=True, exist_ok=True)
    if any(work.iterdir()):
        parser.error('Choose a new evidence directory to preserve previous results')
    summary = work / 'summary.json'
    with summary.open('x', encoding='utf-8') as output:
        result = run(binary, work)
        json.dump(result, output, indent=2)
        output.write('\n')
    print(json.dumps(dict(status=result['status'], summary=str(summary), checks=len(result.get('checks', [])),
                          stage=result.get('stage'), error=result.get('error_type') or result.get('cleanup_error'))))
    return 0 if result['status'] == 'passed' else 1


if __name__ == '__main__':
    raise SystemExit(main())
