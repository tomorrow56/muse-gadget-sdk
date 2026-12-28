"""Check the JSON preceding streamed audio without contacting Muse."""
import json
from pathlib import Path
import re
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

    def test_destination_persistence_and_validation(self):
        root = Path(__file__).resolve().parents[1] / 'components/muse'
        source = (root / 'muse_settings.c').read_text()

        def function(name):
            begin = 0
            while True:
                begin = source.index(name, begin)
                brace = source.index('\n{', begin)
                if ';' not in source[begin:brace]:   # a forward declaration ends ';'
                    break
                begin += len(name)
            end = source.index('\n}\n', begin)
            return source[begin:end + 3]

        code = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define MUSE_CHAT_SESSION_MAX 36
#define ESP_OK 0
#define ESP_ERR_NVS_REMOVE_FAILED 9
#define LOCKED(code) code
typedef int esp_err_t;
static size_t strlcpy(char *d, const char *src, size_t n) {
    size_t l = strlen(src);
    if (n) {
        size_t c = l < n - 1 ? l : n - 1;
        memcpy(d, src, c);
        d[c] = 0;
    }
    return l;
}
static struct { char chat_sid[MUSE_CHAT_SESSION_MAX + 1], side_sid[MUSE_CHAT_SESSION_MAX + 1]; } s;
static int s_nvs, s_lock = 1, store_error;
static char saved_chat[80], saved_side[80];
static int nvs_set_str(int handle, const char *key, const char *value) {
    if (store_error) return store_error;
    if (!strcmp(key, "chat_sid")) strcpy(saved_chat, value);
    else if (!strcmp(key, "side_sid")) strcpy(saved_side, value);
    else assert(!"unexpected key");
    return ESP_OK;
}
static int nvs_commit(int handle) { return store_error ? store_error : ESP_OK; }
#define esp_err_to_name(e) "err"
#define ESP_LOGW(tag, ...) ((void)0)
#define pdPASS 1
static int xTaskCreate(void (*task)(void *), const char *name, unsigned stack, void *arg, unsigned prio, void *out) {
    (void)name; (void)stack; (void)prio; (void)out;
    task(arg);
    return pdPASS;
}
static void vTaskDelete(void *x) { (void)x; }
''' + function('static bool session_id_ok') + '\n' + \
            function('void muse_settings_chat_session') + '\n' + \
            function('void muse_settings_side_chat') + '\n' + \
            function('static void chat_set_ram') + '\n' + \
            function('static void chat_store') + '\n' + \
            function('bool muse_settings_set_chat_session') + '\n' + \
            'static bool s_chat_storing;\n' + \
            function('static void chat_store_task') + '\n' + \
            function('bool muse_settings_replace_chat_session') + r'''
int main(void) {
    char out[80];
    muse_settings_chat_session(out, sizeof(out)); assert(!*out);
    assert(muse_settings_set_chat_session(""));
    muse_settings_chat_session(out, sizeof(out)); assert(!*out);
    assert(muse_settings_set_chat_session("hu086-side-1"));
    muse_settings_chat_session(out, sizeof(out)); assert(!strcmp(out, "hu086-side-1"));
    muse_settings_side_chat(out, sizeof(out)); assert(!strcmp(out, "hu086-side-1"));
    assert(!strcmp(saved_chat, "hu086-side-1") && !strcmp(saved_side, "hu086-side-1"));
    assert(muse_settings_set_chat_session(""));   /* back to the main chat: the side chat stays switchable */
    muse_settings_chat_session(out, sizeof(out)); assert(!*out);
    muse_settings_side_chat(out, sizeof(out)); assert(!strcmp(out, "hu086-side-1"));
    const char *bad[] = {"!", "a/b", "bad\"id", "line\nbreak", "test_1"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++)
        assert(!muse_settings_set_chat_session(bad[i]));
    char long_id[38]; memset(long_id, 'x', 37); long_id[37] = 0;
    assert(!muse_settings_set_chat_session(long_id));
    long_id[36] = 0;
    assert(muse_settings_set_chat_session(long_id));   /* 36 chars fit */
    muse_settings_chat_session(out, sizeof(out)); assert(!strcmp(out, long_id));
    assert(muse_settings_set_chat_session("hu086-side-1"));
    /* A refused chat is replaced by a fresh one and stored through the save task. */
    assert(!muse_settings_replace_chat_session("other-chat", "fresh-1"));
    assert(muse_settings_replace_chat_session("hu086-side-1", "fresh-1"));
    muse_settings_chat_session(out, sizeof(out)); assert(!strcmp(out, "fresh-1"));
    assert(!strcmp(saved_chat, "fresh-1"));
    assert(!muse_settings_replace_chat_session("hu086-side-1", "bad id"));
    muse_settings_chat_session(out, sizeof(out)); assert(!strcmp(out, "fresh-1"));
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
