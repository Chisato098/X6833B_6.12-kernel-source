# SPDX-License-Identifier: GPL-2.0-only
"""Mailbox RX can stay occupied after waking an audio TX client."""
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

with patch.object(sys, 'path', [str(Path(__file__).resolve().parent / 'dlkm')] + sys.path):
    import remote


class ReplyTest(unittest.TestCase):
    def setUp(self):
        self.peer = remote.AudioRemote()
        p = self.peer
        p.mailbox = bytearray(4096)
        p.ready = remote.register(p.mailbox, 0x110)
        p.clear = remote.register(p.mailbox, 0x10c)
        p.pending = None
        p.acks = 0

    def enqueue(self, msg):
        self.peer.audio_message(9, struct.pack('<H4BH2I', 0x8888, 26, 0x21, 0, 1, msg, 1, 6))

    def test_tx_before_previous_irq_returns(self):
        p = self.peer
        self.enqueue(1)
        p.deliver()
        first = bytes(p.mailbox)
        self.enqueue(2)
        p.deliver()
        self.assertEqual(bytes(p.mailbox), first)
        self.assertEqual(p.acks, 1)
        remote._store(p.clear, 0, 3)
        remote._store(p.ready, 0, 3)
        p.deliver()
        p.deliver()
        self.assertEqual(p.acks, 2)
        self.assertEqual(struct.unpack_from('<H4BH2I', p.mailbox, 144), (0x8888, 26, 0x12, 0, 2, 2, 1, 6))
        self.assertEqual((remote._load(p.ready, 2), remote._load(p.clear, 2)), (1, 1))

    def test_no_overwrite_or_dropped_ack(self):
        self.enqueue(1)
        with self.assertRaisesRegex(ValueError, 'overflow'):
            self.enqueue(2)
        with self.assertRaisesRegex(ValueError, 'undelivered'):
            self.peer.verify(False)
        remote._store(self.peer.ready, 2, 3)
        with self.assertRaisesRegex(ValueError, 'failed'):
            self.peer.deliver()
