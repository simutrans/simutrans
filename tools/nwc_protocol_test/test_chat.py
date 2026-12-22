#!/usr/bin/env python3
# NWC_CHAT as a slot with no company, which the join unlocks.  The
# server must relay it as unowned; it used to crash naming the slot's
# company in its chat log.

import socket
import struct
import unittest

from . import wire


# src/simutrans/simconst.h
PLAYER_UNOWNED = 15


# nwc_chat_t wire layout, per network_cmd_ingame.cc:nwc_chat_t::rdwr.
def build(*, our_client_id: int, player_nr: int, message: bytes) -> bytes:
    body = struct.pack("<I", our_client_id)
    body += struct.pack("<H", len(message)) + message
    body += struct.pack("<B", player_nr)
    body += struct.pack("<H", 0) * 2                         # clientname, destination
    body += struct.pack("<Bhh", 0, -1, -1)                   # channel_nr, pos
    return wire.pack_header(wire.NWC_CHAT, body)


def parse(body: bytes) -> tuple[bytes, int]:
    """(message, player_nr) of a chat message the server relays."""
    n = struct.unpack_from("<H", body, 4)[0]
    return body[6:6 + n], body[6 + n]


class ChatTest(wire.ServerTestCase, unittest.TestCase):

    def test_chat_as_empty_slot(self):
        """Slot 5 has no company on the starter map."""
        with socket.create_connection(("127.0.0.1", self.srv.port),
                                      timeout=2.0) as s:
            client_id = wire.join(s)
            sent = b"hello"
            s.sendall(build(our_client_id=client_id, player_nr=5,
                            message=sent))
            relayed = [parse(body) for pkt_id, body
                       in wire.read_packets(s, timeout=3.0, max_packets=64)
                       if pkt_id == wire.NWC_CHAT]
        # the server also announces the join in a chat message of its own
        players = [player_nr for message, player_nr in relayed
                   if message == sent]
        self.assertEqual(players, [PLAYER_UNOWNED], "stderr tail:\n"
                         + self.srv.read_stderr_tail())
        self.assertTrue(self.srv.alive(), "server died; stderr tail:\n"
                        + self.srv.read_stderr_tail())


if __name__ == "__main__":
    unittest.main()
