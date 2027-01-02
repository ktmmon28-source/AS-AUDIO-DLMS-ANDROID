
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

    // Generator tes: 1 = pink noise, 2 = sine, 3 = sweep, 4 = klik polaritas
    external fun genStart(mode: Int, freq: Float, levelDb: Float, channel: Int): Boolean
    external fun genStop()
    external fun genState(): Int

    // Analyzer spektrum: 31 pita 1/3 oktaf (20 Hz - 20 kHz), dBFS
    external fun getSpectrum(): FloatArray

    // Sumber analyzer: 0 = keluaran (setelah DSP), 1 = mikrofon
    external fun setRtaSource(source: Int)
    external fun micReset()
    external fun micWrite(samples: ShortArray, count: Int)

    // FIR linear-phase: koefisien simetris (maks 2048), null = hapus
    external fun setFir(coeffs: FloatArray?)
    external fun setFirEnabled(enabled: Boolean)

    external fun stopPcmStream()
    external fun getPcmLeftLevel(): Float
external fun getPcmRightLevel(): Float
}
