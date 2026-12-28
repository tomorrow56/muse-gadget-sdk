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
        code = """
#include <stdio.h>
#include <string.h>
""" + header[header.index('#define MUSE_CHAT_NODE_MAX'):header.index('#define MUSE_CHAT_WAV_HEADER')] + """
int main(int argc, char **argv) {
    char head[MUSE_NOTE_HEAD_MAX];
    size_t head_len = muse_note_head_session(head, sizeof(head), "test-node", argv[1]);
    if (!head_len) return 1;
    fwrite(head, 1, head_len, stdout);
    fputs(MUSE_CHAT_NOTE_TAIL, stdout);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'note'
            subprocess.run(['c++', '-x', 'c++', '-', '-o', exe], input=code, text=True, check=True)
            for destination in ('', 'test-1-A', 'd455911d-01ef-4845-a5a3-8377e9866f49'):
                body = json.loads(subprocess.check_output([exe, destination]))
                self.assertEqual(body.get('session_id'), destination or None)
                self.assertEqual(body['node_id'], 'test-node')
                self.assertEqual(body['items'][0]['mime_type'], 'audio/wav')
            for bad in ('!', 'test_1', 'x' * 37):
                self.assertNotEqual(subprocess.run([exe, bad]).returncode, 0)
