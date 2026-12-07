import type { DestMeterReading, EngineState, MeterFrame, RouteMeterReading } from './types';

declare global {
  interface Window {
    webkit?: { messageHandlers?: { patchRibbon?: { postMessage(message: unknown): void } } };
    patchRibbonReceive?: (message: unknown) => void;
    chrome?: {
      webview?: {
        postMessage(message: unknown): void;
        addEventListener(type: 'message', listener: (ev: { data: unknown }) => void): void;
        removeEventListener(type: 'message', listener: (ev: { data: unknown }) => void): void;
      };
    };
  }
}

type StateListener = (state: EngineState) => void;
type IconListener = () => void;
type MeterPainter = (now: number, dt: number) => void;

class NativeBridge {
  private stateListeners = new Set<StateListener>();
  private iconListeners = new Set<IconListener>();
  private meterPainters = new Set<MeterPainter>();
  private routeMeters = new Map<string, RouteMeterReading>();
  private destMeters = new Map<string, DestMeterReading>();
  private appPeaks = new Map<number, number>();
  private iconMap = new Map<string, string>();
  private connected = false;
  private latestState: EngineState | null = null;
  private rafId = 0;
  private lastRafTs = 0;

  constructor() {
    // Prevent accidental Explorer file-drop from navigating away from the WebView
    window.addEventListener('dragover', (e) => {
      if (!e.dataTransfer?.types.includes('application/x-patchribbon-source')) {
        e.preventDefault();
      }
    });
    window.addEventListener('drop', (e) => {
      if (!e.dataTransfer?.types.includes('application/x-patchribbon-source')) {
        e.preventDefault();
      }
    });

    const wv = window.chrome?.webview;
    if (wv || this.isMac()) {
      this.connected = true;
      const receive = (message: unknown) => {
        let msg: unknown;
        try {
          msg = typeof message === 'string' ? JSON.parse(message) : message;
        } catch {
          return;
        }
        if (!msg || typeof msg !== 'object') return;
        const payload = msg as { type?: string; data?: unknown };
        if (payload.type === 'state' && payload.data) {
          this.latestState = payload.data as EngineState;
          this.stateListeners.forEach((fn) => fn(this.latestState!));
        } else if (payload.type === 'meters' && payload.data) {
          this.ingestMeters(payload.data as MeterFrame);
        } else if (payload.type === 'icons' && payload.data) {
          const map = payload.data as Record<string, string>;
          let changed = false;
          for (const [k, v] of Object.entries(map)) {
            if (v && this.iconMap.get(k) !== v) {
              this.iconMap.set(k, v);
              changed = true;
            }
          }
          if (changed) this.iconListeners.forEach((fn) => fn());
        }
      };
      if (wv) {
        wv.addEventListener('message', (event) => receive(event.data));
      } else {
        window.patchRibbonReceive = receive;
      }
      this.send('ready', {});
    }
  }

  isMac(): boolean {
    return Boolean(window.webkit?.messageHandlers?.patchRibbon);
  }

  isNative(): boolean {
    return this.connected;
  }

  private ensureRafRunning() {
    if (this.rafId || this.meterPainters.size === 0) return;
    this.lastRafTs = performance.now();
    const tick = (now: number) => {
      if (this.meterPainters.size === 0) {
        this.rafId = 0;
        return;
      }
      const dt = Math.min(0.1, Math.max(0.001, (now - this.lastRafTs) / 1000));
      this.lastRafTs = now;
      if (!document.hidden) {
        this.meterPainters.forEach((fn) => fn(now, dt));
      }
      this.rafId = requestAnimationFrame(tick);
    };
    this.rafId = requestAnimationFrame(tick);
  }

  registerMeterPainter(fn: MeterPainter): () => void {
    this.meterPainters.add(fn);
    this.ensureRafRunning();
    return () => {
      this.meterPainters.delete(fn);
    };
  }

