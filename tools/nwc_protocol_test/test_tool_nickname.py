#!/usr/bin/env python3
# Two NWC_TOOL commands from a peer that unlocked a player but never
# sent NWC_NICK.  nwc_tool_t::clone records the peer in
# company_active_clients; the second append_unique compares two
# connection_info_t whose nickname is still NULL.

import socket
import struct
import unittest

from . import wire
from .test_tool import build
from .test_auth_player import build as build_auth

GENERAL_TOOL = 0x1000
TOOL_REMOVER = 1 | GENERAL_TOOL


def map_counter(srv: wire.Server) -> int:
    """map_counter from the NWC_STEP the server sends every socket.
    A world command with any other value is dropped unexecuted."""
    with socket.create_connection(("127.0.0.1", srv.port), timeout=2.0) as s:
        for pkt_id, body in wire.read_packets(s, timeout=3.0):
            if pkt_id == wire.NWC_STEP:
                return struct.unpack_from("<I", body, 8)[0]
    raise AssertionError("no NWC_STEP from server")


class ToolNicknameTest(wire.ServerTestCase, unittest.TestCase):

    def test_two_commands_without_nickname(self):
        tool = build(our_client_id=0, exec_flag=False,
                     map_counter=map_counter(self.srv),
                     tool_id=TOOL_REMOVER, player_nr=0, pos_x=8, pos_y=8,
                     init=False)
        # unlock player 0 (no password in the starter map) on this socket
        wire.assert_heartbeat(self.srv, build_auth(player_nr=0) + tool + tool)
