#include "audio.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#ifdef JILL_HAVE_SDL
#include <SDL.h>
#endif

#if defined(JILL_PS4) || defined(JILL_PSP)
#include <vector>

#include "platform_paths.h"
#endif

#ifdef JILL_PS4
#include <orbis/AudioOut.h>
#include <orbis/UserService.h>

namespace {
SDL_mutex* g_ps4_audio_lock = nullptr;
constexpr int kPs4AudioFrames = 2048;  // ~42.7 ms at 48 kHz
}  // namespace

// The rest of this file locks the audio device around state changes.  On PS4
// there is no SDL audio device; the same guards now protect the native audio
// thread, whose callback runs mix() under the same mutex.
#define SDL_LockAudioDevice(x) SDL_LockMutex(g_ps4_audio_lock)
#define SDL_UnlockAudioDevice(x) SDL_UnlockMutex(g_ps4_audio_lock)
#endif

MusicPlayer::MusicPlayer() : music_(48000) {}

MusicPlayer::~MusicPlayer() { close(); }

void MusicPlayer::rebuild_at(int rate) {
    const Music::OplCore core = music_.opl_core();
    const Music::CmfPlayer player = music_.cmf_player();
    const Music::PatchSet patches = music_.patch_set();
    music_ = Music(rate);
    music_.set_opl_core(core);
    music_.set_cmf_player(player);
    music_.set_patch_set(patches);
}

bool MusicPlayer::open(std::string& err) {
#ifdef JILL_PS4
    return ps4_open(err);
#else
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        return true;
    }
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        err = std::string("SDL audio: ") + SDL_GetError();
        return false;
    }
    SDL_AudioSpec want;
    SDL_AudioSpec have;
    SDL_zero(want);
    want.freq = 48000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
#if defined(JILL_VITA) || defined(JILL_PSP)
    // These handhelds share their CPU with presentation and the game loop.  A
    // 1024-frame buffer leaves too little slack when a frame overruns, which
    // showed up as crackle on the effect channel; 2048 matches the PS4 thread.
    want.samples = 2048;
#else
    want.samples = 1024;
#endif
    want.callback = &MusicPlayer::callback;
    want.userdata = this;

    // Many Windows endpoints are 44.1 kHz; let SDL give us the device rate
    // (the sequencer is rebuilt below) and, if necessary, the device format.
    const Uint32 kAllowed =
        SDL_AUDIO_ALLOW_FREQUENCY_CHANGE | SDL_AUDIO_ALLOW_CHANNELS_CHANGE |
        SDL_AUDIO_ALLOW_FORMAT_CHANGE;
    device_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have,
                                  SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
    if (device_ == 0) {
        want.freq = 44100;
        device_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have,
                                      SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
    }
    if (device_ == 0) {
        device_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, kAllowed);
    }
    if (device_ == 0) {
        err = std::string("SDL_OpenAudioDevice: ") + SDL_GetError();
        return false;
    }
    rate_ = have.freq > 0 ? have.freq : 48000;
#ifdef JILL_PSP
    // The PSP device runs at 44.1 kHz but mixing fmopl + SFX at 22.05 kHz and
    // duplicating each output frame roughly halves the audio-thread cost.
    psp_device_rate_ = rate_;
    // Exact half of whatever the device reports: duplicating/interpolating
    // each mixed frame to the device rate then preserves pitch exactly even
    // if the PSP driver picked 48 kHz instead of 44.1 kHz.
    rate_ = psp_device_rate_ / 2;
#endif
    channels_ = have.channels > 0 ? have.channels : 2;
    format_ = have.format;
    // The sequencer runs at the device rate so pitch and envelopes are right
    // even if the system refused 48 kHz.
    rebuild_at(rate_);
    sfx_.set_volume(sfx_volume_);
    std::fprintf(stderr, "audio: %d Hz, %d channel(s), %s\n", rate_, channels_,
                 format_ == AUDIO_F32SYS ? "float" : "s16");
#ifdef JILL_PSP
    jill_paths::trace("audio: device=%d Hz mix=%d Hz channels=%d",
                      psp_device_rate_, rate_, channels_);
#endif
    SDL_PauseAudioDevice(device_, 0);
    return true;
#else
    err = "built without SDL audio support";
    return false;
#endif
#endif  // JILL_PS4
}