  private ingestMeters(frame: MeterFrame) {
    const ts = frame.ts ?? performance.now();
    if (frame.routes) {
      for (const [id, arr] of Object.entries(frame.routes)) {
        this.routeMeters.set(id, {
          ts,
          inL: arr[0] ?? 0,
          inR: arr[1] ?? 0,
          outL: arr[2] ?? 0,
          outR: arr[3] ?? 0,
          rmsL: arr[4] ?? 0,
          rmsR: arr[5] ?? 0,
          clipped: Boolean(arr[6]),
          inRmsL: arr[7] ?? arr[0] ?? 0,
          inRmsR: arr[8] ?? arr[1] ?? 0,
        });
      }
    }
    if (frame.dests) {
      for (const [id, arr] of Object.entries(frame.dests)) {
        this.destMeters.set(id, {
          ts,
          peakL: arr[0] ?? 0,
          peakR: arr[1] ?? 0,
          rmsL: arr[2] ?? arr[0] ?? 0,
          rmsR: arr[3] ?? arr[1] ?? 0,
          clipped: Boolean(arr[4]),
        });
      }
    }
    if (frame.apps) {
      for (const [pid, peak] of Object.entries(frame.apps)) {
        this.appPeaks.set(Number(pid), peak ?? 0);
      }
    }
  }

  getRouteMeter(id: string): RouteMeterReading {
    return (
      this.routeMeters.get(id) ?? {
        ts: 0,
        inL: 0,
        inR: 0,
        inRmsL: 0,
        inRmsR: 0,
        outL: 0,
        outR: 0,
        rmsL: 0,
        rmsR: 0,
        clipped: false,
      }
    );
  }

  getDestMeter(id: string): DestMeterReading {
    return (
      this.destMeters.get(id) ?? {
        ts: 0,
        peakL: 0,
        peakR: 0,
        rmsL: 0,
        rmsR: 0,
        clipped: false,
      }
    );
  }

  getAppPeak(pid: number): number {
    return this.appPeaks.get(pid) ?? 0;
  }

  getIcon(exePath: string): string {
    return exePath ? this.iconMap.get(exePath) ?? '' : '';
  }

  subscribeState(fn: StateListener): () => void {
    this.stateListeners.add(fn);
    if (this.latestState) fn(this.latestState);
    return () => {
      this.stateListeners.delete(fn);
    };
  }

  subscribeIcons(fn: IconListener): () => void {
    this.iconListeners.add(fn);
    return () => {
      this.iconListeners.delete(fn);
    };
  }

  send(cmd: string, payload: Record<string, unknown> = {}) {
    const wv = window.chrome?.webview;
    if (wv) {
      wv.postMessage(JSON.stringify({ cmd, ...payload }));
    } else {
      window.webkit?.messageHandlers?.patchRibbon?.postMessage({ cmd, ...payload });
    }
  }

  addRoute(params: {
    sourceKind: 'app' | 'capture' | 'system';
    sourcePid?: number;
    sourceExe?: string;
    sourceIdentityKey?: string;
    sourceName?: string;
    sourceEndpointId?: string;
    destEndpointId: string;
    destName?: string;
    srcChL?: number;
    srcChR?: number;
    inputMode?: 'stereo' | 'mono_l' | 'mono_r';
    destChL?: number;
    destChR?: number;
  }) {
    this.send('addRoute', params as Record<string, unknown>);
  }

  removeRoute(id: string) {
    this.send('removeRoute', { id });
  }

  updateRoute(id: string, patch: Record<string, unknown>) {
    this.send('updateRoute', { id, patch });
  }

  clearAllRoutes() {
    this.send('clearAllRoutes');
  }

  undo() {
    this.send('undo');
  }

  setPanicMute(muted: boolean) {
    this.send('setPanicMute', { muted });
  }

  clearClips() {
    this.send('clearClips');
  }

  setRestoreOnLaunch(enabled: boolean) {
    this.send('setRestoreOnLaunch', { enabled });
  }

  unmuteAppInWindows(routeId: string) {
    this.send('unmuteAppInWindows', { routeId });
  }

  openAppVolumeSettings() {
    this.send('openAppVolumeSettings');
  }

  saveSnapshot(slot: number, name: string) {
    this.send('saveSnapshot', { slot, name });
  }

  recallSnapshot(slot: number) {
    this.send('recallSnapshot', { slot });
  }

  clearSnapshot(slot: number) {
    this.send('clearSnapshot', { slot });
  }

  quitApp() {
    this.send('quitApp');
  }
}

export const bridge = new NativeBridge();
