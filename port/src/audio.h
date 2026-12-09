#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "cmf.h"
#include "midi.h"
#include "music.h"
#include "sfx.h"

// Owns the SDL audio device and the CMF player used by the game.  The audio
// callback runs on SDL's thread; track changes and the enable/volume settings
// are posted under the device lock.
class MusicPlayer {
public:
    MusicPlayer();
    ~MusicPlayer();

    bool open(std::string& err);
    void close();
    bool is_open() const { return device_ != 0; }

    // Swaps in a parsed track (nullptr stops).  Safe before open(): the track
    // is queued and starts with the device.
    void play(std::shared_ptr<const CmfSong> song);
    // 0 = Nuked OPL3, 1 = fmopl.  Restarts the current song
    // if the core changes so the register state is rebuilt by the active core.
    void set_opl_core(int core);
    int opl_core() const;
    // 0 = FMDRV (velocity-sensitive, early Jill), 1 = WORX (full velocity).
    void set_cmf_player(int player);
    int cmf_player() const;
    // 0 = CMF file patches, 1 = WORX table, 2 = Creative CMF table.
    void set_patch_set(int set);
    int patch_set() const;
    const char* patch_set_name() const;

    // One coherent preset instead of three independent switches:
    //   0 NUKED - Nuked OPL3, song patches, WORX velocity
    //   1 FMOPL - fmopl core, song patches, WORX velocity
    //   2 WORX  - Nuked OPL3, WORX patch table, full velocity
    //   3 FMDRV - fmopl core, Creative CMF table, velocity/fades
    void set_music_mode(int mode);
    int music_mode() const;
    static const char* music_mode_name(int mode);
    // Loop an externally decoded track (MP3/OGG/M4A/WAV) instead of CMF.
    void play_pcm(std::shared_ptr<const DecodedAudio> audio);
    bool pcm_active() const { return ext_music_ != nullptr; }
    void stop();
    void set_enabled(bool on);  // music only; effects keep playing
    bool enabled() const { return enabled_; }
    void set_pc_speaker(bool on);
    bool pc_speaker() const { return pc_speaker_; }
    void set_volume(float volume);  // 0..1 (music)
    float volume() const { return volume_; }

    // System MIDI output.  `set_midi_device(-1)` returns to the OPL2 core.
    static std::vector<std::string> midi_devices();
    bool set_midi_device(int index, std::string& err);
    int midi_device() const { return midi_device_; }
    const std::string& midi_device_name() const { return midi_device_name_; }
    bool midi_active() const { return midi_active_; }

    // Sampled effects (`.vcl`).  Load once after selecting a game.
    bool load_sfx(const std::string& path, std::string& err);
    // External pack replacements for individual slots (raw indices).
    void set_sfx_overrides(std::shared_ptr<const SfxOverrides> overrides);
    void play_sfx(int priority, int logical_id);
    // Raw bank index for the front-end sound test (no logical-id remap).
    void play_sfx_sample(int priority, int sample_id);
    bool sfx_has_sample(int sample_id) const;
    int sfx_sample_rate(int sample_id) const;
    double sfx_sample_seconds(int sample_id) const;
    int sfx_loaded_samples() const;
    void set_sfx_volume(float volume);  // 0..1
    float sfx_volume() const { return sfx_volume_; }
    float sfx_peak() const { return sfx_.peak(); }
    bool playing() const { return playing_; }
    const std::string& title() const { return title_; }
    // Diagnostics: device format and the peak/frame counters the callback has
    // produced (used by --audio-check).
    int sample_rate() const { return rate_; }
    int channels() const { return channels_; }
    // Audio thread profiling (PS4 native output; zero on other targets).
    float mix_ms() const { return mix_ms_; }
    float mix_budget_ms() const { return mix_budget_ms_; }
    float peak_level() const { return peak_; }
    unsigned long long frames_mixed() const { return frames_mixed_; }

    // Offline render for --dump-music: writes a 16-bit mono WAV.
    static bool render_wav(const CmfSong& song, const std::string& path,
                           double seconds, int sample_rate, float volume,
                           int opl_core, std::string& err,
                           int cmf_player = 1, int patch_set = 0);

private:
    static void callback(void* user, uint8_t* stream, int len);
    void mix(uint8_t* stream, int len);
    // Rebuild the sequencer at a new device rate, keeping the selected OPL
    // core (assignment used to drop it back to the built-in core).
    void rebuild_at(int rate);

#ifdef JILL_PS4
    // Native audio output.  SDL2's PS4 audio driver waits for the previous
    // buffer to finish *before* mixing the next one, so every callback's CPU
    // time is added to the playback period and the music runs slow.  This path
    // keeps a second buffer mixing while the first one plays.
    static int ps4_audio_thread(void* user);
    void ps4_audio_loop();
    bool ps4_open(std::string& err);
    void* ps4_lock_ = nullptr;    // SDL_mutex*
    void* ps4_thread_ = nullptr;  // SDL_Thread*
    int ps4_handle_ = 0;          // sceAudioOut handle
    bool ps4_run_ = false;
#endif

    // Audio thread profiling (updated by the PS4 native mixer).
    float mix_ms_ = 0.0f;
    float mix_budget_ms_ = 42.6667f;

    unsigned device_ = 0;
    int rate_ = 0;
    int channels_ = 0;
    uint16_t format_ = 0;  // SDL_AudioFormat (S16 or F32)
    float peak_ = 0.0f;
    unsigned long long frames_mixed_ = 0;
    Music music_;
    std::shared_ptr<const SfxBank> sfx_bank_;
    SfxVoice sfx_;
    bool enabled_ = true;
    float volume_ = 0.8f;
    float sfx_volume_ = 0.8f;
    bool playing_ = false;
    std::string title_;
    std::vector<float> scratch_;
    std::shared_ptr<const CmfSong> pending_;
    bool has_pending_ = false;
    bool pc_speaker_ = false;
    std::shared_ptr<const DecodedAudio> ext_music_;
    double ext_pos_ = 0.0;
    std::shared_ptr<const SfxOverrides> sfx_overrides_;
#ifdef JILL_PSP
    // Half-rate mix buffer: fmopl at 22.05 kHz, output duplicated to the
    // 44.1 kHz PSP audio device.
    std::vector<uint8_t> psp_half_buf_;
    int psp_device_rate_ = 44100;
#endif
    MidiOut midi_out_;
    MidiMusic midi_music_;
    bool midi_active_ = false;
    int midi_device_ = -1;
    std::string midi_device_name_;
    std::shared_ptr<const CmfSong> last_song_;
};
