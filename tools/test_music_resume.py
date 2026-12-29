"""Generate native checks for MusicActivity playback and its single NVS record."""
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
music = (root / 'main/activities/MusicActivity.cpp').read_text(encoding='utf-8')
store = (root / 'main/audio/last_played.cpp').read_text(encoding='utf-8')


def method(signature):
    start = music.index(signature)
    end = music.index('\n    }', start) + 6
    return music[start:end].replace(' override', '') + '\n'


program = r'''
#include "audio/last_played.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <strings.h>
#include <vector>
using esp_err_t = int;
using nvs_handle_t = int;
constexpr int ESP_OK=0, NVS_READONLY=0, NVS_READWRITE=1;
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
std::map<std::string,std::string> records;
int writes=0;
int nvs_open(const char*,int,int*) { return 0; }
void nvs_close(int) {}
int nvs_commit(int) { return 0; }
int nvs_get_blob(int,const char *k,void *data,size_t *len) {
    if (!records.count(k)) return -1;
    auto &blob=records.at(k);
    if (data) { assert(*len>=blob.size()); memcpy(data,blob.data(),blob.size()); }
    *len=blob.size();
    return 0;
}
int nvs_set_blob(int,const char *k,const void *data,size_t len) {
    records[k].assign(static_cast<const char*>(data),len);
    ++writes;
    return 0;
}
''' + store[store.index('namespace last_played {'):] + r'''
using audio_playback_state_t=int;
constexpr int AUDIO_PLAYBACK_PLAYING=1,AUDIO_PLAYBACK_PAUSED=2;
unsigned elapsed=0;
int state=0;
int audio_radio_get_state(){return state;}
int audio_radio_get_volume(){return 30;}
int audio_radio_get_file_timing(unsigned *ms,unsigned *length){*ms=elapsed;*length=200000;return 0;}
int audio_radio_stop(){state=0;return 0;}
void audio_radio_deinit(){state=0;elapsed=0;}
bool usb_audio_output_is_quiescent(){return true;}
int audio_radio_play_file_at(const char*,unsigned ms){elapsed=ms;state=1;return 0;}
int audio_radio_play_file(const char *name){return audio_radio_play_file_at(name,0);}
int audio_radio_pause(){state=2;return 0;}
int audio_radio_resume(){state=1;return 0;}
const char *esp_err_to_name(int){return "";}
namespace ui_locale {
enum class TextId { ScanningAudioFiles, NoPlayableAudioOnSd, OpeningAudio, PlayFailedPrefix, ControlFailedPrefix };
const char *text(TextId){return "";}
}
constexpr bool supports_position=true;
constexpr int MUSIC_ROOT=0;
struct Track {std::string path,label;};
void scan_music_dir(int,int,std::vector<Track> &v){v={{"A","A"},{"B","B"}};}
struct MusicActivity {
    enum class PlayMode { Sequence, RepeatOne, Shuffle };
    enum class ContentView { List, Cover };
    std::string _initial_path,_status,_cover_thumbnail_path,_lyrics;
    std::vector<Track> _tracks;
    std::vector<int> _shuffle_order;
    int _shuffle_pos=0,_current=-1,_last_played=-1,_focus=0,_observed_volume=0;
    int _last_progress_update_us=0,_last_lyric_index=0,media_revision=0;
    unsigned _duration_ms=0,_resume_ms=0,_elapsed_ms=0,_progress_permille=0;
    bool _resume_pending=false,_terminal_handled=false,start_failed=false,standby_visible=false;
    PlayMode _play_mode=PlayMode::Sequence;
    ContentView _view=ContentView::List;
    void draw_message(const char*){}
    void draw_all(){}
    void prepare_track_metadata(int){}
    void ensure_focus_visible(){}
    void rebuild_shuffle(int){}
    void restart_current(){assert(false);}
'''
program += 'static ' + music[music.index('constexpr uint32_t MIN_RESUME_MS'):].splitlines()[0] + '\n'
for signature in ['~MusicActivity()', 'bool prepare_standby()', 'void on_create()', 'int find_track(',
                  'void play_index(', 'void play_next(', 'void play_previous()', 'void toggle_pause()',
                  'void skip_playback(']:
    program += method(signature)
program += r'''
};
int main(){
    using namespace last_played;
    records["track"]="A"; // Legacy path-only preference.
    records["station"]="news";
    unsigned ms=1;
    assert(load(Source::Music,&ms)=="A" && !ms);
    {
        MusicActivity app; app.on_create(); app.toggle_pause(); elapsed=61000;
        app.play_next(); assert(!elapsed && app._current==1);
        elapsed=25000; app.toggle_pause(); app.play_previous(); assert(!elapsed);
        elapsed=30000; app.play_index(1); assert(!elapsed && !writes);
        elapsed=60000; app.toggle_pause();
    }
    assert(writes==1 && load(Source::Music,&ms)=="B" && ms==60000);
    { MusicActivity app; app.on_create(); } // Browsing alone keeps the last point.
    assert(writes==1);
    {
        MusicActivity app; app.on_create(); app.toggle_pause(); assert(elapsed==60000);
        app.play_previous(); app.play_next(); assert(!elapsed);
        elapsed=43000; app.play_next(true); assert(!elapsed);
        elapsed=28000; assert(app.prepare_standby() && writes==1);
        app.toggle_pause(); assert(elapsed==28000);
        app.skip_playback(-60000); assert(!elapsed);
        elapsed=49000; assert(app.prepare_standby() && writes==1);
    }
    assert(writes==2 && load(Source::Music,&ms)=="A" && ms==49000);
    {
        MusicActivity app; app._initial_path="A"; app.on_create();
        assert(!elapsed && state==1); elapsed=14999;
    }
    assert(load(Source::Music,&ms)=="A" && !ms);
    assert(load(Source::Radio)=="news" && records.size()==2);
    puts("Music: single exit point, previous/next, selection, auto-next, standby, seek and legacy path PASS");
}
'''
(out / 'test.cpp').write_text(program, encoding='utf-8')
