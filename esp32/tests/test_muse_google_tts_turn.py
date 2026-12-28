# Copyright (c) Meta Platforms, Inc. and affiliates.
# SPDX-License-Identifier: Apache-2.0
"""Enabled TTS adapter: backpressure, fallback and turn cancellation."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest
from host_sanitizers import sanitizer_flags
ROOT = Path(__file__).resolve().parents[1]

class GoogleTTSTurn(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp=tempfile.TemporaryDirectory();cls.addClassCleanup(cls.tmp.cleanup)
        out=Path(cls.tmp.name)
        source=(ROOT/"components/muse/muse_chat_session.cpp").read_text()
        begin = source.index("static bool tts_speak(int i)")
        end = source.index("static void start_tts(void)", begin)
        harness = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include "muse_tts.h"
#define ESP_LOGW(...) ((void)0)
#define TEXT_MAX 32
#define MP3_BUF 8
#define MP3_POLL_ROOM 1
#define MIC_RATE 16000
#define TEXT_CHARS_PER_S 16
#define CAPTION_LEN strlen
#define M_MP3 1
struct msg_t { uint32_t pcm_start,pcm_frames; size_t len; char id[4]; };
struct {
 int tts_msg=0,kbps=0,down_rate=0,dec=0;
 bool silent=false,mp3_ended=false,spoken=false;uint32_t pcm_out=0;size_t mp3_len=0;
 char *texts;msg_t msgs[1];uint8_t mp3[MP3_BUF+1];
} s_turn;
static bool cancelled=false;
static size_t remaining=12;
static muse_tts_state_t state=MUSE_TTS_RUNNING;
static bool start(const char *text){return text && *text;}
static void cancel(){cancelled=true;}
static void mark(int){}
static void mp3dec_init(int *n){(*n)++;}
static size_t read(uint8_t *out,size_t cap){
 if(state!=MUSE_TTS_DONE)return 0;
 size_t n=std::min(cap,remaining);memset(out,0x45,n);remaining-=n;return n;
}
static const muse_tts_provider_t provider={start,read,[]{return state;},cancel,0};
struct { const muse_tts_provider_t *load(){return &provider;} } s_tts;
'''+source[begin:end]+r'''
int main(int argc,char **argv){
 assert(argc==2);char text[TEXT_MAX]="Japanese reply";
 s_turn.texts=text;s_turn.msgs[0].len=strlen(text);s_turn.mp3[MP3_BUF]=0x77;
 assert(tts_speak(0) && s_turn.spoken && !s_turn.silent && !s_turn.msgs[0].pcm_frames);
 if(!strcmp(argv[1],"fallback")){
  tts_pump();assert(!s_turn.silent && !s_turn.mp3_len);
  state=MUSE_TTS_FAILED;tts_pump();
  assert(s_turn.silent && s_turn.msgs[0].pcm_frames==strlen(text)*MIC_RATE/TEXT_CHARS_PER_S);
 }else if(!strcmp(argv[1],"backpressure")){
  state=MUSE_TTS_DONE;tts_pump();assert(s_turn.mp3_len==MP3_BUF-1 && !s_turn.mp3_ended);
  tts_pump();assert(s_turn.mp3_len==MP3_BUF-1 && !s_turn.mp3_ended);
  s_turn.mp3_len=0;tts_pump();assert(s_turn.mp3_len==5 && s_turn.mp3_ended);
  assert(s_turn.mp3[MP3_BUF]==0x77);
 }else if(!strcmp(argv[1],"cancel")){
  tts_cancel();assert(cancelled && !s_turn.spoken);
 }else{assert(false);}
}
'''
        (out/"test.cpp").write_text(harness);cls.binary=out/"test"
        subprocess.run(shlex.split(os.environ.get("CXX","c++"))+["-std=c++17","-I",str(ROOT/"components/muse"),"-Wall","-Wextra","-Werror",*sanitizer_flags(),str(out/"test.cpp"),"-o",str(cls.binary)],check=True)
    def test_failure_returns_to_reading_pace(self):subprocess.run([str(self.binary),"fallback"],check=True)
    def test_backpressure_does_not_drop_mp3_bytes(self):subprocess.run([str(self.binary),"backpressure"],check=True)
    def test_cancel_ends_audio_before_another_turn(self):subprocess.run([str(self.binary),"cancel"],check=True)
