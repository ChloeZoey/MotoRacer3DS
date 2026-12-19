// CD-audio tracks as Ogg Vorbis on the 3DS (host::open_ogg_track): NN.ogg + cdaudio.txt, written by
// scripts/3ds/package.sh (N3DS_MUSIC=ogg; docs/notes/30-3ds-port.md, "CD music"): 44.1 kHz stereo,
// decoded by Tremor (libvorbisidec, integer-only) on the audio thread (sdl_3ds.cpp: New 3DS core 2).
// The file is read through a 64 KB stdio buffer: few SD reads, each a few ms (the audio thread has
// ~140 ms of queued blocks).
#ifdef __3DS__
#include <3ds.h>
#include <tremor/ivorbisfile.h>

#include <cstdio>
#include <cstring>

#include "host/host_audio.h"
#include "runtime.h"

namespace {

class OggTrack final : public host::TrackDecoder {
public:
    ~OggTrack() override {
        if (open_) ov_clear(&vf_);   // closes the FILE too
        else if (f_) fclose(f_);
    }
    bool open(const std::string &path) {
        f_ = fopen(path.c_str(), "rb");
        if (!f_) return false;
        setvbuf(f_, nullptr, _IOFBF, 64 * 1024);
        if (ov_open(f_, &vf_, nullptr, 0) != 0) return false;
        open_ = true;
        const vorbis_info *vi = ov_info(&vf_, -1);
        if (!vi || vi->channels != 2 || vi->rate != 44100) {
            rt::log_queued("CD: %s is %d ch %ld Hz (44.1 kHz stereo expected)\n", path.c_str(), vi ? vi->channels : 0,
                           vi ? vi->rate : 0L);
            return false;
        }
        return true;
    }
    int read(uint8_t *dst, int bytes) override {
        int done = 0;
        while (done < bytes) {
            int section = 0;
            const long n = ov_read(&vf_, reinterpret_cast<char *>(dst + done), bytes - done, &section);
            if (n == OV_HOLE) continue;   // a gap in the data: go on
            if (n <= 0) break;            // end of the track or an error
            done += static_cast<int>(n);
        }
        return done;
    }
    void seek(uint64_t pcm_byte) override { ov_pcm_seek(&vf_, static_cast<ogg_int64_t>(pcm_byte / 4)); }

private:
    FILE *f_ = nullptr;
    OggVorbis_File vf_{};
    bool open_ = false;
};

}  // namespace

namespace host {
std::unique_ptr<TrackDecoder> open_ogg_track(const std::string &path) {
    auto t = std::make_unique<OggTrack>();
    const uint64_t t0 = svcGetSystemTick();
    const bool ok = t->open(path);
    rt::log_queued("CD: %s opened in %.1f ms\n", path.c_str(), (svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000.0));
    if (!ok) {
        rt::log_queued("CD: cannot decode %s\n", path.c_str());
        return nullptr;
    }
    return t;
}
}  // namespace host
#endif
