import type { EngineState, MeterFrame, RouteMeterReading } from './types';

declare global {
  interface Window {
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

class NativeBridge {
  private stateListeners = new Set<StateListener>();
  private routeMeters = new Map<string, RouteMeterReading>();
  private destMeters = new Map<string, [number, number]>();
  private appPeaks = new Map<number, number>();
  private connected = false;
  private latestState: EngineState | null = null;

  constructor() {
    const wv = window.chrome?.webview;
    if (wv) {
      this.connected = true;
      wv.addEventListener('message', (event) => {
        const msg = typeof event.data === 'string' ? JSON.parse(event.data) : event.data;
        if (!msg || typeof msg !== 'object') return;
        const payload = msg as { type?: string; data?: unknown };
        if (payload.type === 'state' && payload.data) {
          this.latestState = payload.data as EngineState;
          this.stateListeners.forEach((fn) => fn(this.latestState!));
        } else if (payload.type === 'meters' && payload.data) {
          this.ingestMeters(payload.data as MeterFrame);
        }
      });
      this.send('ready', {});
    }
  }

  isNative(): boolean {
    return this.connected;
  }

  private ingestMeters(frame: MeterFrame) {
    if (frame.routes) {
      for (const [id, arr] of Object.entries(frame.routes)) {
        this.routeMeters.set(id, {
          inL: arr[0] ?? 0,
          inR: arr[1] ?? 0,
          outL: arr[2] ?? 0,
          outR: arr[3] ?? 0,
          rmsL: arr[4] ?? 0,
          rmsR: arr[5] ?? 0,
          clipped: Boolean(arr[6]),
        });
      }
    }
    if (frame.dests) {
      for (const [id, arr] of Object.entries(frame.dests)) {
        this.destMeters.set(id, [arr[0] ?? 0, arr[1] ?? 0]);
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
        inL: 0,
        inR: 0,
        outL: 0,
        outR: 0,
        rmsL: 0,
        rmsR: 0,
        clipped: false,
      }
    );
  }

  getDestMeter(id: string): [number, number] {
    return this.destMeters.get(id) ?? [0, 0];
  }

  getAppPeak(pid: number): number {
    return this.appPeaks.get(pid) ?? 0;
  }

  subscribeState(fn: StateListener): () => void {
    this.stateListeners.add(fn);
    if (this.latestState) fn(this.latestState);
    return () => {
      this.stateListeners.delete(fn);
    };
  }

  send(cmd: string, payload: Record<string, unknown> = {}) {
    const wv = window.chrome?.webview;
    if (wv) {
      wv.postMessage(JSON.stringify({ cmd, ...payload }));
    }
  }

  addRoute(params: {
    sourceKind: 'app' | 'capture';
    sourcePid?: number;
    sourceExe?: string;
    sourceName?: string;
    sourceEndpointId?: string;
    destEndpointId: string;
    destName?: string;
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

  setPanicMute(muted: boolean) {
    this.send('setPanicMute', { muted });
  }

  clearClips() {
    this.send('clearClips');
  }

  setOriginalAppMute(routeId: string, mute: boolean) {
    this.send('setOriginalAppMute', { routeId, mute });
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
}

export const bridge = new NativeBridge();
