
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

class PcmEngine : public oboe::AudioStreamDataCallback {
public:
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

            // Perubahan gain dihaluskan supaya tidak bunyi "klik"
            mCurrentGainL += (targetL - mCurrentGainL) * mSmoothing;
            mCurrentGainR += (targetR - mCurrentGainR) * mSmoothing;

            const float left = std::max(-1.0f, std::min(1.0f,
                    mBuffer[index * 2] * mCurrentGainL));
            const float right = std::max(-1.0f, std::min(1.0f,
                    mBuffer[index * 2 + 1] * mCurrentGainR));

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
