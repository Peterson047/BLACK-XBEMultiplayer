// Multiplayer match music: streamed DavidKBD OGG tracks/loops on demand + short synthesized cues.
// Campaign solo and co-op keep the original game soundtrack untouched.
export function musicCue(previous, next) {
  if (!previous || !next.connected || !previous.connected || !next.matchId) return null;
  const same = previous.matchId === next.matchId && previous.epoch === next.epoch;
  if (next.matchPhase === 1 && (previous.matchPhase === 0 || !same)) return 'start';
  if (!same || previous.matchPhase !== 2 || next.matchPhase !== 3 || next.matchEnd === 3) return null;
  if (!next.winner) return 'draw';
  const team = next.players?.find(p => p.id === next.playerId)?.team;
  if (!next.teamBased || team === undefined) return null;
  return next.winner === team + 1 ? 'victory' : 'defeat';
}

export function desiredMusicChannel(status, {enabled = true, combatMusic = true} = {}) {
  if (!enabled || !status?.connected) return 'none';
  if (status.matchPhase === 2) return combatMusic ? 'combat' : 'none';
  if (status.matchPhase === 0 || status.matchPhase === 3) return 'loop';
  return 'none';
}

export function pickNextTrackIndex(count, currentIndex = -1, random = Math.random) {
  if (!count || count <= 0) return -1;
  if (count === 1) return 0;
  let next = Math.floor(random() * count);
  if (next === currentIndex) next = (next + 1) % count;
  return next;
}

const THEMES = {
  start: [[0, 146.83, .16], [.23, 146.83, .16], [.46, 220, .32]],
  victory: [[0, 196, .22], [.25, 246.94, .22], [.5, 293.66, .22], [.75, 392, .65]],
  defeat: [[0, 196, .3], [.35, 174.61, .3], [.7, 146.83, .65]],
  draw: [[0, 174.61, .25], [.35, 196, .25], [.7, 174.61, .45]],
};

