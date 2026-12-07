export interface AudioApp {
  pid: number;
  exe: string;
  exePath: string;
  identityKey: string;
  name: string;
  endpoint: string;
  endpointId: string;
  active: boolean;
  muted: boolean;
  streamCount: number;
}

export interface AudioEndpoint {
  id: string;
  name: string;
  channels: number;
  sampleRate: number;
  isDefault: boolean;
  isVirtual: boolean;
  busClipped?: boolean;
  anySolo?: boolean;
}

export type SourceKind = 'app' | 'capture' | 'system';
export type InputChannelMode = 'stereo' | 'mono_l' | 'mono_r';

export type RouteState =
  | 'idle'
  | 'running'
  | 'no_signal'
  | 'muted'
  | 'solo_suppressed'
  | 'waiting_output'
  | 'waiting_app'
  | 'channel_unavailable'
  | 'retrying'
  | 'error';

export interface RouteItem {
  id: string;
  sourceKind: SourceKind;
  sourcePid: number;
  sourceExe: string;
  sourceIdentityKey: string;
  sourceName: string;
  sourceEndpointId: string;
  destEndpointId: string;
  destName: string;
  gainDb: number;
  muted: boolean;
  solo: boolean;
  swapLR: boolean;
  mono: boolean;
  enabled: boolean;
  srcChL: number;
  srcChR: number;
  inputMode: InputChannelMode;
  destChL: number;
  destChR: number;
  autoMutedForSafety: boolean;
  feedbackBlocked?: boolean;
  state: RouteState;
  sourceState: RouteState;
  destState: RouteState;
  reason: string;
  sampleRate: number;
  bufferFrames: number;
  measuredFillFrames: number;
  latencyMs: number;
  underruns: number;
  overruns: number;
  hardResets: number;
  discontinuities: number;
  driftPpm: number;
  clipped: boolean;
  doubleMonitoring: boolean;
  originalActive: boolean;
  originalMuted: boolean;
  originalEndpointId: string;
  originalEndpointName: string;
}

export interface SnapshotSlot {
  slot: number;
  name: string;
  populated: boolean;
  routeCount: number;
}

export interface EngineState {
  revision: number;
  panicMute: boolean;
  restoreOnLaunch: boolean;
  canUndo: boolean;
  undoLabel: string;
  activeSceneSlot: number;
  sceneModified: boolean;
  mmcssActive: boolean;
  globalHotkeyActive?: boolean;
  engineSampleRate: number;
  saveError: string;
  apps: AudioApp[];
  inputs: AudioEndpoint[];
  outputs: AudioEndpoint[];
  routes: RouteItem[];
  snapshots: SnapshotSlot[];
}

export interface RouteMeterReading {
  ts: number;
  inL: number;
  inR: number;
  inRmsL: number;
  inRmsR: number;
  outL: number;
  outR: number;
  rmsL: number;
  rmsR: number;
  clipped: boolean;
}

export interface DestMeterReading {
  ts: number;
  peakL: number;
  peakR: number;
  rmsL: number;
  rmsR: number;
  clipped: boolean;
}

export interface MeterFrame {
  ts?: number;
  routes: Record<string, [number, number, number, number, number, number, boolean, number?, number?]>;
  dests: Record<string, [number, number, number?, number?, boolean?]>;
  apps: Record<string, number>;
}
