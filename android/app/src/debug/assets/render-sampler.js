window.ellenRenderSampler = {
  result: null,
  start(warmupMs, sampleMs) {
    this.result = null;
    const canvas = document.querySelector('canvas');
    const intervals = [];
    const cpuTimes = [];
    let startedAt;
    let firstFrame;
    let previousFrame;

    const percentile = (sorted, fraction) => sorted[Math.ceil(sorted.length * fraction) - 1];
    const timeStats = (values) => {
      const sorted = [...values].sort((a, b) => a - b);
      return { p50: percentile(sorted, 0.5), p95: percentile(sorted, 0.95), max: sorted.at(-1) };
    };

    window.ellenPet.setFrameObserver((timestamp, cpuMs) => {
      startedAt ??= timestamp;
      if (timestamp - startedAt < warmupMs) return;
      firstFrame ??= timestamp;
      if (previousFrame !== undefined) intervals.push(timestamp - previousFrame);
      previousFrame = timestamp;
      cpuTimes.push(cpuMs);
      const duration = timestamp - firstFrame;
      if (duration < sampleMs) return;
      this.result = {
        width_px: canvas.width,
        height_px: canvas.height,
        duration_ms: duration,
        frames: cpuTimes.length,
        fps: intervals.length * 1000 / duration,
        interval_ms: timeStats(intervals),
        cpu_frame_ms: timeStats(cpuTimes),
        intervals_over_50ms: intervals.filter((interval) => interval > 50).length,
      };
      window.ellenPet.setFrameObserver(null);
    });
    return true;
  },
};
