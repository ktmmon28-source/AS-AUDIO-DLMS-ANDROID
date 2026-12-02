(function () {
    if (window.__asHook) return;
    window.__asHook = true;

    var ctx = null, proc = null, mute = null, src = null, tapped = null;
    var dsp = false;

    function ensureCtx() {
        if (ctx) return ctx;
        var AC = window.AudioContext || window.webkitAudioContext;
        try { ctx = new AC({ sampleRate: 48000 }); } catch (e) { ctx = new AC(); }
        proc = ctx.createScriptProcessor(2048, 2, 2);
        mute = ctx.createGain();
        mute.gain.value = 0;
        proc.onaudioprocess = onProc;
        proc.connect(mute);
        mute.connect(ctx.destination);
        try { ASYT.rate(Math.round(ctx.sampleRate)); } catch (e) {}
        return ctx;
    }

    function toBase64(u8) {
        var s = "", step = 8192;
        for (var i = 0; i < u8.length; i += step) {
            s += String.fromCharCode.apply(null, u8.subarray(i, i + step));
        }
        return btoa(s);
    }

    function onProc(e) {
        if (!dsp) return;
        var ib = e.inputBuffer, n = ib.length;
        var L = ib.getChannelData(0);
        var R = ib.numberOfChannels > 1 ? ib.getChannelData(1) : L;
        var out = new Int16Array(n * 2);
        for (var i = 0; i < n; i++) {
            var l = L[i], r = R[i];
            l = l < -1 ? -1 : (l > 1 ? 1 : l);
            r = r < -1 ? -1 : (r > 1 ? 1 : r);
            out[i * 2] = l * 32767;
            out[i * 2 + 1] = r * 32767;
        }
        try { ASYT.pcm(toBase64(new Uint8Array(out.buffer))); } catch (err) {}
    }

    function route() {
        if (!src || !ctx) return;
        try { src.disconnect(); } catch (e) {}
        if (dsp) src.connect(proc); else src.connect(ctx.destination);
    }

    function tap(v) {
        ensureCtx();
        try {
            src = ctx.createMediaElementSource(v);
        } catch (e) {
            try { ASYT.info("tap gagal: " + e.message); } catch (x) {}
            tapped = v;
            return;
        }
        tapped = v;
        route();
        try { ASYT.info("audio YouTube tersambung ke DSP"); } catch (x) {}
    }

    setInterval(function () {
        var v = document.querySelector("video");
        if (v && v !== tapped) tap(v);
        if (ctx && ctx.state === "suspended") { try { ctx.resume(); } catch (e) {} }
    }, 800);

    window.__asSetDsp = function (on) {
        dsp = !!on;
        route();
        if (ctx && ctx.state === "suspended") { try { ctx.resume(); } catch (e) {} }
    };

    window.__asPause = function () {
        var v = document.querySelector("video");
        if (v) { try { v.pause(); } catch (e) {} }
    };
})();
