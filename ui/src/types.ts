export interface AudioApp {
  pid: number;
  exe: string;
  name: string;
  endpoint: string;
  endpointId: string;
  active: boolean;
  muted: boolean;
  volume: number;
  peak: number;
  icon: string;
}

export interface AudioEndpoint {
  id: string;
  name: string;
  channels: number;
  sampleRate: number;
  isDefault: boolean;
}

export type RouteState =
  | 'idle'
  | 'running'
  | 'muted'
  | 'waiting_output'
  | 'waiting_app'
  | 'error';

export interface RouteItem {
  id: string;
  sourceKind: 'app' | 'capture';
  sourcePid: number;
  sourceExe: string;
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
  destChL: number;
  destChR: number;
  state: RouteState;
  reason: string;
  sampleRate: number;
  bufferFrames: number;
  latencyMs: number;
  underruns: number;
  overruns: number;
  discontinuities: number;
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
  panicMute: boolean;
  anySolo: boolean;
  engineSampleRate: number;
  apps: AudioApp[];
  inputs: AudioEndpoint[];
  outputs: AudioEndpoint[];
  routes: RouteItem[];
  snapshots: SnapshotSlot[];
}

export interface RouteMeterReading {
  inL: number;
  inR: number;
  outL: number;
  outR: number;
  rmsL: number;
  rmsR: number;
  clipped: boolean;
}

export interface MeterFrame {
  routes: Record<string, [number, number, number, number, number, number, boolean]>;
  dests: Record<string, [number, number]>;
  apps: Record<string, number>;
}
