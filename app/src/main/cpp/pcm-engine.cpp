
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

// ===== PARAMETRIC EQ =====
static constexpr int kEqBands = 5;
static constexpr int kEqBlock = 32; // koefisien diperbarui tiap 32 frame
static constexpr float kEqFreqs[kEqBands] = {60.0f, 250.0f, 1000.0f, 4000.0f, 12000.0f};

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

class PcmEngine : public oboe::AudioStreamDataCallback {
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

    void setEqBypass(bool bypass) {
        mEqBypass.store(bypass);
    }

    bool start(int32_t sampleRate) {
        std::lock_guard<std::mutex> lock(mMutex);

        closeLocked();

        if (sampleRate <= 0) return false;

        mReadFrame.store(0);
        mWriteFrame.store(0);

        // Mulai langsung dari posisi fader saat ini
        mCurrentGainL = mTargetGainL.load(std::memory_order_relaxed);
        mCurrentGainR = mTargetGainR.load(std::memory_order_relaxed);
        mSmoothing = 1.0f - std::exp(-1.0f / (0.01f * sampleRate)); // ~10 ms

        mSampleRate = static_cast<float>(sampleRate);
        // Waktu penghalusan EQ ~20 ms, dihitung per blok
        mEqSmoothing = 1.0f - std::exp(-kEqBlock / (0.02f * mSampleRate));
        resetEqLocked();

        oboe::AudioStreamBuilder builder;
        builder.setDirection(oboe::Direction::Output)
                ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
                ->setSharingMode(oboe::SharingMode::Shared)
                ->setFormat(oboe::AudioFormat::Float)
                ->setChannelCount(2)
                ->setSampleRate(sampleRate)
                ->setUsage(oboe::Usage::Media)
                ->setContentType(oboe::ContentType::Music)
                ->setDataCallback(this);

        oboe::Result result = builder.openStream(mStream);
        if (result != oboe::Result::OK || !mStream) {
            return false;
        }

        result = mStream->requestStart();
        if (result != oboe::Result::OK) {
            closeLocked();
            return false;
        }

        return true;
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
        __android_log_print(
        ANDROID_LOG_INFO,
        "AS_AUDIO_METER",
        "sampleCount=%d channels=%d inputFrames=%d framesToWrite=%d",
        sampleCount, channels, inputFrames, framesToWrite
);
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
    void setInputGain(float leftDb, float rightDb, bool muteL, bool muteR) {
        mTargetGainL.store(toLinear(leftDb, muteL), std::memory_order_relaxed);
        mTargetGainR.store(toLinear(rightDb, muteR), std::memory_order_relaxed);
    }

    void stop() {
    std::lock_guard<std::mutex> lock(mMutex);

    mLeftLevel.store(0.0f, std::memory_order_relaxed);
    mRightLevel.store(0.0f, std::memory_order_relaxed);

    closeLocked();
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

        const uint64_t available = writeFrame - readFrame;
        const int32_t framesToRead = static_cast<int32_t>(
                std::min<uint64_t>(available, numFrames));
        
        const float targetL = mTargetGainL.load(std::memory_order_relaxed);
        const float targetR = mTargetGainR.load(std::memory_order_relaxed);
        float leftSum = 0.0f;
        float rightSum = 0.0f;

        for (int32_t i = 0; i < framesToRead; ++i) {
            const uint64_t index = (readFrame + i) & kMask;

            if (i % kEqBlock == 0) smoothEq();

            // Perubahan gain dihaluskan supaya tidak bunyi "klik"
            mCurrentGainL += (targetL - mCurrentGainL) * mSmoothing;
            mCurrentGainR += (targetR - mCurrentGainR) * mSmoothing;

            // Urutan: input gain -> EQ -> pembatas keras
            float sampleL = mBuffer[index * 2] * mCurrentGainL;
            float sampleR = mBuffer[index * 2 + 1] * mCurrentGainR;

            for (int b = 0; b < kEqBands; ++b) {
                sampleL = mEq[0][b].process(sampleL);
                sampleR = mEq[1][b].process(sampleR);
            }

            const float left = std::max(-1.0f, std::min(1.0f, sampleL));
            const float right = std::max(-1.0f, std::min(1.0f, sampleR));

            output[i * 2] = left;
            output[i * 2 + 1] = right;
            leftSum += left * left;
            rightSum += right * right;
        }

        // Meter membaca sinyal sesudah fader
        mLeftLevel.store(
                framesToRead > 0 ? std::sqrt(leftSum / framesToRead) : 0.0f,
                std::memory_order_relaxed);
        mRightLevel.store(
                framesToRead > 0 ? std::sqrt(rightSum / framesToRead) : 0.0f,
                std::memory_order_relaxed);

        for (int32_t i = framesToRead; i < numFrames; ++i) {
            output[i * 2] = 0.0f;
            output[i * 2 + 1] = 0.0f;
        }

        mReadFrame.store(
                readFrame + framesToRead,
                std::memory_order_release
        );

        return oboe::DataCallbackResult::Continue;
    }

private:
    static constexpr uint64_t kCapacityFrames = 65536;
    static constexpr uint64_t kMask = kCapacityFrames - 1;

    std::array<float, kCapacityFrames * 2> mBuffer{};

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

    std::array<std::array<EqTarget, kEqBands>, 2> mEqTarget;
    std::array<std::array<PeakingFilter, kEqBands>, 2> mEq;
    std::atomic<bool> mEqBypass{false};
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
JNIEXPORT jfloat JNICALL
Java_com_asaudio_dlms_NativeDsp_getPcmRightLevel(
        JNIEnv*,
        jobject) {
    return gPcmEngine.rightLevel();
}
