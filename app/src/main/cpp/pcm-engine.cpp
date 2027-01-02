
#include <jni.h>
#include <oboe/Oboe.h>
#include <android/log.h>
#include <algorithm>
#include <cmath>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <chrono>
#include <vector>

// ===== PARAMETRIC EQ =====
static constexpr int kEqBands = 10;
static constexpr int kEqBlock = 32; // koefisien diperbarui tiap 32 frame
static constexpr float kEqFreqs[kEqBands] = {
    32.0f, 60.0f, 120.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f, 12000.0f};

struct EqTarget {
    std::atomic<float> freq{1000.0f};
    std::atomic<float> gainDb{0.0f};
    std::atomic<float> q{1.0f};
};

// Filter peaking (RBJ Audio EQ Cookbook), Transposed Direct Form II
struct PeakingFilter {
    float freq = 1000.0f, gainDb = 0.0f, q = 1.0f;
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
    float z1 = 0.0f, z2 = 0.0f;

    void update(float sampleRate) {
        const float f = std::min(freq, sampleRate * 0.45f);
        const float w = 2.0f * 3.14159265f * f / sampleRate;
        const float a = std::pow(10.0f, gainDb / 40.0f);
        const float alpha = std::sin(w) / (2.0f * q);
        const float a0 = 1.0f + alpha / a;
        b0 = (1.0f + alpha * a) / a0;
        b1 = -2.0f * std::cos(w) / a0;
        b2 = (1.0f - alpha * a) / a0;
        a1 = b1;
        a2 = (1.0f - alpha / a) / a0;
    }

