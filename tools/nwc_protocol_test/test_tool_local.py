#!/usr/bin/env python3
# NWC_TOOL with a tool that acts on the machine, not on the game:
# quit, new/load/save world, start scenario.  Clients never send these,
# so a command from a peer must leave the server as it was.
# The tests look only at the server's state afterwards,
# not at whether the server passed the command on.

import socket
import struct
import unittest

from . import wire
from .test_tool import build
from .test_auth_player import build as build_auth

GENERAL_TOOL = 0x1000
SIMPLE_TOOL = 0x2000
TOOL_ADD_MESSAGE = 45 | GENERAL_TOOL
TOOL_QUIT = 17 | SIMPLE_TOOL
TOOL_LOAD_SCENARIO = 41 | SIMPLE_TOOL
TOOL_WORK_WORLD = 44 | SIMPLE_TOOL


def packets(sock: socket.socket):
    """Whole packets from `sock` as (packet_id, body), until it closes."""
    buf = b""
    while chunk := sock.recv(4096):
        buf += chunk
        while len(buf) >= wire.HEADER_SIZE:
            size, _, pkt_id = struct.unpack_from("<HHH", buf)
            if len(buf) < size:
                break
            yield pkt_id, buf[wire.HEADER_SIZE:size]
            buf = buf[size:]


def map_counter(received) -> int:
    # body offsets (test_tool.build): sync_step 4, map_counter 8, tool_id 37
    return next(struct.unpack_from("<I", body, 8)[0]
                for pkt_id, body in received if pkt_id == wire.NWC_STEP)


def send_tool(srv: wire.Server, tool_id: int, param: bytes) -> int:
    """Send `tool_id` with `param` (init, then work) as player 0, which has
    no password on the starter map, from a peer that has not joined;
    then a chat message with no text, which the server broadcasts.
    Wait for the step after the message, or for the server to close the
    connection.  Return the map counter from before."""
    with socket.create_connection(("127.0.0.1", srv.port), timeout=10.0) as s:
        received = packets(s)
        before = map_counter(received)
        s.sendall(build_auth(player_nr=0) + b"".join(
            build(our_client_id=0, exec_flag=False, player_nr=0,
                  map_counter=before, tool_id=t, default_param=p, init=init)
            for t, p, init in ((tool_id, param, True), (tool_id, param, False),
                              (TOOL_ADD_MESSAGE, b"", False))))
        message_step = None
        for pkt_id, body in received:
            if pkt_id == wire.NWC_TOOL:
                if struct.unpack_from("<H", body, 37)[0] == TOOL_ADD_MESSAGE:
                    message_step = struct.unpack_from("<I", body, 4)[0]
            elif pkt_id == wire.NWC_STEP and message_step is not None \
                    and struct.unpack_from("<I", body, 4)[0] > message_step:
                break
    return before


class ToolLocalTest(wire.ServerTestCase, unittest.TestCase):

    def assert_untouched(self, before: int):
        """The server still serves the world it had: waits for its next step."""
        self.assertTrue(self.srv.alive(),
                        "server stopped serving; stderr tail:\n"
                        + self.srv.read_stderr_tail())
        with socket.create_connection(("127.0.0.1", self.srv.port),
                                      timeout=10.0) as s:
            self.assertEqual(map_counter(packets(s)), before,
                            "server has another world")

    def test_save_world(self):
        path = self.srv.userdir / "from-peer.sve"
        before = send_tool(self.srv, TOOL_WORK_WORLD,
                          b"s" + bytes(path))
        # saving drops the connection before the file is there;
        # the server serves again once it is
        self.assert_untouched(before)
        self.assertFalse(path.exists(), "server saved the game")

    def test_load_world(self):
        before = send_tool(self.srv, TOOL_WORK_WORLD, b"l0save/empty.sve")
        self.assert_untouched(before)

    def test_load_scenario(self):
        before = send_tool(self.srv, TOOL_LOAD_SCENARIO, b"0,no-such-scenario")
        self.assert_untouched(before)

    def test_quit(self):
        before = send_tool(self.srv, TOOL_QUIT, b"")
        self.assert_untouched(before)
