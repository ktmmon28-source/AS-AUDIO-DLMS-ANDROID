class P extends AudioWorkletProcessor {
    constructor() {
        super();
        this.n = 0;
        this.l = new Float32Array(2048);
        this.r = new Float32Array(2048);
    }
    process(inputs) {
        var a = inputs[0];
        if (!a || !a[0]) return true;
        var L = a[0], R = a[1] || a[0];
        for (var k = 0; k < L.length; k++) {
            this.l[this.n] = L[k];
            this.r[this.n] = R[k];
            this.n++;
            if (this.n === 2048) {
                this.port.postMessage({ l: this.l, r: this.r }, [this.l.buffer, this.r.buffer]);
                this.l = new Float32Array(2048);
                this.r = new Float32Array(2048);
                this.n = 0;
            }
        }
        return true;
    }
}
registerProcessor('as-tap', P);