void MusicPlayer::close() {
#if defined(JILL_HAVE_SDL)
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    midi_music_.stop();
#if defined(JILL_HAVE_SDL)
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#ifdef JILL_PS4
    if (ps4_thread_ != nullptr) {
        ps4_run_ = false;
        SDL_WaitThread(static_cast<SDL_Thread*>(ps4_thread_), nullptr);
        ps4_thread_ = nullptr;
        jill_paths::trace("audio: thread stopped");
    }
    if (ps4_handle_ > 0) {
        sceAudioOutClose(ps4_handle_);
        ps4_handle_ = 0;
        jill_paths::trace("audio: device closed");
    }
    if (ps4_lock_ != nullptr) {
        SDL_DestroyMutex(static_cast<SDL_mutex*>(ps4_lock_));
        ps4_lock_ = nullptr;
        g_ps4_audio_lock = nullptr;
    }
    device_ = 0;
#else
    if (device_ != 0) {
        SDL_CloseAudioDevice(device_);
        device_ = 0;
    }
#endif
#endif
    midi_out_.close();
    midi_active_ = false;
    midi_device_ = -1;
    midi_device_name_.clear();
    music_.stop();
    playing_ = false;
}

#ifdef JILL_PS4
bool MusicPlayer::ps4_open(std::string& err) {
    if (device_ != 0) {
        return true;
    }
    if (ps4_lock_ == nullptr) {
        ps4_lock_ = SDL_CreateMutex();
        if (ps4_lock_ == nullptr) {
            err = "SDL_CreateMutex failed";
            return false;
        }
        g_ps4_audio_lock = static_cast<SDL_mutex*>(ps4_lock_);
    }
    const int32_t init_rc = sceAudioOutInit();
    jill_paths::trace("audio: sceAudioOutInit rc=0x%x", init_rc);
    ps4_handle_ =
        sceAudioOutOpen(ORBIS_USER_SERVICE_USER_ID_SYSTEM,
                        ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, kPs4AudioFrames,
                        48000, ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
    if (ps4_handle_ <= 0) {
        err = "sceAudioOutOpen failed";
        return false;
    }
    jill_paths::trace("audio: sceAudioOutOpen handle=%d frames=%d", ps4_handle_,
                      kPs4AudioFrames);
    rate_ = 48000;
    channels_ = 2;
    format_ = AUDIO_S16SYS;
    rebuild_at(rate_);
    sfx_.set_volume(sfx_volume_);
    ps4_run_ = true;
    ps4_thread_ =
        SDL_CreateThread(&MusicPlayer::ps4_audio_thread, "jill-audio", this);
    if (ps4_thread_ == nullptr) {
        err = "SDL_CreateThread(audio) failed";
        sceAudioOutClose(ps4_handle_);
        ps4_handle_ = 0;
        return false;
    }
    device_ = 1;  // sentinel: guards in the rest of the file use it
    std::fprintf(stderr, "audio: 48000 Hz, 2 channel(s), s16 (native)\n");
    return true;
}

int MusicPlayer::ps4_audio_thread(void* user) {
    static_cast<MusicPlayer*>(user)->ps4_audio_loop();
    return 0;
}

void MusicPlayer::ps4_audio_loop() {
    const int bytes =
        kPs4AudioFrames * 2 * static_cast<int>(sizeof(int16_t));
    std::vector<uint8_t> buffers[2] = {
        std::vector<uint8_t>(static_cast<size_t>(bytes)),
        std::vector<uint8_t>(static_cast<size_t>(bytes))};
    int cur = 0;
    unsigned calls = 0;
    unsigned long long mix_ticks = 0;
    const double freq = static_cast<double>(SDL_GetPerformanceFrequency());
    while (ps4_run_) {
        const uint64_t mix_start = SDL_GetPerformanceCounter();
        SDL_LockMutex(static_cast<SDL_mutex*>(ps4_lock_));
        mix(buffers[cur].data(), bytes);
        SDL_UnlockMutex(static_cast<SDL_mutex*>(ps4_lock_));
        mix_ticks += SDL_GetPerformanceCounter() - mix_start;

        // Blocks until the previously submitted buffer has finished playing;
        // the next buffer is mixed while this one is audible.
        sceAudioOutOutput(ps4_handle_, buffers[cur].data());
        cur ^= 1;

        if (++calls == 46) {  // ~2 s of audio
            const double budget_ms = kPs4AudioFrames * 1000.0 / 48000.0;
            const double mix_ms = (static_cast<double>(mix_ticks) / freq) *
                                  1000.0 / calls;
            mix_ms_ = static_cast<float>(mix_ms);
            mix_budget_ms_ = static_cast<float>(budget_ms);
            jill_paths::trace("audio: mix %.2f ms / %.2f ms budget", mix_ms,
                              budget_ms);
            calls = 0;
            mix_ticks = 0;
        }
    }
    // The last submitted buffer can still be queued in the audio device when
    // the loop ends, and `buffers` is destroyed the moment this function
    // returns.  Let the device finish with it (one buffer is ~42.7 ms) before
    // close() tears the device down, otherwise the DMA reads freed memory.
    SDL_Delay(static_cast<Uint32>(kPs4AudioFrames * 1000 / 48000 + 20));
}
#endif

void MusicPlayer::set_opl_core(int core) {
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    Music::OplCore next = Music::OplCore::Nuked;
    if (core == 1) {
        next = Music::OplCore::Fmopl;
    }
    if (music_.opl_core() != next) {
        music_.set_opl_core(next);
        // Rebuild the current CMF stream from the top on the new core.  An
        // external PCM track is unaffected; MIDI bypasses the OPL core.
        if (last_song_ && !midi_active_ && !ext_music_) {
            music_.start(last_song_);
        }
    }
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

int MusicPlayer::opl_core() const {
    switch (music_.opl_core()) {
        case Music::OplCore::Fmopl:
            return 1;
        default:
            return 0;
    }
}

void MusicPlayer::set_cmf_player(int player) {
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    const Music::CmfPlayer next =
        player == 0 ? Music::CmfPlayer::Fmdrv : Music::CmfPlayer::Worx;
    if (music_.cmf_player() != next) {
        music_.set_cmf_player(next);
        if (last_song_ && !midi_active_ && !ext_music_) {
            music_.start(last_song_);
        }
    }
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

int MusicPlayer::cmf_player() const {
    return music_.cmf_player() == Music::CmfPlayer::Fmdrv ? 0 : 1;
}

void MusicPlayer::set_patch_set(int set) {
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    const Music::PatchSet next =
        set == 1   ? Music::PatchSet::Worx
        : set == 2 ? Music::PatchSet::Creative
                   : Music::PatchSet::Cmf;
    if (music_.patch_set() != next) {
        music_.set_patch_set(next);
        if (last_song_ && !midi_active_ && !ext_music_) {
            music_.start(last_song_);
        }
    }
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

int MusicPlayer::patch_set() const {
    switch (music_.patch_set()) {
        case Music::PatchSet::Worx:
            return 1;
        case Music::PatchSet::Creative:
            return 2;
        default:
            return 0;
    }
}

const char* MusicPlayer::patch_set_name() const {
    return Music::patch_set_name(music_.patch_set());
}

const char* MusicPlayer::music_mode_name(int mode) {
    switch (mode) {
        case 1:
            return "FMOPL";
        case 2:
            return "WORX";
        case 3:
            return "FMDRV";
        default:
            return "NUKED OPL3";
    }
}

void MusicPlayer::set_music_mode(int mode) {
    const Music::OplCore core =
        (mode == 1 || mode == 3) ? Music::OplCore::Fmopl
                                 : Music::OplCore::Nuked;
    const Music::CmfPlayer player =
        mode == 3 ? Music::CmfPlayer::Fmdrv : Music::CmfPlayer::Worx;
    // The tables extracted from the DOS players did not survive translation
    // to OPL register values (several records contain bytes that are not
    // valid operator settings), so every mode now uses the patches embedded
    // in the CMF itself.  WORX/FMDRV differ by velocity behaviour instead.
    const Music::PatchSet patches = Music::PatchSet::Cmf;
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    if (music_.opl_core() != core || music_.cmf_player() != player ||
        music_.patch_set() != patches) {
        music_.set_opl_core(core);
        music_.set_cmf_player(player);
        music_.set_patch_set(patches);
        if (last_song_ && !midi_active_ && !ext_music_) {
            music_.start(last_song_);
        }
    }
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

int MusicPlayer::music_mode() const {
    if (music_.cmf_player() == Music::CmfPlayer::Fmdrv &&
        music_.patch_set() == Music::PatchSet::Creative &&
        music_.opl_core() == Music::OplCore::Fmopl) {
        return 3;
    }
    if (music_.cmf_player() == Music::CmfPlayer::Worx &&
        music_.patch_set() == Music::PatchSet::Worx &&
        music_.opl_core() == Music::OplCore::Nuked) {
        return 2;
    }
    if (music_.opl_core() == Music::OplCore::Fmopl) {
        return 1;
    }
    return 0;
}

void MusicPlayer::play(std::shared_ptr<const CmfSong> song) {
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    last_song_ = song;
    if (midi_active_) {
        midi_music_.start(std::move(song));
        pending_.reset();
        has_pending_ = false;
        music_.stop();
    } else {
        pending_ = std::move(song);
        has_pending_ = true;
    }
    ext_music_.reset();
    ext_pos_ = 0.0;
    title_ = last_song_ ? last_song_->title : std::string();
    playing_ = last_song_ != nullptr;
    peak_ = 0.0f;
    frames_mixed_ = 0;
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

void MusicPlayer::play_pcm(std::shared_ptr<const DecodedAudio> audio) {
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    midi_music_.stop();
    last_song_.reset();
    pending_.reset();
    has_pending_ = false;
    ext_music_ = std::move(audio);
    ext_pos_ = 0.0;
    title_ = ext_music_ ? "external" : std::string();
    playing_ = ext_music_ != nullptr && ext_music_->valid();
    peak_ = 0.0f;
    frames_mixed_ = 0;
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

void MusicPlayer::stop() {
    play(nullptr);
}

void MusicPlayer::set_enabled(bool on) {
    // Keep the device running: effects have their own switch and volume.
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    enabled_ = on;
    midi_music_.set_enabled(on);
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

void MusicPlayer::set_volume(float volume) {
    volume_ = std::max(0.0f, std::min(1.0f, volume));
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    midi_music_.set_volume(volume_);
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

std::vector<std::string> MusicPlayer::midi_devices() {
    return MidiOut::devices();
}

bool MusicPlayer::set_midi_device(int index, std::string& err) {
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    midi_music_.stop();
    midi_out_.close();
    midi_active_ = false;
    midi_device_ = -1;
    midi_device_name_.clear();

    bool ok = true;
    if (index >= 0) {
        ok = midi_out_.open(index, err);
        if (ok) {
            midi_active_ = true;
            midi_device_ = index;
            const std::vector<std::string> names = MidiOut::devices();
            if (index < static_cast<int>(names.size())) {
                midi_device_name_ = names[static_cast<size_t>(index)];
            }
            midi_music_.set_out(&midi_out_);
            midi_music_.set_volume(volume_);
            midi_music_.set_enabled(enabled_);
            if (last_song_ && !ext_music_) {
                midi_music_.start(last_song_);
            }
            // The OPL sequencer is not advanced while MIDI is selected.
            music_.stop();
            pending_.reset();
            has_pending_ = false;
        }
    }
    if (!midi_active_ && last_song_ && !ext_music_) {
        // Back to the OPL2 core: restart the current track from the top.
        pending_ = last_song_;
        has_pending_ = true;
    }
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
    return ok;
}

bool MusicPlayer::load_sfx(const std::string& path, std::string& err) {
    auto bank = std::make_shared<SfxBank>();
    if (!bank->load(path, err)) {
        return false;
    }
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    sfx_bank_ = bank;
    sfx_.set_bank(bank);
    sfx_.set_overrides(sfx_overrides_);
    sfx_.set_pc_speaker(pc_speaker_);
    sfx_.set_volume(sfx_volume_);
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
    return true;
}

void MusicPlayer::set_pc_speaker(bool on) {
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    pc_speaker_ = on;
    sfx_.set_pc_speaker(on);
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

void MusicPlayer::set_sfx_overrides(
    std::shared_ptr<const SfxOverrides> overrides) {
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    sfx_overrides_ = std::move(overrides);
    sfx_.set_overrides(sfx_overrides_);
    sfx_.set_pc_speaker(pc_speaker_);
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

void MusicPlayer::play_sfx(int priority, int logical_id) {
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    sfx_.play(priority, logical_id);
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

void MusicPlayer::play_sfx_sample(int priority, int sample_id) {
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    sfx_.play_sample(priority, sample_id);
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

bool MusicPlayer::sfx_has_sample(int sample_id) const {
    return sfx_bank_ && sfx_bank_->has(sample_id);
}

int MusicPlayer::sfx_sample_rate(int sample_id) const {
    return sfx_bank_ ? sfx_bank_->rate(sample_id) : 0;
}

double MusicPlayer::sfx_sample_seconds(int sample_id) const {
    if (!sfx_bank_ || !sfx_bank_->has(sample_id)) {
        return 0.0;
    }
    const int rate = sfx_bank_->rate(sample_id);
    if (rate <= 0) {
        return 0.0;
    }
    return static_cast<double>(sfx_bank_->sample(sample_id).size()) / rate;
}

int MusicPlayer::sfx_loaded_samples() const {
    if (!sfx_bank_) {
        return 0;
    }
    int n = 0;
    for (int i = 0; i < 50; ++i) {
        if (sfx_bank_->has(i)) {
            ++n;
        }
    }
    return n;
}

void MusicPlayer::set_sfx_volume(float volume) {
    sfx_volume_ = std::max(0.0f, std::min(1.0f, volume));
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
#endif
    sfx_.set_volume(sfx_volume_);
#ifdef JILL_HAVE_SDL
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
#endif
}

#ifdef JILL_HAVE_SDL
void MusicPlayer::callback(void* user, uint8_t* stream, int len) {
    MusicPlayer* self = static_cast<MusicPlayer*>(user);
#ifdef JILL_PSP
    // Mix at half the device rate on the PSP; the single-core game loop gets
    // the saved time back.  Duplicating each frame preserves pitch.
    const uint64_t start = SDL_GetPerformanceCounter();
    const int bytes_per_frame =
        (self->format_ == AUDIO_F32SYS ? 4 : 2) *
        (self->channels_ > 0 ? self->channels_ : 2);
    const int out_frames = len / bytes_per_frame;
    const int half_frames = out_frames / 2 + 1;  // extra frame for interpolation
    const int mix_bytes = half_frames * bytes_per_frame;
    if (static_cast<int>(self->psp_half_buf_.size()) < mix_bytes) {
        self->psp_half_buf_.resize(static_cast<size_t>(mix_bytes));
    }
    self->mix(self->psp_half_buf_.data(), mix_bytes);
    const int ch = self->channels_ > 0 ? self->channels_ : 2;
    if (self->format_ == AUDIO_F32SYS) {
        float* out = reinterpret_cast<float*>(stream);
        const float* in =
            reinterpret_cast<const float*>(self->psp_half_buf_.data());
        for (int f = 0; f < half_frames - 1; ++f) {
            for (int c = 0; c < ch; ++c) {
                const float a = in[static_cast<size_t>(f) * ch + c];
                const float b = in[static_cast<size_t>(f + 1) * ch + c];
                out[static_cast<size_t>(f * 2) * ch + c] = a;
                out[static_cast<size_t>(f * 2 + 1) * ch + c] = (a + b) * 0.5f;
            }
        }
    } else {
        int16_t* out = reinterpret_cast<int16_t*>(stream);
        const int16_t* in =
            reinterpret_cast<const int16_t*>(self->psp_half_buf_.data());
        for (int f = 0; f < half_frames - 1; ++f) {
            for (int c = 0; c < ch; ++c) {
                const int32_t a = in[static_cast<size_t>(f) * ch + c];
                const int32_t b = in[static_cast<size_t>(f + 1) * ch + c];
                out[static_cast<size_t>(f * 2) * ch + c] =
                    static_cast<int16_t>(a);
                out[static_cast<size_t>(f * 2 + 1) * ch + c] =
                    static_cast<int16_t>((a + b) / 2);
            }
        }
    }
    const uint64_t stop = SDL_GetPerformanceCounter();
    const double freq = static_cast<double>(SDL_GetPerformanceFrequency());
    if (freq > 0.0) {
        self->mix_ms_ = static_cast<float>((stop - start) * 1000.0 / freq);
        self->mix_budget_ms_ = static_cast<float>(
            static_cast<double>(out_frames) * 1000.0 / self->psp_device_rate_);
    }
#elif defined(JILL_XBOX) || defined(JILL_VITA)
    // Report the mixer cost in the perf line: on these targets the callback
    // shares the CPU with the game loop, so an overrun shows up as crackle.
    const uint64_t start = SDL_GetPerformanceCounter();
    self->mix(stream, len);
    const uint64_t stop = SDL_GetPerformanceCounter();
    const double freq = static_cast<double>(SDL_GetPerformanceFrequency());
    if (freq > 0.0) {
        self->mix_ms_ = static_cast<float>((stop - start) * 1000.0 / freq);
        const double rate = self->rate_ > 0 ? static_cast<double>(self->rate_)
                                           : 44100.0;
        const double frames = static_cast<double>(len) /
                              (self->format_ == AUDIO_F32SYS ? 4.0 : 2.0) /
                              (self->channels_ > 0 ? self->channels_ : 2);
        self->mix_budget_ms_ = static_cast<float>(frames * 1000.0 / rate);
    }
#else
    self->mix(stream, len);
#endif
}
#endif

namespace {

// Soft-knee limiter.  Music and a full-scale 8-bit effect can sum past 1.0;
// hard clamping turned that into buzzing crackle.  Below 0.8 this is linear,
// above it the excess is compressed smoothly towards (but never past) 1.0.
float soft_limit(float s) {
    constexpr float kKnee = 0.8f;
    const float a = std::fabs(s);
    if (a <= kKnee) {
        return s;
    }
    const float over = a - kKnee;
    const float limited = kKnee + over / (1.0f + over / (1.0f - kKnee));
    return s < 0.0f ? -limited : limited;
}

}  // namespace

void MusicPlayer::mix(uint8_t* stream, int len) {
    const int bps = format_ == AUDIO_F32SYS ? 4 : 2;
    const int channels = channels_ > 0 ? channels_ : 2;
    const int frames = len / (bps * channels);
    if (frames <= 0) {
        std::memset(stream, 0, static_cast<size_t>(len));
        return;
    }
    if (has_pending_) {
#ifdef JILL_PS4
        jill_paths::trace("audio: start %s (midi=%d)",
                          pending_ ? pending_->title.c_str() : "-",
                          midi_active_ ? 1 : 0);
#endif
        if (midi_active_) {
            midi_music_.start(pending_);
        } else {
            music_.start(pending_);
        }
        pending_.reset();
        has_pending_ = false;
    }
    if (scratch_.size() < static_cast<size_t>(frames)) {
        scratch_.resize(static_cast<size_t>(frames));
    }
    std::fill(scratch_.begin(), scratch_.begin() + frames, 0.0f);
    const bool ext = ext_music_ && ext_music_->valid();
    if (ext) {
        // Looped external PCM (pack music).  Mixed here instead of the OPL
        // sequencer so the same music gain applies.
        if (enabled_) {
            const DecodedAudio& a = *ext_music_;
            const int ch = a.channels > 0 ? a.channels : 1;
            const size_t total = a.frames();
            if (total > 0) {
                const double step = static_cast<double>(a.rate) /
                                    (rate_ > 0 ? rate_ : 48000);
                for (int i = 0; i < frames; ++i) {
                    if (ext_pos_ >= static_cast<double>(total)) {
                        ext_pos_ = std::fmod(ext_pos_, static_cast<double>(total));
                    }
                    const size_t i0 = static_cast<size_t>(ext_pos_);
                    const size_t i1 = (i0 + 1 < total) ? (i0 + 1) : 0;
                    const float frac =
                        static_cast<float>(ext_pos_ - static_cast<double>(i0));
                    float v = 0.0f;
                    for (int c = 0; c < ch; ++c) {
                        const float s0 = a.samples[i0 * static_cast<size_t>(ch) +
                                                   static_cast<size_t>(c)];
                        const float s1 = a.samples[i1 * static_cast<size_t>(ch) +
                                                   static_cast<size_t>(c)];
                        v += s0 * (1.0f - frac) + s1 * frac;
                    }
                    scratch_[static_cast<size_t>(i)] +=
                        v / static_cast<float>(ch);
                    ext_pos_ += step;
                }
            }
        }
    } else if (midi_active_) {
        // Events are timestamped by the same sequencer ticks as the OPL path;
        // the device receives them as the audio callback advances.
        midi_music_.advance(frames, rate_);
    } else {
        music_.render(scratch_.data(), frames);
    }
    // Music toggle/volume only affect the OPL mix; effects have their own.
    const float music_gain = enabled_ ? volume_ : 0.0f;
    for (int i = 0; i < frames; ++i) {
        scratch_[static_cast<size_t>(i)] *= music_gain;
    }
    sfx_.mix(scratch_.data(), frames, rate_);
    float peak = 0.0f;

    if (format_ == AUDIO_F32SYS) {
        auto* out = reinterpret_cast<float*>(stream);
        for (int i = 0; i < frames; ++i) {
            float s = soft_limit(scratch_[static_cast<size_t>(i)]);
            peak = std::max(peak, static_cast<float>(std::fabs(s)));
            for (int c = 0; c < channels; ++c) {
                out[i * channels + c] = s;
            }
        }
    } else if (format_ == AUDIO_S16SYS) {
        auto* out = reinterpret_cast<int16_t*>(stream);
        for (int i = 0; i < frames; ++i) {
            float s = soft_limit(scratch_[static_cast<size_t>(i)]);
            peak = std::max(peak, static_cast<float>(std::fabs(s)));
            const int16_t v = static_cast<int16_t>(s * 32767.0f);
            for (int c = 0; c < channels; ++c) {
                out[i * channels + c] = v;
            }
        }
    } else {
        std::memset(stream, 0, static_cast<size_t>(len));
    }
    peak_ = std::max(peak_, peak);
    frames_mixed_ += static_cast<unsigned long long>(frames);
}

namespace {

void write_le16(std::FILE* f, uint16_t v) {
    const uint8_t b[2] = {static_cast<uint8_t>(v),
                          static_cast<uint8_t>(v >> 8)};
    std::fwrite(b, 1, 2, f);
}

void write_le32(std::FILE* f, uint32_t v) {
    const uint8_t b[4] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8),
                          static_cast<uint8_t>(v >> 16),
                          static_cast<uint8_t>(v >> 24)};
    std::fwrite(b, 1, 4, f);
}

}  // namespace

bool MusicPlayer::render_wav(const CmfSong& song, const std::string& path,
                             double seconds, int sample_rate, float volume,
                             int opl_core, std::string& err, int cmf_player,
                             int patch_set) {
    if (seconds <= 0.0) {
        seconds = 5.0;
    }
    if (sample_rate < 8000) {
        sample_rate = 48000;
    }
    auto shared = std::make_shared<CmfSong>(song);
    Music music(sample_rate);
    Music::OplCore core = Music::OplCore::Nuked;
    if (opl_core == 1) {
        core = Music::OplCore::Fmopl;
    }
    music.set_opl_core(core);
    music.set_cmf_player(cmf_player == 0 ? Music::CmfPlayer::Fmdrv
                                         : Music::CmfPlayer::Worx);
    music.set_patch_set(patch_set == 1   ? Music::PatchSet::Worx
                        : patch_set == 2 ? Music::PatchSet::Creative
                                         : Music::PatchSet::Cmf);
    music.start(shared);

    const int frames = static_cast<int>(seconds * sample_rate);
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        err = "cannot write " + path;
        return false;
    }
    const uint32_t data_bytes = static_cast<uint32_t>(frames) * 2u;
    std::fwrite("RIFF", 1, 4, f);
    write_le32(f, 36u + data_bytes);
    std::fwrite("WAVEfmt ", 1, 8, f);
    write_le32(f, 16);
    write_le16(f, 1);  // PCM
    write_le16(f, 1);  // mono
    write_le32(f, static_cast<uint32_t>(sample_rate));
    write_le32(f, static_cast<uint32_t>(sample_rate) * 2u);
    write_le16(f, 2);
    write_le16(f, 16);
    std::fwrite("data", 1, 4, f);
    write_le32(f, data_bytes);

    std::vector<float> block(2048);
    for (int done = 0; done < frames; done += static_cast<int>(block.size())) {
        const int n = std::min<int>(static_cast<int>(block.size()), frames - done);
        std::fill(block.begin(), block.begin() + n, 0.0f);
        music.render(block.data(), n);
        for (int i = 0; i < n; ++i) {
            float s = block[static_cast<size_t>(i)] * volume;
            s = std::max(-1.0f, std::min(1.0f, s));
            const int16_t v = static_cast<int16_t>(s * 32767.0f);
            const uint8_t b[2] = {static_cast<uint8_t>(v),
                                  static_cast<uint8_t>(v >> 8)};
            std::fwrite(b, 1, 2, f);
        }
    }
    std::fclose(f);
    return true;
}
