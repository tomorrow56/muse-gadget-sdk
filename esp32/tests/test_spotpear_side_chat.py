"""Check the JSON preceding streamed audio without contacting Muse."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest


class SideChat(unittest.TestCase):
    def test_supported_board_feature_gates(self):
        root = Path(__file__).resolve().parents[1] / 'components/muse'
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            (directory / 'esp_err.h').write_text('typedef int esp_err_t;\n')
            for board in ('HU086', 'SPOTPEAR_ESP32_AI_128', 'WXM_WG1200'):
                for voice in (0, 1):
                    with self.subTest(board=board, voice=voice):
                        (directory / 'sdkconfig.h').write_text(
                            f'#define CONFIG_MUSE_BOARD_{board} 1\n#define CONFIG_MUSE_VOICE_SESSION {voice}\n')
                        macros = subprocess.check_output(
                            ['cc', '-E', '-dM', '-x', 'c', '-I', tmp, '-include', str(root / 'muse_settings.h'), '/dev/null'],
                            text=True)
                        self.assertEqual('#define MUSE_SIDE_CHAT 1' in macros,
                                         bool(voice and board != 'WXM_WG1200'))

    def test_destination_persistence_and_fail_closed_reads(self):
        root = Path(__file__).resolve().parents[1] / 'components/muse'
        source = (root / 'muse_settings.c').read_text()
        begin = source.index('static char active_session[MUSE_SESSION_CAP]')
        functions = source[begin:source.index('#endif', begin)]
        begin = source.index('#if MUSE_SIDE_CHAT', source.index('esp_err_t muse_settings_init(void)'))
        boot = source[begin + len('#if MUSE_SIDE_CHAT'):source.index('#endif', begin)]
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define MUSE_SESSION_CAP 65
#define ESP_OK 0
#define ESP_ERR_NVS_NOT_FOUND 1
#define ESP_ERR_INVALID_ARG 2
#define LOCKED(code) code
static int s_nvs, read_error, set_error, commit_error;
static bool present;
static char stored[80], pending[80];
typedef int esp_err_t;
static int nvs_get_str(int handle, const char *key, char *out, size_t *size) {
    assert(!strcmp(key, "chat_session"));
    if (read_error) return read_error;
    if (!present) return ESP_ERR_NVS_NOT_FOUND;
    if (*size <= strlen(stored)) return 3;
    strcpy(out, stored); *size = strlen(stored) + 1; return ESP_OK;
}
static int nvs_set_str(int handle, const char *key, const char *value) {
    assert(!strcmp(key, "chat_session"));
    if (set_error) return set_error;
    strcpy(pending, value); return ESP_OK;
}
static int nvs_commit(int handle) {
    if (commit_error) return commit_error;
    strcpy(stored, pending); present = true; return ESP_OK;
}
''' + functions + '\nstatic void boot(void) {\n' + boot + r'''
}
int main(void) {
    boot(); assert(!*muse_active_session());
    assert(muse_save_session("hu086_side-1") == ESP_OK);
    assert(!*muse_active_session());
    boot(); assert(!strcmp(muse_active_session(), "hu086_side-1"));
    assert(muse_save_session("next_side") == ESP_OK);
    assert(!strcmp(muse_active_session(), "hu086_side-1"));
    const char *bad[] = {"!", "a/b", "bad\"id", "line\nbreak"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++)
        assert(muse_save_session(bad[i]) == ESP_ERR_INVALID_ARG);
    char long_id[66]; memset(long_id, 'x', 65); long_id[65] = 0;
    assert(muse_save_session(long_id) == ESP_ERR_INVALID_ARG);
    commit_error = 5; assert(muse_save_session("failed") == 5); commit_error = 0;
    set_error = 6; assert(muse_save_session("failed") == 6); set_error = 0;
    boot(); assert(!strcmp(muse_active_session(), "next_side"));
    read_error = 7; boot(); assert(!strcmp(muse_active_session(), "!")); read_error = 0;
    strcpy(stored, "broken!"); boot(); assert(!strcmp(muse_active_session(), "!"));
    memset(stored, 'x', 65); stored[65] = 0; boot(); assert(!strcmp(muse_active_session(), "!"));
    assert(muse_save_session("") == ESP_OK);
    boot(); assert(!*muse_active_session());
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'settings'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                            '-x', 'c', '-', '-o', exe], input=code, text=True, check=True)
            subprocess.run([exe], check=True)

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
