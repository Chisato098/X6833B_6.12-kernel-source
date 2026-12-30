# SPDX-License-Identifier: GPL-2.0-only
import importlib.util
from pathlib import Path
import subprocess
import unittest


path = Path(__file__).parent / 'recovery/test8/rebuild.py'
spec = importlib.util.spec_from_file_location('test9_recipe', path)
recipe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(recipe)


class TestListener(unittest.TestCase):
    def test_reject_unexpected_stage(self):
        for stage in (b'', b'/^Start listening to secure world( |$)/' * 2):
            with self.assertRaises(ValueError):
                recipe.update_listener(stage)

    def test_listener_messages(self):
        program = recipe.update_listener(b'/^Start listening to secure world( |$)/ {print 1}')
        for message, expected in [
            ('Start listening to secure world', True),
            ('run: Start listening for request from STH2 [FSD2.cpp:573]', True),
            ('run: Start listening for request from STH20', False),
            ('Daemon running', False),
            ('error: run: Start listening for request from STH2', False),
        ]:
            with self.subTest(message=message):
                result = subprocess.check_output(['awk', program.decode()],
                                                 input=message + '\n', text=True)
                self.assertEqual(result.strip(), '1' if expected else '')
