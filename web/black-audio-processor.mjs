class BlackAudioProcessor extends AudioWorkletProcessor {
  constructor() {
    super();
    this.initialized = false;
    this.header = null;
    this.samples = null;
    this.capacity = 0;
    this.port.onmessage = (event) => {
      if (event.data?.type === 'reset') {
        this.initialized = false;
        this.header = null;
        this.samples = null;
        this.capacity = 0;
        return;
      }
      if (event.data?.type === 'init') {
        const { buffer, offset } = event.data;
        this.header = new Int32Array(buffer, offset, 4);
        this.capacity = this.header[2];
        this.samples = new Float32Array(buffer, offset + 16, this.capacity * 2);
        this.initialized = true;
      }
    };
  }

  process(inputs, outputs) {
    const output = outputs[0];
    if (!this.initialized || !output) return true;
    // Heartbeat: tells the mixer a listener is draining the ring (never 0 once running).
    Atomics.store(this.header, 3, (Atomics.load(this.header, 3) % 1000000000) + 1);

    const outL = output[0];
    const outR = output[1];
    const quantum = outL.length; // 128 samples

    const writePos = Atomics.load(this.header, 0);
    let readPos = Atomics.load(this.header, 1);
    const capacity = this.capacity;

    const available = (writePos - readPos + capacity) % capacity;

    if (available < quantum) {
      outL.fill(0);
      if (outR) outR.fill(0);
      return true;
    }

    // Runs every 2.7 ms on the audio thread: wrap the index instead of a modulo per sample.
    const samples = this.samples;
    let idx = readPos;
    for (let i = 0; i < quantum; i++) {
      outL[i] = samples[idx * 2];
      if (outR) outR[i] = samples[idx * 2 + 1];
      if (++idx === capacity) idx = 0;
    }

    readPos = idx;
    Atomics.store(this.header, 1, readPos);

    return true;
  }
}

registerProcessor('black-audio-processor', BlackAudioProcessor);
