#!/usr/bin/env python3
# NWC_TOOL naming no player, from a peer that has unlocked none.
# player_nr = PLAYER_UNOWNED, or any number past it, skips the unlock
# check in nwc_tool_t::clone, and do_command then called the tool with
# player == NULL.  Only TOOL_ADD_MESSAGE may come from nobody.
# Each packet goes to a fresh server, so one crash fails one case only.

import socket
import struct
import unittest

from . import wire
from .test_tool import build

GENERAL_TOOL = 0x1000
SIMPLE_TOOL = 0x2000
PLAYER_UNOWNED = 15

# Tools that crashed the server, each in the phase a client sends it:
# init for simple tools, work for general tools.
TOOLS = [
    ("TOOL_RAISE_LAND", 2 | GENERAL_TOOL, False),
    ("TOOL_SETSLOPE", 4 | GENERAL_TOOL, False),
    ("TOOL_HEADQUARTER", 27 | GENERAL_TOOL, False),
    ("TOOL_PAUSE", 0 | SIMPLE_TOOL, True),
    ("TOOL_UNDO", 4 | SIMPLE_TOOL, True),
]


def map_counter(srv: wire.Server) -> int:
    """map_counter from the NWC_STEP the server sends every socket.
    A world command with any other value is dropped unexecuted."""
    with socket.create_connection(("127.0.0.1", srv.port), timeout=2.0) as s:
        for pkt_id, body in wire.read_packets(s, timeout=3.0):
            if pkt_id == wire.NWC_STEP:
                return struct.unpack_from("<I", body, 8)[0]
    raise AssertionError("no NWC_STEP from server")


class ToolPlayerTest(unittest.TestCase):

    def check_tools(self, player_nr: int) -> None:
        for name, tool_id, init in TOOLS:
            with self.subTest(tool=name, init=init), wire.Server() as srv:
                # exec=0: the server clones and broadcasts the command
                # itself.  SETSLOPE reads its slope from default_param.
                wire.assert_heartbeat(srv, build(
                    our_client_id=0, exec_flag=False,
                    map_counter=map_counter(srv),
                    tool_id=tool_id, player_nr=player_nr, init=init,
                    pos_x=8, pos_y=8, default_param=b"1"))

    def test_unowned_player(self):
        self.check_tools(PLAYER_UNOWNED)

    def test_out_of_range_player(self):
        self.check_tools(0xFF)
