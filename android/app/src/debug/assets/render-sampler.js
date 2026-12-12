window.ellenRenderSampler = {
  result: null,
  start(warmupMs, sampleMs) {
    this.result = null;
    const canvas = document.querySelector('canvas');
    // Returns the renderer's existing WebGL 2 context.
    const gl = canvas.getContext('webgl2');
    const timer = gl?.getExtension('EXT_disjoint_timer_query_webgl2') ?? null;
    const intervals = [];
    const cpuTimes = [];
    const gpuTimes = [];
    const pendingQueries = [];
    let activeQuery = null;
    let disjointFrames = 0;
    let startedAt;
    let firstFrame;
    let previousFrame;
    let finished = false;

    const percentile = (sorted, fraction) => sorted[Math.ceil(sorted.length * fraction) - 1];
    const timeStats = (values) => {
      const sorted = [...values].sort((a, b) => a - b);
      return { p50: percentile(sorted, 0.5), p95: percentile(sorted, 0.95), max: sorted.at(-1) };
    };
    const collectQueries = () => {
      while (pendingQueries.length) {
        const query = pendingQueries[0];
        if (!gl.getQueryParameter(query, gl.QUERY_RESULT_AVAILABLE)) break;
        pendingQueries.shift();
        if (gl.getParameter(timer.GPU_DISJOINT_EXT)) disjointFrames++;
        else gpuTimes.push(gl.getQueryParameter(query, gl.QUERY_RESULT) / 1e6);
        gl.deleteQuery(query);
      }
    };
    const beforeRender = timer ? () => {
      if (finished || startedAt === undefined || previousFrame === undefined) return;
      activeQuery = gl.createQuery();
      gl.beginQuery(timer.TIME_ELAPSED_EXT, activeQuery);
    } : null;
    const finish = (duration) => {
      finished = true;
      this.result = {
        width_px: canvas.width,
        height_px: canvas.height,
        duration_ms: duration,
        frames: cpuTimes.length,
        fps: intervals.length * 1000 / duration,
        interval_ms: timeStats(intervals),
        cpu_frame_ms: timeStats(cpuTimes),
        intervals_over_50ms: intervals.filter((interval) => interval > 50).length,
        gpu_timer: timer ? 'EXT_disjoint_timer_query_webgl2' : null,
        gpu_frame_ms: gpuTimes.length ? timeStats(gpuTimes) : null,
        gpu_frames: gpuTimes.length,
        gpu_disjoint_frames: disjointFrames,
      };
      for (const query of pendingQueries) gl.deleteQuery(query);
      window.ellenPet.setFrameObserver(null);
    };

    window.ellenPet.setFrameObserver((timestamp, cpuMs) => {
      if (activeQuery) {
        gl.endQuery(timer.TIME_ELAPSED_EXT);
        pendingQueries.push(activeQuery);
        activeQuery = null;
      }
      if (timer) collectQueries();
      startedAt ??= timestamp;
      if (timestamp - startedAt < warmupMs) return;
      firstFrame ??= timestamp;
      if (previousFrame !== undefined) intervals.push(timestamp - previousFrame);
      previousFrame = timestamp;
      cpuTimes.push(cpuMs);
      const duration = timestamp - firstFrame;
      if (duration >= sampleMs) finish(duration);
    }, beforeRender);
    return true;
  },
};