    float process(float x) {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// ===== CROSSOVER =====
// Tipe: 0 = OFF, 1 = Butterworth 12, 2 = Butterworth 24,
//       3 = Linkwitz-Riley 24, 4 = Linkwitz-Riley 48 (dB/oktaf)
static constexpr int kXoTypes = 5;
static constexpr int kXoMaxStages = 4;
static constexpr int kXoStages[kXoTypes] = {0, 1, 2, 2, 4};
static constexpr float kXoQ[kXoTypes][kXoMaxStages] = {
    {0.0f, 0.0f, 0.0f, 0.0f},
    {0.70711f, 0.0f, 0.0f, 0.0f},
    {0.54120f, 1.30656f, 0.0f, 0.0f},
    {0.70711f, 0.70711f, 0.0f, 0.0f},
    {0.54120f, 1.30656f, 0.54120f, 1.30656f}
};

struct XoTarget {
    std::atomic<int> type{0};
    std::atomic<float> freq{1000.0f};
};

struct Biquad {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
    float z1 = 0.0f, z2 = 0.0f;

    float process(float x) {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

struct XoFilter {
    bool highPass = false;
    int type = 0;
    float freq = 1000.0f;
    std::array<Biquad, kXoMaxStages> stages;

    void update(float sampleRate) {
        const float f = std::min(freq, sampleRate * 0.45f);
        const float w = 2.0f * 3.14159265f * f / sampleRate;
        const float cosW = std::cos(w);
        for (int s = 0; s < kXoStages[type]; ++s) {
            const float alpha = std::sin(w) / (2.0f * kXoQ[type][s]);
            const float a0 = 1.0f + alpha;
            const float edge = highPass ? (1.0f + cosW) : (1.0f - cosW);
            Biquad& q = stages[s];
            q.b0 = edge * 0.5f / a0;
            q.b1 = (highPass ? -edge : edge) / a0;
            q.b2 = q.b0;
            q.a1 = -2.0f * cosW / a0;
            q.a2 = (1.0f - alpha) / a0;
        }
    }

    void clear() {
        for (auto& q : stages) q.z1 = q.z2 = 0.0f;
    }

    float process(float x) {
        for (int s = 0; s < kXoStages[type]; ++s) x = stages[s].process(x);
        return x;
    }
};

// ===== DYNAMICS: compressor + limiter (stereo link) =====
class Dynamics {
public:
    void setCompressor(bool on, float thresholdDb, float ratio,
                       float attackMs, float releaseMs, float makeupDb) {
        mCompOn.store(on);
        mThreshold.store(limit(thresholdDb, -60.0f, 0.0f));
        mRatio.store(limit(ratio, 1.0f, 20.0f));
        mAttackMs.store(limit(attackMs, 0.1f, 200.0f));
        mReleaseMs.store(limit(releaseMs, 10.0f, 1000.0f));
        mMakeup.store(limit(makeupDb, 0.0f, 12.0f));
    }

    void setLimiter(bool on, float ceilingDb, float releaseMs) {
        mLimitOn.store(on);
        mCeiling.store(limit(ceilingDb, -24.0f, 0.0f));
        mLimitReleaseMs.store(limit(releaseMs, 10.0f, 1000.0f));
    }

    float compReductionDb() const { return mCompMeter.load(); }
    float limitReductionDb() const { return mLimitMeter.load(); }

    void reset(float sampleRate) {
        mRate = sampleRate;
        mReduction = 0.0f;
        mLimitGain = 1.0f;
        mMakeupNow = mCompOn.load() ? mMakeup.load() : 0.0f;
        clearMeters();
        prepare();
    }

    void clearMeters() {
        mCompMeter.store(0.0f);
        mLimitMeter.store(0.0f);
    }

    // Dipanggil sekali di awal tiap callback audio
    void prepare() {
        mNowCompOn = mCompOn.load(std::memory_order_relaxed);
        mNowThreshold = mThreshold.load(std::memory_order_relaxed);
        mNowSlope = 1.0f - 1.0f / mRatio.load(std::memory_order_relaxed);
        mAttackCoef = coef(mAttackMs.load(std::memory_order_relaxed));
        mReleaseCoef = coef(mReleaseMs.load(std::memory_order_relaxed));
        mMakeupTarget = mNowCompOn
                ? mMakeup.load(std::memory_order_relaxed) : 0.0f;
        mNowLimitOn = mLimitOn.load(std::memory_order_relaxed);
        mNowCeiling = std::pow(10.0f,
                mCeiling.load(std::memory_order_relaxed) / 20.0f);
        mLimitCoef = coef(mLimitReleaseMs.load(std::memory_order_relaxed));
        mSwitchCoef = coef(20.0f);
        mPeakReduction = 0.0f;
        mMinLimitGain = 1.0f;
    }

    void process(float& left, float& right) {
        // --- Compressor (knee lembut 6 dB) ---
        float wanted = 0.0f;
        if (mNowCompOn) {
            const float peak = std::max(std::fabs(left), std::fabs(right));
            const float over =
                    20.0f * std::log10(peak + 1.0e-9f) - mNowThreshold;
            if (over >= 3.0f) {
                wanted = mNowSlope * over;
            } else if (over > -3.0f) {
                wanted = mNowSlope * (over + 3.0f) * (over + 3.0f) / 12.0f;
            }
        }
        const float step = !mNowCompOn ? mSwitchCoef
                : (wanted > mReduction ? mAttackCoef : mReleaseCoef);
        mReduction += (wanted - mReduction) * step;
        mMakeupNow += (mMakeupTarget - mMakeupNow) * mSwitchCoef;
        const float compGain =
                std::pow(10.0f, (mMakeupNow - mReduction) / 20.0f);
        left *= compGain;
        right *= compGain;
        mPeakReduction = std::max(mPeakReduction, mReduction);

        // --- Limiter: attack seketika, jadi puncak tidak lewat batas ---
        const float peak = std::max(std::fabs(left), std::fabs(right));
        const float needed = (mNowLimitOn && peak > mNowCeiling)
                ? mNowCeiling / peak : 1.0f;
        if (needed < mLimitGain) {
            mLimitGain = needed;
        } else {
            mLimitGain += (needed - mLimitGain) * mLimitCoef;
        }
        left *= mLimitGain;
        right *= mLimitGain;
        mMinLimitGain = std::min(mMinLimitGain, mLimitGain);
    }

    void publish() {
        mCompMeter.store(mPeakReduction, std::memory_order_relaxed);
        mLimitMeter.store(-20.0f * std::log10(std::max(mMinLimitGain, 1.0e-6f)),
                std::memory_order_relaxed);
    }

private:
    static float limit(float v, float low, float high) {
        return std::max(low, std::min(high, v));
    }
    float coef(float ms) const {
        return 1.0f - std::exp(-1.0f / (ms * 0.001f * mRate));
    }

    std::atomic<bool> mCompOn{false};
    std::atomic<bool> mLimitOn{false};
    std::atomic<float> mThreshold{-18.0f};
    std::atomic<float> mRatio{3.0f};
    std::atomic<float> mAttackMs{10.0f};
    std::atomic<float> mReleaseMs{150.0f};
    std::atomic<float> mMakeup{0.0f};
    std::atomic<float> mCeiling{-3.0f};
    std::atomic<float> mLimitReleaseMs{100.0f};
    std::atomic<float> mCompMeter{0.0f};
    std::atomic<float> mLimitMeter{0.0f};

    float mRate = 48000.0f;
    float mReduction = 0.0f, mMakeupNow = 0.0f, mLimitGain = 1.0f;
    bool mNowCompOn = false, mNowLimitOn = false;
    float mNowThreshold = -18.0f, mNowSlope = 0.0f, mNowCeiling = 1.0f;
    float mAttackCoef = 1.0f, mReleaseCoef = 1.0f, mLimitCoef = 1.0f;
    float mSwitchCoef = 1.0f, mMakeupTarget = 0.0f;
    float mPeakReduction = 0.0f, mMinLimitGain = 1.0f;
};

// ===== OUTPUT: delay, gain, mute, balik fase per channel =====
static constexpr int kDelaySize = 16384; // harus pangkat 2
static constexpr int kDelayMask = kDelaySize - 1;

class OutputStage {
public:
    void set(int ch, float delayMs, float gainDb, bool mute, bool invert) {
        if (ch < 0 || ch > 1) return;
        Ch& c = mCh[ch];
        c.delayMs.store(std::max(0.0f, std::min(100.0f, delayMs)));
        const float lin = mute ? 0.0f : std::pow(10.0f,
                std::max(-60.0f, std::min(6.0f, gainDb)) / 20.0f);
        c.gain.store(invert ? -lin : lin);
    }

    void reset(float sampleRate) {
        mRate = sampleRate;
        mGainCoef = 1.0f - std::exp(-1.0f / (0.01f * sampleRate)); // ~10 ms
        for (Ch& c : mCh) {
            c.buf.fill(0.0f);
            c.write = 0;
            c.delayNow = targetSamples(c);
            c.gainNow = c.gain.load();
        }
    }

    void process(float& left, float& right) {
        left = run(mCh[0], left);
        right = run(mCh[1], right);
    }

private:
    struct Ch {
        std::atomic<float> delayMs{0.0f};
        std::atomic<float> gain{1.0f};
        std::array<float, kDelaySize> buf{};
        int32_t write = 0;
        float delayNow = 0.0f;
        float gainNow = 1.0f;
    };

    float targetSamples(const Ch& c) const {
        return std::min(c.delayMs.load(std::memory_order_relaxed) * 0.001f * mRate,
                static_cast<float>(kDelaySize - 2));
    }

    float run(Ch& c, float x) {
        c.buf[c.write] = x;

        // Delay berubah pelan-pelan (maks 0,05 sampel per sampel) supaya tidak "klik"
        const float diff = targetSamples(c) - c.delayNow;
        c.delayNow += std::max(-0.05f, std::min(0.05f, diff));

        const float pos = static_cast<float>(c.write) - c.delayNow;
        const int32_t i0 = static_cast<int32_t>(std::floor(pos));
        const float frac = pos - static_cast<float>(i0);
        const float a = c.buf[i0 & kDelayMask];
        const float b = c.buf[(i0 + 1) & kDelayMask];
        c.write = (c.write + 1) & kDelayMask;

        c.gainNow += (c.gain.load(std::memory_order_relaxed) - c.gainNow) * mGainCoef;
        return (a + (b - a) * frac) * c.gainNow;
    }

    std::array<Ch, 2> mCh;
    float mRate = 48000.0f;
    float mGainCoef = 1.0f;
};

class PcmEngine : public oboe::AudioStreamDataCallback,
                  public oboe::AudioStreamErrorCallback {
public:
    PcmEngine() {
        for (auto& channel : mEqTarget) {
            for (int b = 0; b < kEqBands; ++b) channel[b].freq.store(kEqFreqs[b]);
        }
    }

    void setEqBand(int channel, int band, float freq, float gainDb, float q) {
        if (channel < 0 || channel > 1 || band < 0 || band >= kEqBands) return;
        EqTarget& t = mEqTarget[channel][band];
        t.freq.store(std::max(20.0f, std::min(20000.0f, freq)));
        t.gainDb.store(std::max(-12.0f, std::min(12.0f, gainDb)));
        t.q.store(std::max(0.3f, std::min(10.0f, q)));
    }

    void setOutput(int ch, float delayMs, float gainDb, bool mute, bool invert) {
        mOutput.set(ch, delayMs, gainDb, mute, invert);
    }

    void setMonoSum(bool on) {
        mMonoTarget.store(on ? 1.0f : 0.0f);
    }

    Dynamics& dynamics() { return mDynamics; }

    // filter: 0 = HPF, 1 = LPF
    void setCrossover(int channel, int filter, int type, float freq) {
        if (channel < 0 || channel > 1 || filter < 0 || filter > 1) return;
        if (type < 0 || type >= kXoTypes) return;
        XoTarget& t = mXoTarget[channel][filter];
        t.freq.store(std::max(20.0f, std::min(20000.0f, freq)));
        t.type.store(type);
    }

    void setEqBypass(bool bypass) {
        mEqBypass.store(bypass);
    }

    // Koefisien FIR baru (simetris = linear-phase). Bank kedua diisi dulu lalu ditukar,
    // jadi thread audio tidak pernah membaca koefisien setengah jadi.
    void setFir(const float* coef, int count) {
        std::lock_guard<std::mutex> lock(mFirMutex);
        const int cur = mFirBank.load(std::memory_order_relaxed);
        const int next = 1 - cur;
        int taps = 0;
        if (coef != nullptr && count > 0) {
            const int n = std::min(count, kFirMax);
            taps = (n + 7) & ~7;           // kelipatan 8, sisanya nol
            for (int i = 0; i < taps; ++i) mFirCoef[next][i] = i < n ? coef[i] : 0.0f;
        }
        mFirBankTaps[next] = taps;
        mFirBank.store(next, std::memory_order_release);
    }

    void setFirEnabled(bool enabled) {
        mFirOn.store(enabled, std::memory_order_relaxed);
    }

    // Stream terputus (ganti rute audio, Bluetooth, fokus audio, dll):
    // buka ulang tanpa menghapus isi antrian.
    void onErrorAfterClose(oboe::AudioStream*, oboe::Result) override {
        if (!mWanted.load()) return;
        std::thread([this]() { reopenAfterError(); }).detach();
    }

    // ===== GENERATOR TES (lewat EQ, crossover, output, dynamics) =====
    // mode: 1 = pink noise, 2 = sine, 3 = sweep 20 Hz-20 kHz, 4 = klik polaritas
    // channel: 0 = L, 1 = R, 2 = L+R. levelDb = RMS dBFS (dibatasi -60..-12).
    bool genStart(int mode, float freq, float levelDb, int channel) {
        if (mode < 1 || mode > 4) return false;
        mGenFreq.store(std::max(20.0f, std::min(20000.0f, freq)));
        mGenLevelDb.store(std::max(-60.0f, std::min(-12.0f, levelDb)));
        mGenChannel.store(std::max(0, std::min(2, channel)));
        bool needStart;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            needStart = !mWanted.load();
        }
        if (needStart) {
            if (!start(48000)) return false;
            std::lock_guard<std::mutex> lock(mMutex);
            mGenOwns = true;
        }
        mGenMode.store(mode);
        return true;
    }

    void genStop() {
        mGenMode.store(0);
        // beri waktu fade-out (~20 ms) sebelum stream ditutup
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        bool own;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            own = mGenOwns;
            mGenOwns = false;
        }
        if (own) stop();
    }

    // Dipanggil saat sumber lain (MP3 / YouTube) mengambil alih stream
    void genForceOff() {
        mGenMode.store(0);
        std::lock_guard<std::mutex> lock(mMutex);
        mGenOwns = false;
    }

    int genState() const { return mGenMode.load(std::memory_order_relaxed); }

    // ===== ANALYZER SPEKTRUM (RTA) =====
    // Pita 1/3 oktaf 20 Hz - 20 kHz dari sinyal akhir (mono), dBFS
    // (sinus skala penuh = 0 dBFS). -120 = tidak ada sinyal.
    static constexpr int kRtaBands = 31;
    // Sumber: 0 = sinyal keluaran (setelah DSP), 1 = mikrofon
    void setRtaSource(int source) {
        mRtaSource.store(source == 1 ? 1 : 0, std::memory_order_relaxed);
    }

    // Sampel mikrofon (mono, 48 kHz) dari Kotlin
    void micWrite(const float* samples, int count) {
        uint64_t w = mMicWrite.load(std::memory_order_relaxed);
        for (int i = 0; i < count; ++i) mMicBuf[(w + i) & kRtaMask] = samples[i];
        mMicWrite.store(w + count, std::memory_order_release);
    }

    void micReset() {
        mMicWrite.store(0, std::memory_order_relaxed);
    }

    void spectrum(float* out) {
        for (int b = 0; b < kRtaBands; ++b) out[b] = -120.0f;
        const bool mic = mRtaSource.load(std::memory_order_relaxed) == 1;
        if (!mic && !mWanted.load(std::memory_order_relaxed)) return;
        const uint64_t w = (mic ? mMicWrite : mRtaWrite).load(std::memory_order_acquire);
        if (w < kRtaSize) return;
        const float* ring = mic ? mMicBuf.data() : mRtaBuf.data();

        std::lock_guard<std::mutex> lock(mRtaMutex);
        if (mRtaRe.empty()) rtaInit();
        const float rate = mic ? kMicRate : mSampleRate;
        const uint64_t first = w - kRtaSize;
        for (int n = 0; n < kRtaSize; ++n) {
            mRtaRe[n] = ring[(first + n) & kRtaMask] * mRtaWin[n];
            mRtaIm[n] = 0.0f;
        }
        fft(mRtaRe.data(), mRtaIm.data(), kRtaSize);

        const int half = kRtaSize / 2;
        const float binHz = rate / kRtaSize;
        // (2 / sum jendela)^2, sum Hann = N/2 ; dibagi ENBW 1,5
        const float norm = (4.0f / (0.25f * kRtaSize * kRtaSize)) / 1.5f;
        for (int b = 0; b < kRtaBands; ++b) {
            const float centre = 20.0f * std::pow(2.0f, b / 3.0f) * 1.0f;
            const float lo = centre / 1.12246f, hi = centre * 1.12246f;
            const int k0 = std::max(1, static_cast<int>(std::ceil(lo / binHz)));
            const int k1 = std::min(half - 1, static_cast<int>(std::floor(hi / binHz)));
            float power = 0.0f;
            if (k1 >= k0) {
                for (int k = k0; k <= k1; ++k)
                    power += mRtaRe[k] * mRtaRe[k] + mRtaIm[k] * mRtaIm[k];
            } else {
                // pita lebih sempit dari satu bin: ambil bin terdekat, skala lebar
                const int k = std::max(1, std::min(half - 1,
                        static_cast<int>(std::lround(centre / binHz))));
                power = (mRtaRe[k] * mRtaRe[k] + mRtaIm[k] * mRtaIm[k])
                        * std::min(1.0f, (hi - lo) / binHz);
            }
            out[b] = 10.0f * std::log10(power * norm + 1.0e-12f);
        }
    }

    // true kalau ada sampel yang terpotong sejak dibaca terakhir (lalu dihapus)
    bool takeClip() { return mClip.exchange(false, std::memory_order_relaxed); }

    float ratio() const { return mRatio.load(std::memory_order_relaxed); }

    int32_t restarts() const { return mRestarts.load(std::memory_order_relaxed); }

    // Status stream Oboe (angka), -1 kalau sedang dikunci
    int32_t streamState() {
        std::unique_lock<std::mutex> lock(mMutex, std::try_to_lock);
        if (!lock.owns_lock() || !mStream) return -1;
        return static_cast<int32_t>(mStream->getState());
    }

    bool start(int32_t sampleRate) {
        std::lock_guard<std::mutex> lock(mMutex);

        mWanted.store(false);
        closeLocked();

        if (sampleRate <= 0) return false;
        mRestarts.store(0);
        mRateInt = sampleRate;

        mReadFrame.store(0);
        mWriteFrame.store(0);
        mPrimed = false;
        mStarted = false;
        mAdaptive = 0;
        mPos = 0.0;
        mAvgInit = false;
        mRatio.store(1.0f);
        mUnderruns.store(0, std::memory_order_relaxed);

        // Mulai langsung dari posisi fader saat ini
        mCurrentGainL = mTargetGainL.load(std::memory_order_relaxed);
        mCurrentGainR = mTargetGainR.load(std::memory_order_relaxed);
        mSmoothing = 1.0f - std::exp(-1.0f / (0.01f * sampleRate)); // ~10 ms

        mSampleRate = static_cast<float>(sampleRate);
        // Waktu penghalusan EQ ~20 ms, dihitung per blok
        mEqSmoothing = 1.0f - std::exp(-kEqBlock / (0.02f * mSampleRate));
        resetEqLocked();
        resetXoLocked();
        mDynamics.reset(mSampleRate);
        mOutput.reset(mSampleRate);
        mMonoNow = mMonoTarget.load();
        mGenRun = 0;
        mGenGain = 0.0f;
        mGenLevelNow = 0.0f;
        mRtaWrite.store(0, std::memory_order_relaxed);

        if (!openStreamLocked()) return false;
        mWanted.store(true);
        return true;
    }

    bool openStreamLocked() {
        oboe::AudioStreamBuilder builder;
        builder.setDirection(oboe::Direction::Output)
                ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
                ->setSharingMode(oboe::SharingMode::Shared)
                ->setFormat(oboe::AudioFormat::Float)
                ->setChannelCount(2)
                ->setSampleRate(mRateInt)
                ->setUsage(oboe::Usage::Media)
                ->setContentType(oboe::ContentType::Music)
                ->setDataCallback(this)
                ->setErrorCallback(this);

        oboe::Result result = builder.openStream(mStream);
        if (result != oboe::Result::OK || !mStream) {
            mStream.reset();
            return false;
        }

        result = mStream->requestStart();
        if (result != oboe::Result::OK) {
            closeLocked();
            return false;
        }

        return true;
    }

    void reopenAfterError() {
        // beberapa percobaan, karena rute audio baru kadang belum siap
        for (int attempt = 0; attempt < 5; ++attempt) {
            {
                std::lock_guard<std::mutex> lock(mMutex);
                if (!mWanted.load()) return;
                mStream.reset();
                mPrimed = false;
                if (openStreamLocked()) {
                    mRestarts.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
    }

    int32_t write(const int16_t* samples,
                  int32_t sampleCount,
                  int32_t channels) {
        if (samples == nullptr || channels < 1 || channels > 2) {
            return 0;
        }

        const int32_t inputFrames = sampleCount / channels;

        uint64_t writeFrame = mWriteFrame.load(std::memory_order_relaxed);
        const uint64_t readFrame = mReadFrame.load(std::memory_order_acquire);

        const uint64_t queued = writeFrame - readFrame;
        const uint64_t available = kCapacityFrames - queued;

        const int32_t framesToWrite = static_cast<int32_t>(
                std::min<uint64_t>(inputFrames, available));
        for (int32_t i = 0; i < framesToWrite; ++i) {
            const uint64_t index = (writeFrame + i) & kMask;

            const float left =
                    static_cast<float>(samples[i * channels]) / 32768.0f;

            const float right = channels == 2
                    ? static_cast<float>(samples[i * 2 + 1]) / 32768.0f
                    : left;
            mBuffer[index * 2] = left;
            mBuffer[index * 2 + 1] = right;
        }
        mWriteFrame.store(
                writeFrame + framesToWrite,
                std::memory_order_release
        );

        return framesToWrite;
    }

    int64_t queuedFrames() const {
        const uint64_t writeFrame =
                mWriteFrame.load(std::memory_order_acquire);
        const uint64_t readFrame =
                mReadFrame.load(std::memory_order_acquire);

        return static_cast<int64_t>(writeFrame - readFrame);
    }
    float leftLevel() const {
    return mLeftLevel.load(std::memory_order_relaxed);
}

float rightLevel() const {
    return mRightLevel.load(std::memory_order_relaxed);
}
    // Prebuffer (frame). 0 = mati. Dipakai aliran langsung (YouTube) supaya
    // jitter pengiriman data tidak membuat suara putus-putus.
    int32_t underruns() const {
        return mUnderruns.load(std::memory_order_relaxed);
    }

    void setPrebuffer(int32_t frames) {
        mPrebuffer.store(frames < 0 ? 0 : frames, std::memory_order_relaxed);
    }

    void setInputGain(float leftDb, float rightDb, bool muteL, bool muteR) {
        mTargetGainL.store(toLinear(leftDb, muteL), std::memory_order_relaxed);
        mTargetGainR.store(toLinear(rightDb, muteR), std::memory_order_relaxed);
    }

    void stop() {
    mWanted.store(false);
    mGenMode.store(0);
    std::lock_guard<std::mutex> lock(mMutex);

    mLeftLevel.store(0.0f, std::memory_order_relaxed);
    mRightLevel.store(0.0f, std::memory_order_relaxed);

    mGenOwns = false;
    closeLocked();
    mDynamics.clearMeters();
    }
    oboe::DataCallbackResult onAudioReady(
            oboe::AudioStream*,
            void* audioData,
            int32_t numFrames) override {

        auto* output = static_cast<float*>(audioData);

        const uint64_t readFrame =
                mReadFrame.load(std::memory_order_relaxed);
        const uint64_t writeFrame =
                mWriteFrame.load(std::memory_order_acquire);

        // Generator tes: menggantikan sumber selama aktif
        const int genReq = mGenMode.load(std::memory_order_relaxed);
        if (genReq != 0 && genReq != mGenRun) {
            mGenRun = genReq;
            mGenPhase = 0.0;
            mGenT = 0.0;
            mGenTick = 0;
        }
        const bool genRun = mGenRun != 0;
        const float genTargetGain = genReq != 0 ? 1.0f : 0.0f;
        const float genCoef = 1.0f - std::exp(-1.0f / (0.02f * mSampleRate));
        const float genLevelTarget = std::pow(10.0f,
                mGenLevelDb.load(std::memory_order_relaxed) / 20.0f);
        const int genChannel = mGenChannel.load(std::memory_order_relaxed);
        const float genFreq = mGenFreq.load(std::memory_order_relaxed);

        int32_t framesToRead = 0;
        uint64_t advance = 0;
        bool useScratch = false;

        if (genRun) {
            framesToRead = numFrames;
            advance = writeFrame - readFrame; // buang antrian sumber lama
            mPrimed = false;
            mPos = 0.0;
            mAvgInit = false;
        } else {
            const uint64_t available = writeFrame - readFrame;
            const int32_t prebuffer = mPrebuffer.load(std::memory_order_relaxed);
            if (prebuffer > 0) {
                // Penahan adaptif: tiap underrun menambah 100 ms (maks. 1 detik),
                // supaya macet halaman yang lebih lama pun tertahan.
                const int32_t target = std::min(prebuffer + mAdaptive, 48000);
                if (!mPrimed) {
                    if (available >= static_cast<uint64_t>(target)) mPrimed = true;
                } else if (available < static_cast<uint64_t>(numFrames)) {
                    mPrimed = false;
                    mUnderruns.fetch_add(1, std::memory_order_relaxed);
                    mAdaptive = std::min(mAdaptive + 4800, 48000);
                }
            } else {
                mPrimed = true;
            }
            framesToRead = mPrimed ? static_cast<int32_t>(
                    std::min<uint64_t>(available, numFrames)) : 0;
            advance = static_cast<uint64_t>(framesToRead);

            if (prebuffer > 0 && mPrimed && numFrames <= kScratchFrames) {
                // Interpolasi kubik (Catmull-Rom) dengan rasio yang diatur dari
                // selisih isi antrian terhadap target.
                const double target = std::min(prebuffer + mAdaptive, 48000);
                // Isi antrian dirata-ratakan (~4 dtk) supaya gerigi per-paket tidak
                // ikut mengubah laju putar (akan terdengar sebagai getaran nada).
                if (!mAvgInit) {
                    mAvg = static_cast<double>(available);
                    mAvgInit = true;
                } else {
                    mAvg += (static_cast<double>(available) - mAvg) *
                            (static_cast<double>(numFrames) / (4.0 * 48000.0));
                }
                const double err = mAvg - target;
                const double ratio = 1.0 + std::max(-0.08, std::min(0.08, err / 240000.0));
                mRatio.store(static_cast<float>(ratio), std::memory_order_relaxed);

                double pos = mPos;
                int32_t produced = 0;
                for (; produced < numFrames; ++produced) {
                    const int64_t base = static_cast<int64_t>(pos);
                    if (static_cast<uint64_t>(base + 2) >= available) break;
                    const float t = static_cast<float>(pos - base);
                    float acc[2];
                    for (int ch = 0; ch < 2; ++ch) {
                        const float y0 = mBuffer[(((readFrame + kCapacityFrames + base - 1) & kMask) * 2) + ch];
                        const float y1 = mBuffer[(((readFrame + base) & kMask) * 2) + ch];
                        const float y2 = mBuffer[(((readFrame + base + 1) & kMask) * 2) + ch];
                        const float y3 = mBuffer[(((readFrame + base + 2) & kMask) * 2) + ch];
                        acc[ch] = y1 + 0.5f * t * (y2 - y0 +
                                t * (2.0f * y0 - 5.0f * y1 + 4.0f * y2 - y3 +
                                t * (3.0f * (y1 - y2) + y3 - y0)));
                    }
                    mScratch[produced * 2] = acc[0];
                    mScratch[produced * 2 + 1] = acc[1];
                    pos += ratio;
                }
                const int64_t whole = static_cast<int64_t>(pos);
                mPos = pos - static_cast<double>(whole);
                advance = static_cast<uint64_t>(whole);
                framesToRead = produced;
                useScratch = true;
            } else if (!mPrimed) {
                mPos = 0.0;
                mAvgInit = false;
            }
        }

        const float targetL = mTargetGainL.load(std::memory_order_relaxed);
        const float targetR = mTargetGainR.load(std::memory_order_relaxed);
        float leftSum = 0.0f;
        float rightSum = 0.0f;
        bool clipped = false;

        mDynamics.prepare();
        const uint64_t rtaW = mRtaWrite.load(std::memory_order_relaxed);

        const int firBank = mFirBank.load(std::memory_order_acquire);
        const int firTaps = mFirBankTaps[firBank];
        const float* firCoef = mFirCoef[firBank].data();
        const float firTargetMix =
                (mFirOn.load(std::memory_order_relaxed) && firTaps > 0) ? 1.0f : 0.0f;
        mFirStep = 1.0f / std::max(1.0f, 0.01f * mSampleRate);   // crossfade 10 ms

        for (int32_t i = 0; i < framesToRead; ++i) {
            const uint64_t index = (readFrame + i) & kMask;

            if (i % kEqBlock == 0) {
                smoothEq();
                smoothXo();
            }

            // Perubahan gain dihaluskan supaya tidak bunyi "klik"
            mCurrentGainL += (targetL - mCurrentGainL) * mSmoothing;
            mCurrentGainR += (targetR - mCurrentGainR) * mSmoothing;

            // Urutan: input gain -> EQ -> crossover -> dynamics -> pembatas keras
            float sampleL, sampleR;
            if (genRun) {
                mGenGain += (genTargetGain - mGenGain) * genCoef;
                mGenLevelNow += (genLevelTarget - mGenLevelNow) * genCoef;
                const float g = genSample(genFreq) * mGenGain * mGenLevelNow;
                sampleL = (genChannel == 1) ? 0.0f : g;
                sampleR = (genChannel == 0) ? 0.0f : g;
            } else {
                sampleL = (useScratch ? mScratch[i * 2] : mBuffer[index * 2])
                        * mCurrentGainL;
                sampleR = (useScratch ? mScratch[i * 2 + 1] : mBuffer[index * 2 + 1])
                        * mCurrentGainR;
            }

            // Mono sum (L+R)/2 dengan peralihan halus
            mMonoNow += (mMonoTarget.load(std::memory_order_relaxed) - mMonoNow)
                    * mSmoothing;
            if (!genRun && mMonoNow > 0.0f) {
                const float mono = 0.5f * (sampleL + sampleR);
                sampleL += (mono - sampleL) * mMonoNow;
                sampleR += (mono - sampleR) * mMonoNow;
            }

            for (int b = 0; b < kEqBands; ++b) {
                sampleL = mEq[0][b].process(sampleL);
                sampleR = mEq[1][b].process(sampleR);
            }

            // FIR linear-phase (koreksi hasil ukur), crossfade saat on/off
            if (firTargetMix > mFirMix) mFirMix = std::min(firTargetMix, mFirMix + mFirStep);
            else if (firTargetMix < mFirMix) mFirMix = std::max(firTargetMix, mFirMix - mFirStep);
            sampleL = processFir(0, sampleL, firCoef, firTaps);
            sampleR = processFir(1, sampleR, firCoef, firTaps);

            sampleL = processXo(0, sampleL);
            sampleR = processXo(1, sampleR);

            mOutput.process(sampleL, sampleR);
            mDynamics.process(sampleL, sampleR);

            if (std::fabs(sampleL) > 1.0f || std::fabs(sampleR) > 1.0f) clipped = true;
            const float left = std::max(-1.0f, std::min(1.0f, sampleL));
            const float right = std::max(-1.0f, std::min(1.0f, sampleR));

            output[i * 2] = left;
            output[i * 2 + 1] = right;
            mRtaBuf[(rtaW + i) & kRtaMask] = 0.5f * (left + right);
            leftSum += left * left;
            rightSum += right * right;
        }

        if (clipped) mClip.store(true, std::memory_order_relaxed);
        mDynamics.publish();

        // Meter membaca sinyal akhir (sesudah semua proses)
        mLeftLevel.store(
                framesToRead > 0 ? std::sqrt(leftSum / framesToRead) : 0.0f,
                std::memory_order_relaxed);
        mRightLevel.store(
                framesToRead > 0 ? std::sqrt(rightSum / framesToRead) : 0.0f,
                std::memory_order_relaxed);

        for (int32_t i = framesToRead; i < numFrames; ++i) {
            output[i * 2] = 0.0f;
            output[i * 2 + 1] = 0.0f;
            mRtaBuf[(rtaW + i) & kRtaMask] = 0.0f;
        }
        mRtaWrite.store(rtaW + numFrames, std::memory_order_release);

        // Generator selesai fade-out: kembali ke sumber normal
        if (genRun && genReq == 0 && mGenGain < 1.0e-4f) {
            mGenRun = 0;
            mGenGain = 0.0f;
        }

        mReadFrame.store(
                readFrame + advance,
                std::memory_order_release
        );

        return oboe::DataCallbackResult::Continue;
    }

private:
    static constexpr uint64_t kCapacityFrames = 65536;
    static constexpr uint64_t kMask = kCapacityFrames - 1;

    std::array<float, kCapacityFrames * 2> mBuffer{};

    std::atomic<bool> mClip{false};
    std::atomic<int32_t> mPrebuffer{0};
    std::atomic<bool> mWanted{false};
    std::atomic<int32_t> mRestarts{0};
    int32_t mRateInt = 48000;
    bool mPrimed = true;
    bool mStarted = false;
    int32_t mAdaptive = 0; // hanya dipakai thread audio
    // Penyesuaian kecepatan putar halus (aliran langsung): menjaga isi antrian
    // di sekitar target walau jam sumber sedikit berbeda dari jam output.
    static constexpr int32_t kScratchFrames = 4096;
    std::array<float, kScratchFrames * 2> mScratch{};
    double mPos = 0.0;
    double mAvg = 0.0;
    bool mAvgInit = false;
    std::atomic<float> mRatio{1.0f};
    std::atomic<int32_t> mUnderruns{0};
    std::atomic<uint64_t> mReadFrame{0};
    std::atomic<uint64_t> mWriteFrame{0};
    std::atomic<float> mLeftLevel{0.0f};
    std::atomic<float> mRightLevel{0.0f};
    std::atomic<float> mTargetGainL{1.0f};
    std::atomic<float> mTargetGainR{1.0f};
    float mCurrentGainL = 1.0f;
    float mCurrentGainR = 1.0f;
    float mSmoothing = 1.0f;
    std::shared_ptr<oboe::AudioStream> mStream;
    std::mutex mMutex;

    // --- generator tes ---
    std::atomic<int> mGenMode{0};
    std::atomic<float> mGenFreq{1000.0f};
    std::atomic<float> mGenLevelDb{-30.0f};
    std::atomic<int> mGenChannel{2};
    bool mGenOwns = false;          // dijaga mMutex
    int mGenRun = 0;                // hanya thread audio
    float mGenGain = 0.0f, mGenLevelNow = 0.0f;
    double mGenPhase = 0.0, mGenT = 0.0;
    int32_t mGenTick = 0;
    uint32_t mRng = 22222u;
    float mPink[7] = {0, 0, 0, 0, 0, 0, 0};

    static constexpr float kPinkScale = 0.567f; // dikalibrasi: RMS = 1

    float white() {
        mRng ^= mRng << 13; mRng ^= mRng >> 17; mRng ^= mRng << 5;
        return static_cast<float>(static_cast<int32_t>(mRng)) / 2147483648.0f;
    }

    // Keluaran dinormalisasi: RMS 1 (noise) / sinus amplitudo sqrt(2) (RMS 1)
    float genSample(float freq) {
        const float sr = mSampleRate;
        switch (mGenRun) {
        case 1: {
            const float w = white();
            mPink[0] = 0.99886f * mPink[0] + w * 0.0555179f;
            mPink[1] = 0.99332f * mPink[1] + w * 0.0750759f;
            mPink[2] = 0.96900f * mPink[2] + w * 0.1538520f;
            mPink[3] = 0.86650f * mPink[3] + w * 0.3104856f;
            mPink[4] = 0.55000f * mPink[4] + w * 0.5329522f;
            mPink[5] = -0.7616f * mPink[5] - w * 0.0168980f;
            const float pink = mPink[0] + mPink[1] + mPink[2] + mPink[3] +
                    mPink[4] + mPink[5] + mPink[6] + w * 0.5362f;
            mPink[6] = w * 0.115926f;
            const float v = pink * kPinkScale;
            return std::max(-3.0f, std::min(3.0f, v)); // puncak maks. 3x RMS
        }
        case 2: {
            mGenPhase += 2.0 * 3.14159265358979 * freq / sr;
            if (mGenPhase > 6.28318530717959) mGenPhase -= 6.28318530717959;
            return 1.41421356f * static_cast<float>(std::sin(mGenPhase));
        }
        case 3: {
            // sapuan logaritmik 20 Hz -> 20 kHz dalam 15 detik, lalu ulang
            const double period = 15.0;
            mGenT += 1.0 / sr;
            if (mGenT >= period) mGenT -= period;
            const double f = 20.0 * std::pow(1000.0, mGenT / period);
            mGenPhase += 2.0 * 3.14159265358979 * f / sr;
            if (mGenPhase > 6.28318530717959) mGenPhase -= 6.28318530717959;
            return 1.41421356f * static_cast<float>(std::sin(mGenPhase));
        }
        case 4: {
            // satu denyut positif (setengah sinus 5 ms) tiap 1 detik
            const int32_t pulse = static_cast<int32_t>(0.005f * sr);
            const int32_t period = static_cast<int32_t>(sr);
            const int32_t n = mGenTick;
            mGenTick = (mGenTick + 1) % period;
            if (n >= pulse) return 0.0f;
            return 1.41421356f * static_cast<float>(
                    std::sin(3.14159265358979 * n / pulse));
        }
        default: return 0.0f;
        }
    }

    // --- RTA ---
    static constexpr int kRtaSize = 16384;
    static constexpr uint64_t kRtaRing = 32768;
    static constexpr uint64_t kRtaMask = kRtaRing - 1;
    std::array<float, kRtaRing> mRtaBuf{};
    std::atomic<uint64_t> mRtaWrite{0};
    static constexpr float kMicRate = 48000.0f;
    std::array<float, kRtaRing> mMicBuf{};
    std::atomic<uint64_t> mMicWrite{0};
    std::atomic<int> mRtaSource{0};
    std::mutex mRtaMutex;
    std::vector<float> mRtaRe, mRtaIm, mRtaWin, mRtaCos, mRtaSin;

    void rtaInit() {
        mRtaRe.assign(kRtaSize, 0.0f);
        mRtaIm.assign(kRtaSize, 0.0f);
        mRtaWin.resize(kRtaSize);
        mRtaCos.resize(kRtaSize / 2);
        mRtaSin.resize(kRtaSize / 2);
        for (int n = 0; n < kRtaSize; ++n)
            mRtaWin[n] = 0.5f - 0.5f * static_cast<float>(
                    std::cos(2.0 * 3.14159265358979 * n / kRtaSize));
        for (int k = 0; k < kRtaSize / 2; ++k) {
            mRtaCos[k] = static_cast<float>(std::cos(2.0 * 3.14159265358979 * k / kRtaSize));
            mRtaSin[k] = static_cast<float>(-std::sin(2.0 * 3.14159265358979 * k / kRtaSize));
        }
    }

    // FFT radix-2 di tempat (n = kRtaSize)
    void fft(float* re, float* im, int n) {
        for (int i = 1, j = 0; i < n; ++i) {
            int bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); }
        }
        for (int len = 2; len <= n; len <<= 1) {
            const int step = n / len;
            for (int i = 0; i < n; i += len) {
                for (int k = 0; k < len / 2; ++k) {
                    const float wr = mRtaCos[k * step], wi = mRtaSin[k * step];
                    const int a = i + k, b = i + k + len / 2;
                    const float tr = re[b] * wr - im[b] * wi;
                    const float ti = re[b] * wi + im[b] * wr;
                    re[b] = re[a] - tr; im[b] = im[a] - ti;
                    re[a] += tr;        im[a] += ti;
                }
            }
        }
    }

    std::array<std::array<EqTarget, kEqBands>, 2> mEqTarget;
    std::array<std::array<PeakingFilter, kEqBands>, 2> mEq;
    std::atomic<bool> mEqBypass{false};

    // ---- FIR linear-phase ----
    static constexpr int kFirMax = 2048;   // tap maksimum (kelipatan 8)
    struct FirChannel {
        std::array<float, kFirMax * 2> hist{};   // dua kali panjang: bacaan selalu berurutan
        int pos = 0;
    };
    std::array<FirChannel, 2> mFir;
    std::array<std::array<float, kFirMax>, 2> mFirCoef{};
    std::array<int, 2> mFirBankTaps{{0, 0}};
    std::atomic<int> mFirBank{0};
    std::atomic<bool> mFirOn{false};
    std::mutex mFirMutex;
    float mFirMix = 0.0f;
    float mFirStep = 0.0f;

    static float firDot(const float* c, const float* h, int taps) {
        float a0 = 0, a1 = 0, a2 = 0, a3 = 0, a4 = 0, a5 = 0, a6 = 0, a7 = 0;
        for (int i = 0; i < taps; i += 8) {
            a0 += c[i] * h[i];         a1 += c[i + 1] * h[i + 1];
            a2 += c[i + 2] * h[i + 2]; a3 += c[i + 3] * h[i + 3];
            a4 += c[i + 4] * h[i + 4]; a5 += c[i + 5] * h[i + 5];
            a6 += c[i + 6] * h[i + 6]; a7 += c[i + 7] * h[i + 7];
        }
        return ((a0 + a4) + (a1 + a5)) + ((a2 + a6) + (a3 + a7));
    }

    float processFir(int ch, float x, const float* coef, int taps) {
        FirChannel& f = mFir[ch];
        f.pos = (f.pos == 0) ? kFirMax - 1 : f.pos - 1;
        f.hist[f.pos] = x;
        f.hist[f.pos + kFirMax] = x;
        if (taps <= 0 || mFirMix <= 0.0f) return x;
        const float wet = firDot(coef, &f.hist[f.pos], taps);
        return mFirMix >= 1.0f ? wet : x + (wet - x) * mFirMix;
    }

    float mSampleRate = 48000.0f;
    float mEqSmoothing = 1.0f;

    // Awal lagu: pakai setelan terakhir dan kosongkan memori filter
    void resetEqLocked() {
        const bool bypass = mEqBypass.load();
        for (int ch = 0; ch < 2; ++ch) {
            for (int b = 0; b < kEqBands; ++b) {
                PeakingFilter& f = mEq[ch][b];
                f.freq = mEqTarget[ch][b].freq.load();
                f.gainDb = bypass ? 0.0f : mEqTarget[ch][b].gainDb.load();
                f.q = mEqTarget[ch][b].q.load();
                f.z1 = f.z2 = 0.0f;
                f.update(mSampleRate);
            }
        }
    }

    // Geser setelan filter sedikit demi sedikit supaya tidak bunyi "klik".
    // Bypass = semua gain menuju 0 dB.
    void smoothEq() {
        const bool bypass = mEqBypass.load(std::memory_order_relaxed);
        for (int ch = 0; ch < 2; ++ch) {
            for (int b = 0; b < kEqBands; ++b) {
                PeakingFilter& f = mEq[ch][b];
                const EqTarget& t = mEqTarget[ch][b];
                const float freq = t.freq.load(std::memory_order_relaxed);
                const float gain = bypass ? 0.0f
                        : t.gainDb.load(std::memory_order_relaxed);
                const float q = t.q.load(std::memory_order_relaxed);

                if (f.freq == freq && f.gainDb == gain && f.q == q) continue;

                f.freq = approach(f.freq, freq, 0.5f);
                f.gainDb = approach(f.gainDb, gain, 0.01f);
                f.q = approach(f.q, q, 0.005f);
                f.update(mSampleRate);
            }
        }
    }

    Dynamics mDynamics;
    OutputStage mOutput;
    std::atomic<float> mMonoTarget{0.0f};
    float mMonoNow = 0.0f;
    std::array<std::array<XoTarget, 2>, 2> mXoTarget;
    std::array<std::array<XoFilter, 2>, 2> mXo;
    std::array<float, 2> mXoFade{{1.0f, 1.0f}};
    float mXoFadeStep = 0.005f;

    void resetXoLocked() {
        mXoFadeStep = 1.0f / (0.005f * mSampleRate); // fade 5 ms
        for (int ch = 0; ch < 2; ++ch) {
            mXoFade[ch] = 1.0f;
            for (int k = 0; k < 2; ++k) {
                XoFilter& f = mXo[ch][k];
                f.highPass = k == 0;
                f.type = mXoTarget[ch][k].type.load();
                f.freq = mXoTarget[ch][k].freq.load();
                f.clear();
                f.update(mSampleRate);
            }
        }
    }

    void smoothXo() {
        for (int ch = 0; ch < 2; ++ch) {
            for (int k = 0; k < 2; ++k) {
                XoFilter& f = mXo[ch][k];
                const float freq =
                        mXoTarget[ch][k].freq.load(std::memory_order_relaxed);
                if (f.freq == freq) continue;
                f.freq = approach(f.freq, freq, 0.5f);
                f.update(mSampleRate);
            }
        }
    }

    // Ganti slope: suara diturunkan sebentar, filter ditukar, lalu dinaikkan
    float processXo(int ch, float x) {
        const int hpType = mXoTarget[ch][0].type.load(std::memory_order_relaxed);
        const int lpType = mXoTarget[ch][1].type.load(std::memory_order_relaxed);
        const bool changing = hpType != mXo[ch][0].type
                || lpType != mXo[ch][1].type;

        mXoFade[ch] = changing
                ? std::max(0.0f, mXoFade[ch] - mXoFadeStep)
                : std::min(1.0f, mXoFade[ch] + mXoFadeStep);

        if (changing && mXoFade[ch] == 0.0f) {
            const int types[2] = {hpType, lpType};
            for (int k = 0; k < 2; ++k) {
                XoFilter& f = mXo[ch][k];
                if (f.type == types[k]) continue;
                f.type = types[k];
                f.clear();
                f.update(mSampleRate);
            }
        }

        return mXo[ch][1].process(mXo[ch][0].process(x)) * mXoFade[ch];
    }

    float approach(float current, float target, float snap) const {
        const float next = current + (target - current) * mEqSmoothing;
        return std::fabs(target - next) < snap ? target : next;
    }

    static float toLinear(float db, bool mute) {
        if (mute) return 0.0f;
        const float limited = std::max(-60.0f, std::min(12.0f, db));
        return std::pow(10.0f, limited / 20.0f);
    }

    void closeLocked() {
        if (mStream) {
            mStream->requestStop();
            mStream->close();
            mStream.reset();
        }
    }
};

static PcmEngine gPcmEngine;

extern "C"
JNIEXPORT jfloat JNICALL
Java_com_asaudio_dlms_NativeDsp_getPcmRatio(
        JNIEnv*,
        jobject) {
    return gPcmEngine.ratio();
}

extern "C"
JNIEXPORT jint JNICALL
Java_com_asaudio_dlms_NativeDsp_getPcmRestarts(
        JNIEnv*,
        jobject) {
    return gPcmEngine.restarts();
}

extern "C"
JNIEXPORT jint JNICALL
Java_com_asaudio_dlms_NativeDsp_getPcmStreamState(
        JNIEnv*,
        jobject) {
    return gPcmEngine.streamState();
}

extern "C"
JNIEXPORT jint JNICALL
Java_com_asaudio_dlms_NativeDsp_getPcmUnderruns(
        JNIEnv*,
        jobject) {
    return gPcmEngine.underruns();
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_setPcmPrebuffer(
        JNIEnv*,
        jobject,
        jint frames) {
    gPcmEngine.setPrebuffer(frames);
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_setInputGain(
        JNIEnv*,
        jobject,
        jfloat leftDb,
        jfloat rightDb,
        jboolean muteL,
        jboolean muteR) {
    gPcmEngine.setInputGain(
            leftDb, rightDb, muteL == JNI_TRUE, muteR == JNI_TRUE);
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_setEqBand(
        JNIEnv*,
        jobject,
        jint channel,
        jint band,
        jfloat freq,
        jfloat gainDb,
        jfloat q) {
    gPcmEngine.setEqBand(channel, band, freq, gainDb, q);
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_setOutput(
        JNIEnv*,
        jobject,
        jint channel,
        jfloat delayMs,
        jfloat gainDb,
        jboolean mute,
        jboolean invert) {
    gPcmEngine.setOutput(
            channel, delayMs, gainDb, mute == JNI_TRUE, invert == JNI_TRUE);
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_setMonoSum(
        JNIEnv*,
        jobject,
        jboolean on) {
    gPcmEngine.setMonoSum(on == JNI_TRUE);
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_setCompressor(
        JNIEnv*,
        jobject,
        jboolean on,
        jfloat thresholdDb,
        jfloat ratio,
        jfloat attackMs,
        jfloat releaseMs,
        jfloat makeupDb) {
    gPcmEngine.dynamics().setCompressor(
            on == JNI_TRUE, thresholdDb, ratio, attackMs, releaseMs, makeupDb);
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_setLimiter(
        JNIEnv*,
        jobject,
        jboolean on,
        jfloat ceilingDb,
        jfloat releaseMs) {
    gPcmEngine.dynamics().setLimiter(on == JNI_TRUE, ceilingDb, releaseMs);
}

extern "C"
JNIEXPORT jfloat JNICALL
Java_com_asaudio_dlms_NativeDsp_getCompReduction(
        JNIEnv*,
        jobject) {
    return gPcmEngine.dynamics().compReductionDb();
}

extern "C"
JNIEXPORT jfloat JNICALL
Java_com_asaudio_dlms_NativeDsp_getLimiterReduction(
        JNIEnv*,
        jobject) {
    return gPcmEngine.dynamics().limitReductionDb();
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_setCrossover(
        JNIEnv*,
        jobject,
        jint channel,
        jint filter,
        jint type,
        jfloat freq) {
    gPcmEngine.setCrossover(channel, filter, type, freq);
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_setEqBypass(
        JNIEnv*,
        jobject,
        jboolean bypass) {
    gPcmEngine.setEqBypass(bypass == JNI_TRUE);
}

extern "C"
JNIEXPORT jboolean JNICALL
Java_com_asaudio_dlms_NativeDsp_startPcmStream(
        JNIEnv*,
        jobject,
        jint sampleRate) {
    gPcmEngine.genForceOff();
    return gPcmEngine.start(sampleRate) ? JNI_TRUE : JNI_FALSE;
}

extern "C"
JNIEXPORT jint JNICALL
Java_com_asaudio_dlms_NativeDsp_writePcm(
        JNIEnv* env,
        jobject,
        jshortArray samples,
        jint offset,
        jint sampleCount,
        jint channels) {

    if (samples == nullptr || offset < 0 || sampleCount <= 0) {
        return 0;
    }

    const jsize length = env->GetArrayLength(samples);

    if (offset > length || sampleCount > length - offset) {
        return 0;
    }

    jshort* data = env->GetShortArrayElements(samples, nullptr);
    if (data == nullptr) return 0;

    const int32_t written = gPcmEngine.write(
            reinterpret_cast<const int16_t*>(data + offset),
            sampleCount,
            channels
    );

    env->ReleaseShortArrayElements(samples, data, JNI_ABORT);

    return written;
}

extern "C"
JNIEXPORT jlong JNICALL
Java_com_asaudio_dlms_NativeDsp_getPcmQueuedFrames(
        JNIEnv*,
        jobject) {
    return static_cast<jlong>(gPcmEngine.queuedFrames());
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_stopPcmStream(
        JNIEnv*,
        jobject) {
    gPcmEngine.stop();
}
extern "C"
JNIEXPORT jfloat JNICALL
Java_com_asaudio_dlms_NativeDsp_getPcmLeftLevel(
        JNIEnv*,
        jobject) {
    return gPcmEngine.leftLevel();
}

extern "C"
JNIEXPORT jboolean JNICALL
Java_com_asaudio_dlms_NativeDsp_getPcmClip(
        JNIEnv*,
        jobject) {
    return gPcmEngine.takeClip() ? JNI_TRUE : JNI_FALSE;
}

extern "C"
JNIEXPORT jfloat JNICALL
Java_com_asaudio_dlms_NativeDsp_getPcmRightLevel(
        JNIEnv*,
        jobject) {
    return gPcmEngine.rightLevel();
}

extern "C"
JNIEXPORT jboolean JNICALL
Java_com_asaudio_dlms_NativeDsp_genStart(
        JNIEnv*, jobject, jint mode, jfloat freq, jfloat levelDb, jint channel) {
    return gPcmEngine.genStart(mode, freq, levelDb, channel) ? JNI_TRUE : JNI_FALSE;
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_genStop(JNIEnv*, jobject) {
    gPcmEngine.genStop();
}

extern "C"
JNIEXPORT jint JNICALL
Java_com_asaudio_dlms_NativeDsp_genState(JNIEnv*, jobject) {
    return gPcmEngine.genState();
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_setFir(JNIEnv* env, jobject, jfloatArray coeffs) {
    if (coeffs == nullptr) {
        gPcmEngine.setFir(nullptr, 0);
        return;
    }
    const jsize length = env->GetArrayLength(coeffs);
    jfloat* data = env->GetFloatArrayElements(coeffs, nullptr);
    if (data == nullptr) return;
    gPcmEngine.setFir(data, static_cast<int>(length));
    env->ReleaseFloatArrayElements(coeffs, data, JNI_ABORT);
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_setFirEnabled(JNIEnv*, jobject, jboolean enabled) {
    gPcmEngine.setFirEnabled(enabled == JNI_TRUE);
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_setRtaSource(JNIEnv*, jobject, jint source) {
    gPcmEngine.setRtaSource(source);
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_micReset(JNIEnv*, jobject) {
    gPcmEngine.micReset();
}

extern "C"
JNIEXPORT void JNICALL
Java_com_asaudio_dlms_NativeDsp_micWrite(
        JNIEnv* env, jobject, jshortArray samples, jint count) {
    if (samples == nullptr || count <= 0) return;
    const jsize length = env->GetArrayLength(samples);
    const int n = std::min<int>(count, length);
    jshort* data = env->GetShortArrayElements(samples, nullptr);
    if (data == nullptr) return;
    float buffer[4096];
    int done = 0;
    while (done < n) {
        const int chunk = std::min(n - done, 4096);
        for (int i = 0; i < chunk; ++i) buffer[i] = data[done + i] * (1.0f / 32768.0f);
        gPcmEngine.micWrite(buffer, chunk);
        done += chunk;
    }
    env->ReleaseShortArrayElements(samples, data, JNI_ABORT);
}

extern "C"
JNIEXPORT jfloatArray JNICALL
Java_com_asaudio_dlms_NativeDsp_getSpectrum(JNIEnv* env, jobject) {
    float values[PcmEngine::kRtaBands];
    gPcmEngine.spectrum(values);
    jfloatArray result = env->NewFloatArray(PcmEngine::kRtaBands);
    if (result != nullptr)
        env->SetFloatArrayRegion(result, 0, PcmEngine::kRtaBands, values);
    return result;
}
