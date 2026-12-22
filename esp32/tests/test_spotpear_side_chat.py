"""Check the JSON preceding streamed audio without contacting Muse."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest


class SideChat(unittest.TestCase):
    def test_voice_destination(self):
        root = Path(__file__).resolve().parents[1] / 'components/muse'
        header = (root / 'muse_chat_priv.h').read_text()
        source = (root / 'muse_chat_session.cpp').read_text()
        start = source.index('static bool open_note(void)\n{')
        code = """
#include <stdio.h>
#include <string.h>
#define MUSE_SIDE_CHAT 1
#define MUSE_SESSION_CAP 65
const char *session;
const char *muse_active_session() { return session; }
const char *muse_chat_node_id() { return "test-node"; }
""" + header[header.index('#define MUSE_CHAT_NODE_MAX'):header.index('#define MUSE_CHAT_WAV_HEADER')]
        code += source[start:source.index('    s_turn.chat_id = open_stream', start)]
        code += """
    fwrite(head, 1, head_len, stdout);
    fputs(MUSE_CHAT_NOTE_TAIL, stdout);
    return true;
}
int main(int argc, char **argv) {
    session = argv[1];
    return open_note() ? 0 : 1;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'note'
            subprocess.run(['c++', '-x', 'c++', '-', '-o', exe], input=code, text=True, check=True)
            for destination in ('', 'test_1-A', 'x' * 64):
                body = json.loads(subprocess.check_output([exe, destination]))
                self.assertEqual(body.get('session_id'), destination or None)
                self.assertEqual(body['node_id'], 'test-node')
                self.assertEqual(body['items'][0]['mime_type'], 'audio/wav')
            self.assertNotEqual(subprocess.run([exe, '!']).returncode, 0)