export function attachMatchMusic({
  volumeInput,
  enabledInput,
  combatInput,
  soundsInput,
  nextButton,
  onChange,
  storage,
  manifestUrl = './assets/audio/music/index.json',
  fetchImpl = globalThis.fetch,
  createAudio = () => (typeof Audio !== 'undefined' ? new Audio() : null),
} = {}) {
  if (!storage) {
    try { storage = globalThis.localStorage; } catch {}
  }

  let context = null;
  let gain = null;
  let trackGain = null;
  let audioEl = null;
  let audioSource = null;
  let nodes = [];
  let last = null;

  let volume = 0.25;
  let enabled = true;
  let combatMusic = true;
  let soundsEnabled = true;

  let manifest = null;
  let manifestLoading = false;
  let manifestFailed = false;
  let activeChannel = 'none';
  let currentTrackIndex = -1;
  let currentLoopIndex = -1;

  try {
    const saved = JSON.parse(storage?.getItem('black-music') || 'null');
    if (saved) {
      if (Number.isFinite(Number(saved.volume))) {
        volume = Math.max(0, Math.min(1, Number(saved.volume)));
      }
      enabled = saved.enabled !== false;
      combatMusic = saved.combatMusic !== false;
      soundsEnabled = saved.soundsEnabled !== false;
    }
  } catch {}

  const syncDom = () => {
    if (volumeInput) volumeInput.value = String(Math.round(volume * 100));
    if (enabledInput) enabledInput.checked = enabled;
    if (combatInput) combatInput.checked = combatMusic;
    if (soundsInput) soundsInput.checked = soundsEnabled;
    if (nextButton) nextButton.disabled = !enabled;
  };
  syncDom();

  const getSettings = () => ({enabled, volume, combatMusic, soundsEnabled});

  const save = () => {
    try { storage?.setItem('black-music', JSON.stringify(getSettings())); } catch {}
  };

  const notifyChange = () => {
    save();
    onChange?.(getSettings());
  };

  const stopCues = () => {
    for (const node of nodes) {
      try { node.stop(); } catch {}
    }
    nodes = [];
  };

  const stopStream = () => {
    activeChannel = 'none';
    if (audioEl) {
      try { audioEl.pause(); } catch {}
    }
  };

  const stop = () => {
    stopCues();
    stopStream();
  };

  const updateMasterGain = (speechActive = false) => {
    const target = enabled ? volume * (speechActive ? 0.18 : 1) : 0;
    if (gain && context) {
      gain.gain.setTargetAtTime(target, context.currentTime, 0.04);
    } else if (audioEl && !audioSource) {
      audioEl.volume = target;
    }
  };

  const ensureAudioElement = () => {
    if (audioEl) return audioEl;
    const el = createAudio();
    if (!el) return null;
    el.crossOrigin = 'anonymous';
    el.preload = 'auto';
    el.addEventListener?.('ended', () => {
      if (activeChannel === 'combat' && enabled && volume > 0) {
        startChannel('combat', true);
      }
    });
    el.addEventListener?.('error', () => {
      activeChannel = 'none';
    });
    audioEl = el;
    if (context && gain && typeof context.createMediaElementSource === 'function') {
      try {
        audioSource = context.createMediaElementSource(audioEl);
        trackGain = context.createGain();
        trackGain.gain.value = 0.85;
        audioSource.connect(trackGain);
        trackGain.connect(gain);
      } catch {
        audioSource = null;
        trackGain = null;
      }
    }
    return audioEl;
  };

  const loadManifest = async () => {
    if (manifest || manifestLoading || manifestFailed || typeof fetchImpl !== 'function') return;
    manifestLoading = true;
    try {
      const response = await fetchImpl(manifestUrl);
      if (!response?.ok) {
        manifestFailed = true;
        return;
      }
      const data = await response.json();
      const tracks = Array.isArray(data?.tracks) ? data.tracks.filter(item => item?.file) : [];
      const loops = Array.isArray(data?.loops) ? data.loops.filter(item => item?.file) : [];
      if (!tracks.length && !loops.length) {
        manifestFailed = true;
        return;
      }
      manifest = {tracks, loops};
      if (last) syncStream(last);
    } catch {
      manifestFailed = true;
    } finally {
      manifestLoading = false;
    }
  };

  const baseDir = () => {
    const slash = manifestUrl.lastIndexOf('/');
    return slash >= 0 ? manifestUrl.slice(0, slash + 1) : './';
  };

  const startChannel = (channel, advance = false) => {
    if (!manifest || !enabled || volume <= 0) return;
    if (context && context.state !== 'running') return;
    const list = channel === 'combat'
      ? (manifest.tracks.length ? manifest.tracks : manifest.loops)
      : (manifest.loops.length ? manifest.loops : manifest.tracks);
    if (!list.length) return;
    const el = ensureAudioElement();
    if (!el) return;

    let idx;
    if (channel === 'combat') {
      if (advance || currentTrackIndex < 0 || currentTrackIndex >= list.length) {
        currentTrackIndex = pickNextTrackIndex(list.length, currentTrackIndex);
      }
      idx = currentTrackIndex;
    } else {
      if (advance || currentLoopIndex < 0 || currentLoopIndex >= list.length) {
        currentLoopIndex = pickNextTrackIndex(list.length, currentLoopIndex);
      }
      idx = currentLoopIndex;
    }

    const entry = list[idx];
    const url = baseDir() + encodeURIComponent(entry.file);
    activeChannel = channel;
    el.loop = channel === 'loop';
    if (trackGain && context) {
      trackGain.gain.setTargetAtTime(channel === 'combat' ? 0.85 : 0.62, context.currentTime, 0.08);
    }
    if (!audioSource) {
      el.volume = volume * (last?.speechActive ? 0.18 : 1);
    }
    if (el.src !== url || advance || el.paused) {
      if (el.src !== url || advance) el.src = url;
      try {
        const promise = el.play?.();
        if (promise && typeof promise.catch === 'function') promise.catch(() => {});
      } catch {}
    }
  };

  const syncStream = (status) => {
    const wanted = desiredMusicChannel(status, {enabled, combatMusic});
    if (wanted === 'none' || volume <= 0) {
      stopStream();
      return;
    }
    if (!manifest) {
      void loadManifest();
      return;
    }
    if (activeChannel !== wanted || (audioEl && audioEl.paused)) {
      startChannel(wanted, activeChannel !== wanted);
    }
  };

  volumeInput?.addEventListener('input', () => {
    volume = Math.max(0, Math.min(1, Number(volumeInput.value) / 100));
    notifyChange();
    updateMasterGain(!!last?.speechActive);
    if (volume <= 0) stopStream();
    else if (last) syncStream(last);
  });

  enabledInput?.addEventListener('change', () => {
    enabled = enabledInput.checked;
    syncDom();
    notifyChange();
    updateMasterGain(!!last?.speechActive);
    if (!enabled) stop();
    else if (last) syncStream(last);
  });

  combatInput?.addEventListener('change', () => {
    combatMusic = combatInput.checked;
    notifyChange();
    if (last) syncStream(last);
  });

  soundsInput?.addEventListener('change', () => {
    soundsEnabled = soundsInput.checked;
    notifyChange();
  });

  nextButton?.addEventListener('click', () => {
    nextTrack();
  });

  const nextTrack = () => {
    if (!enabled || volume <= 0) return;
    if (!manifest) {
      void loadManifest();
      return;
    }
    const target = activeChannel !== 'none'
      ? activeChannel
      : desiredMusicChannel(last, {enabled, combatMusic});
    if (target === 'none') return;
    startChannel(target, true);
  };

  const applySettings = (next = {}) => {
    if (typeof next.enabled === 'boolean') enabled = next.enabled;
    if (Number.isFinite(Number(next.volume))) volume = Math.max(0, Math.min(1, Number(next.volume)));
    if (typeof next.combatMusic === 'boolean') combatMusic = next.combatMusic;
    if (typeof next.soundsEnabled === 'boolean') soundsEnabled = next.soundsEnabled;
    syncDom();
    save();
    updateMasterGain(!!last?.speechActive);
    if (!enabled || volume <= 0) stop();
    else if (last) syncStream(last);
  };

  return {
    context(value) {
      if (context !== value) {
        stop();
        if (audioSource) {
          try { audioSource.disconnect(); } catch {}
          audioSource = null;
        }
        if (trackGain) {
          try { trackGain.disconnect(); } catch {}
          trackGain = null;
        }
        audioEl = null;
        context = value;
        gain = context.createGain();
        gain.gain.value = enabled ? volume : 0;
        gain.connect(context.destination);
      }
    },
    stop,
    reset() {
      stop();
      last = null;
    },
    resume() {
      if (last && enabled && volume > 0) syncStream(last);
    },
    nextTrack,
    getSettings,
    applySettings,
    update(status) {
      const cue = musicCue(last, status);
      if (!status.connected || status.matchPhase === 2 || (last && (last.epoch !== status.epoch || last.matchId !== status.matchId))) {
        stopCues();
      }
      if (!status.connected) {
        stopStream();
      }
      last = status;
      updateMasterGain(!!status.speechActive);
      syncStream(status);

      // Never retain a cue waiting for browser audio activation.
      if (!cue || !enabled || !volume || context?.state !== 'running') return;
      stopCues();
      const limit = cue === 'start' ? Math.min(1.2, (status.remainingMs || 0) / 1000) : 2;
      for (const [offset, hz, duration] of THEMES[cue]) {
        if (offset >= limit) continue;
        const at = context.currentTime + offset;
        const end = at + Math.min(duration, limit - offset);
        const osc = context.createOscillator();
        const env = context.createGain();
        osc.type = 'triangle';
        osc.frequency.value = hz;
        env.gain.setValueAtTime(0, at);
        env.gain.linearRampToValueAtTime(0.12, at + 0.015);
        env.gain.setValueAtTime(0.09, at + (end - at) * 0.6);
        env.gain.exponentialRampToValueAtTime(0.0001, end);
        osc.connect(env);
        env.connect(gain);
        osc.start(at);
        osc.stop(end + 0.02);
        osc.onended = () => env.disconnect();
        nodes.push(osc);
      }
    },
  };
}
