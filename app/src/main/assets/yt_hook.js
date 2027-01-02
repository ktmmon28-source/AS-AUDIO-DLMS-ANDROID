(function () {
    if (window.__asHook) return;
    window.__asHook = true;

    // Halaman selalu dianggap terlihat: YouTube menjeda video sendiri begitu
    // halaman "tersembunyi" (pindah aplikasi / layar mati). Tanpa jeda itu,
    // suara tidak putus sama sekali.
    try {
        var vis = function (o, k, val) {
            try { Object.defineProperty(o, k, { get: function () { return val; }, configurable: true }); } catch (e) {}
        };
        vis(document, "hidden", false);
        vis(document, "webkitHidden", false);
        vis(document, "visibilityState", "visible");
        vis(document, "webkitVisibilityState", "visible");
        var eat = function (e) { try { e.stopImmediatePropagation(); } catch (x) {} };
        document.addEventListener("visibilitychange", eat, true);
        document.addEventListener("webkitvisibilitychange", eat, true);
        window.addEventListener("visibilitychange", eat, true);
        window.addEventListener("pagehide", eat, true);
        window.addEventListener("freeze", eat, true);
    } catch (e) {}

    var ctx = null, proc = null, mute = null, src = null, tapped = null;
    var dsp = false, initializing = false;

    var WORKLET =
        "class P extends AudioWorkletProcessor{" +
        "constructor(){super();this.n=0;this.l=new Float32Array(2048);this.r=new Float32Array(2048);}" +
        "process(i){var a=i[0];if(!a||!a[0])return true;var L=a[0],R=a[1]||a[0];" +
        "for(var k=0;k<L.length;k++){this.l[this.n]=L[k];this.r[this.n]=R[k];this.n++;" +
        "if(this.n===2048){this.port.postMessage({l:this.l,r:this.r},[this.l.buffer,this.r.buffer]);" +
        "this.l=new Float32Array(2048);this.r=new Float32Array(2048);this.n=0;}}return true;}}" +
        "registerProcessor('as-tap',P);";

    function toBase64(u8) {
        var s = "", step = 8192;
        for (var i = 0; i < u8.length; i += step) {
            s += String.fromCharCode.apply(null, u8.subarray(i, i + step));
        }
        return btoa(s);
    }

    function send(L, R) {
        if (!dsp) return;
        var n = L.length;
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

    function info(m) { try { ASYT.info(m); } catch (e) {} }

    function link(cb) {
        proc.connect(mute);
        mute.connect(ctx.destination);
        try { ASYT.rate(Math.round(ctx.sampleRate)); } catch (e) {}
        initializing = false;
        cb();
    }

    // AudioWorklet berjalan di thread audio (tidak terganggu halaman yang sibuk);
    // kalau gagal dimuat, jatuh ke ScriptProcessor.
    function init(cb) {
        if (ctx) { cb(); return; }
        initializing = true;
        var AC = window.AudioContext || window.webkitAudioContext;
        try { ctx = new AC({ sampleRate: 48000 }); } catch (e) { ctx = new AC(); }
        ctx.onstatechange = function () { info("ctx " + ctx.state); };
        mute = ctx.createGain();
        // Bukan 0 mutlak: -80 dB tidak terdengar, tapi keluaran tidak dianggap
        // "hening total" sehingga jam audio halaman tetap mengikuti perangkat.
        mute.gain.value = 0.0001;

        function useScriptProcessor(why) {
            info("ScriptProcessor dipakai" + (why ? " (" + why + ")" : ""));
            proc = ctx.createScriptProcessor(4096, 2, 2);
            proc.onaudioprocess = function (e) {
                var ib = e.inputBuffer;
                send(ib.getChannelData(0),
                     ib.numberOfChannels > 1 ? ib.getChannelData(1) : ib.getChannelData(0));
            };
            link(cb);
        }

        function useWorklet(tag) {
            proc = new AudioWorkletNode(ctx, "as-tap", {
                numberOfInputs: 1, numberOfOutputs: 1, outputChannelCount: [2]
            });
            proc.port.onmessage = function (e) { send(e.data.l, e.data.r); };
            info("worklet (" + tag + ")");
            link(cb);
        }

        function viaBlob(why1) {
            var url;
            try {
                url = URL.createObjectURL(new Blob([WORKLET], { type: "text/javascript" }));
            } catch (e) { useScriptProcessor("blob: " + e.message); return; }
            ctx.audioWorklet.addModule(url).then(function () {
                useWorklet("blob");
            }).catch(function (err) {
                useScriptProcessor("url: " + why1 + " / blob: " + (err && err.message));
            });
        }

        if (ctx.audioWorklet && window.Blob && window.URL && URL.createObjectURL) {
            ctx.audioWorklet.addModule(location.origin + "/__astap.js").then(function () {
                useWorklet("url");
            }).catch(function (err) {
                viaBlob(err && err.message);
            });
        } else {
            useScriptProcessor("tanpa worklet");
        }
    }

    function route() {
        if (!src || !ctx || !proc) return;
        try { src.disconnect(); } catch (e) {}
        if (dsp) src.connect(proc); else src.connect(ctx.destination);
    }

    // Latar belakang: kalau video terjeda sendiri (bukan lewat tombol Jeda),
    // lanjutkan lagi.
    var bg = false, wasPlaying = false, userPaused = false;

    function onVideoPause() {
        var v = tapped;
        info("video pause (latar=" + bg + ")");
        if (bg && wasPlaying && !userPaused && v && !v.ended) {
            setTimeout(function () {
                if (bg && !userPaused && v.paused && !v.ended) {
                    try { v.play(); info("video dilanjutkan otomatis"); } catch (e) {}
                }
            }, 30);
        }
    }

    window.__asBg = function (on) {
        bg = !!on;
        var v = tapped || document.querySelector("video");
        if (bg && v) wasPlaying = !v.paused;
        if (ctx && ctx.state === "suspended") { try { ctx.resume(); } catch (e) {} }
    };

    function tap(v) {
        tapped = v;
        try { v.addEventListener("pause", onVideoPause); } catch (e) {}
        init(function () {
            try {
                src = ctx.createMediaElementSource(v);
            } catch (e) {
                info("tap gagal: " + e.message);
                return;
            }
            route();
            info("audio YouTube tersambung ke DSP");
        });
    }

    setInterval(function () {
        var v = document.querySelector("video");
        if (v && v !== tapped && !initializing) tap(v);
        if (ctx && ctx.state === "suspended") { try { ctx.resume(); } catch (e) {} }
    }, 800);

    // Kecepatan putar video terhadap jam dinding (1,000 = normal), jendela ~10 dtk
    var vs = [];
    setInterval(function () {
        var v = tapped;
        if (!v || v.paused || v.seeking || v.readyState < 3) { vs = []; return; }
        var now = performance.now();
        vs.push([now, v.currentTime]);
        while (vs.length > 1 && now - vs[0][0] > 10000) vs.shift();
        var dt = (now - vs[0][0]) / 1000;
        if (dt >= 3) {
            try { ASYT.vrate((v.currentTime - vs[0][1]) / dt); } catch (e) {}
        }
    }, 1000);

    window.__asSetDsp = function (on) {
        dsp = !!on;
        route();
        if (ctx && ctx.state === "suspended") { try { ctx.resume(); } catch (e) {} }
    };

    window.__asPause = function () {
        userPaused = true;
        var v = document.querySelector("video");
        if (v) { try { v.pause(); } catch (e) {} }
    };

    window.__asResume = function () {
        userPaused = false;
        var v = document.querySelector("video");
        if (ctx && ctx.state === "suspended") { try { ctx.resume(); } catch (e) {} }
        if (v) { try { v.play(); } catch (e) {} }
    };

    // Layar mati / aplikasi di latar: halaman tidak boleh merasa "tersembunyi",
    // kalau tidak YouTube bisa menjeda videonya sendiri.
    try {
        Object.defineProperty(document, "hidden", { configurable: true, get: function () { return false; } });
        Object.defineProperty(document, "visibilityState", { configurable: true, get: function () { return "visible"; } });
        document.addEventListener("visibilitychange", function (e) { e.stopImmediatePropagation(); }, true);
    } catch (e) {}
})();
