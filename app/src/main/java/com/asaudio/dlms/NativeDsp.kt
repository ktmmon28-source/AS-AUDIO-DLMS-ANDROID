
package com.asaudio.dlms

object NativeDsp {

    init {
        System.loadLibrary("as_audio_dsp")
    }

    external fun getEngineStatus(): String
    external fun setEqBand(channel: Int, band: Int, freq: Float, gainDb: Float, q: Float)
    external fun setCrossover(channel: Int, filter: Int, type: Int, freq: Float)
    external fun setCompressor(
        on: Boolean,
        thresholdDb: Float,
        ratio: Float,
        attackMs: Float,
        releaseMs: Float,
        makeupDb: Float
    )
    external fun setLimiter(on: Boolean, ceilingDb: Float, releaseMs: Float)
    external fun getCompReduction(): Float
    external fun getLimiterReduction(): Float
    external fun setOutput(
        channel: Int,
        delayMs: Float,
        gainDb: Float,
        mute: Boolean,
        invert: Boolean
    )
    external fun setMonoSum(on: Boolean)
    external fun setEqBypass(bypass: Boolean)
    external fun setInputGain(
        leftDb: Float,
        rightDb: Float,
        muteL: Boolean,
        muteR: Boolean
    )
    external fun startTestTone(): Boolean
    external fun stopTestTone()
        external fun startPcmStream(sampleRate: Int): Boolean

    external fun writePcm(
        samples: ShortArray,
        offset: Int,
        sampleCount: Int,
        channels: Int
    ): Int

    external fun getPcmQueuedFrames(): Long

    external fun setPcmPrebuffer(frames: Int)

    external fun getPcmUnderruns(): Int
    external fun getPcmRestarts(): Int
    external fun getPcmClip(): Boolean
    external fun getPcmRatio(): Float
    external fun getPcmStreamState(): Int

    external fun stopPcmStream()
    external fun getPcmLeftLevel(): Float
external fun getPcmRightLevel(): Float
}
