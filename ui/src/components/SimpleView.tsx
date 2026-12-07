import { useEffect, useMemo, useRef, useState } from 'react';
import {
  AlertTriangle,
  AppWindow,
  ArrowLeftRight,
  ArrowRight,
  ExternalLink,
  Globe,
  Mic,
  Pause,
  Play,
  Plus,
  ShieldCheck,
  Trash2,
  Volume2,
  VolumeX,
} from 'lucide-react';
import { bridge } from '../bridge';
import { inputPairs, macDestination } from '../macRouting';
import type { AudioApp, AudioEndpoint, InputChannelMode, RouteItem } from '../types';
import { VfdMeter } from './VfdMeter';
import recipeSpotUrl from '../assets/patch-ribbon-recipe-spot.svg';

interface SimpleViewProps {
  apps: AudioApp[];
  inputs: AudioEndpoint[];
  outputs: AudioEndpoint[];
  routes: RouteItem[];
  selectedRouteId: string | null;
  lastDestId: string;
  onSelectDest: (id: string) => void;
  onSelectRoute: (id: string) => void;
  onTriggerUndoToast: (msg: string) => void;
}

// Logarithmic audio taper: 0 dB sits at 75% of slider travel (-60..0 -> 0..0.75, 0..+12 -> 0.75..1.0)
function dbToSlider(db: number): number {
  const c = Math.max(-60, Math.min(12, db));
  if (c <= 0) {
    const norm = (c + 60) / 60; // 0..1
    return Math.pow(norm, 1.55) * 75;
  }
  return 75 + (c / 12) * 25;
}

function sliderToDb(pos: number): number {
  const p = Math.max(0, Math.min(100, pos));
  if (p <= 75) {
    const norm = Math.pow(p / 75, 1 / 1.55);
    return Math.round((-60 + norm * 60) * 2) / 2;
  }
  return Math.round(((p - 75) / 25) * 12 * 2) / 2;
}

function AudioFader({
  routeId,
  gainDb,
}: {
  routeId: string;
  gainDb: number;
}) {
  const [dragging, setDragging] = useState(false);
  const [localDb, setLocalDb] = useState(gainDb);
  const pendingSendRef = useRef<number | null>(null);
  const rafRef = useRef(0);

  useEffect(() => {
    if (!dragging) setLocalDb(gainDb);
  }, [gainDb, dragging]);

  useEffect(() => () => cancelAnimationFrame(rafRef.current), []);

  const scheduleSend = (db: number) => {
    pendingSendRef.current = db;
    if (!rafRef.current) {
      rafRef.current = requestAnimationFrame(() => {
        rafRef.current = 0;
        if (pendingSendRef.current !== null) {
          bridge.updateRoute(routeId, { gainDb: pendingSendRef.current });
          pendingSendRef.current = null;
        }
      });
    }
  };

  const shownDb = dragging ? localDb : gainDb;

  return (
    <div className="fader-group">
      <Volume2 size={14} style={{ color: 'var(--text-muted)' }} aria-hidden="true" />
      <input
        type="range"
        className="gain-slider"
        aria-label="Route gain in dB"
        min={0}
        max={100}
        step={0.25}
        value={dbToSlider(shownDb)}
        onClick={(e) => e.stopPropagation()}
        onPointerDown={() => setDragging(true)}
        onPointerUp={() => setDragging(false)}
        onBlur={() => setDragging(false)}
        onDoubleClick={(e) => {
          e.stopPropagation();
          setLocalDb(0);
          bridge.updateRoute(routeId, { gainDb: 0 });
        }}
        onWheel={(e) => {
          e.preventDefault();
          e.stopPropagation();
          const step = e.ctrlKey ? 0.1 : 0.5;
          const next = Math.max(-60, Math.min(12, Math.round((shownDb + (e.deltaY < 0 ? step : -step)) * 10) / 10));
          setLocalDb(next);
          scheduleSend(next);
        }}
        onChange={(e) => {
          const next = sliderToDb(Number(e.target.value));
          setLocalDb(next);
          scheduleSend(next);
        }}
      />
      <button
        className="gain-readout"
        title="Click or double-click fader to reset to 0.0 dB unity (wheel adjusts ±0.5 dB)"
        onClick={(e) => {
          e.stopPropagation();
          setLocalDb(0);
          bridge.updateRoute(routeId, { gainDb: 0 });
        }}
      >
        {shownDb <= -60 ? '−∞ dB' : `${shownDb > 0 ? '+' : ''}${shownDb.toFixed(1)} dB`}
      </button>
    </div>
  );
}

// Living RMS-reactive Aqua Splash Signal Ribbon
function SignalRibbon({ route }: { route: RouteItem }) {
  const lineRef = useRef<HTMLDivElement | null>(null);
  const isLive = route.state === 'running';
  const isMuted = route.state === 'muted' || route.state === 'solo_suppressed';
  const isWarn =
    route.state === 'waiting_app' ||
    route.state === 'waiting_output' ||
    route.state === 'channel_unavailable' ||
    route.state === 'retrying';
  const isErr = route.state === 'error';

  useEffect(() => {
    if (!isLive) {
      if (lineRef.current) lineRef.current.style.opacity = '1';
      return;
    }
    return bridge.registerMeterPainter(() => {
      const m = bridge.getRouteMeter(route.id);
      const energy = Math.min(1, Math.max(m.rmsL, m.rmsR) * 3.5);
      if (lineRef.current) {
        lineRef.current.style.opacity = String(0.42 + energy * 0.58);
      }
    });
  }, [route.id, isLive]);

  const cls = isErr ? 'error' : isWarn ? 'warn' : isMuted ? 'muted' : isLive ? 'live' : '';
  const statusText =
    route.state === 'running'
      ? `${(route.sampleRate / 1000).toFixed(1)}k · ~${route.latencyMs.toFixed(0)}ms`
      : route.state === 'no_signal'
        ? 'LIVE · NO SIGNAL'
        : route.state === 'muted'
          ? route.feedbackBlocked
            ? 'FEEDBACK BLOCKED'
            : route.autoMutedForSafety
            ? 'SAFE MUTED'
            : 'MUTED'
          : route.state === 'solo_suppressed'
            ? 'SOLO DIMMED'
            : route.state === 'waiting_app'
              ? 'WAITING FOR APP'
              : route.state === 'waiting_output'
                ? route.sourceState === 'waiting_output'
                  ? 'INPUT OFFLINE'
                  : 'OUTPUT OFFLINE'
                : route.state === 'channel_unavailable'
                  ? 'CH UNAVAILABLE'
                  : route.state === 'retrying'
                    ? 'RETRYING…'
                    : route.state === 'error'
                      ? 'FAULT'
                      : route.enabled
                        ? 'CONNECTING…'
                        : 'PAUSED';

  return (
    <div className="signal-pipe">
      <div ref={lineRef} className={`pipe-line ${cls}`} />
      <span className={`pipe-status-badge ${cls}`}>{statusText}</span>
    </div>
  );
}

export function SimpleView({
  apps,
  inputs,
  outputs,
  routes,
  selectedRouteId,
  lastDestId,
  onSelectDest,
  onSelectRoute,
  onTriggerUndoToast,
}: SimpleViewProps) {
  const [sourceChoice, setSourceChoice] = useState('');
  const [dragDepth, setDragDepth] = useState(0);
  const [, setIconTick] = useState(0);

  useEffect(() => bridge.subscribeIcons(() => setIconTick((t) => t + 1)), []);

  // Auto-prune stale source selection and default to loudest/first playing app
  useEffect(() => {
    const valid =
      sourceChoice === 'sys:all' ||
      (sourceChoice.startsWith('app:') && apps.some((a) => `app:${a.pid}` === sourceChoice)) ||
      (sourceChoice.startsWith('cap:') && inputs.some((i) => `cap:${i.id}` === sourceChoice));
    if (!valid) {
      const playing = apps.find((a) => a.active);
      setSourceChoice(playing ? `app:${playing.pid}` : '');
    }
  }, [apps, inputs, sourceChoice]);

  const selectedAppForPicker = sourceChoice.startsWith('app:')
    ? apps.find((a) => `app:${a.pid}` === sourceChoice)
    : undefined;
  const effectiveDest = useMemo(() => {
    if (bridge.isMac()) {
      return macDestination(outputs, lastDestId, selectedAppForPicker?.endpointId)?.id ?? '';
    }
    if (lastDestId && outputs.some((o) => o.id === lastDestId)) return lastDestId;
    return outputs.find((o) => o.isDefault)?.id ?? outputs[0]?.id ?? '';
  }, [lastDestId, outputs, selectedAppForPicker?.endpointId]);
  const missingDest = bridge.isMac() && !!lastDestId && !effectiveDest;

  const handleQuickPatch = () => {
    if (!sourceChoice || !effectiveDest) return;
    const destEp = outputs.find((o) => o.id === effectiveDest);
    if (sourceChoice === 'sys:all') {
      bridge.addRoute({
        sourceKind: 'system',
        sourceName: 'System Audio (All Apps)',
        destEndpointId: effectiveDest,
        destName: destEp?.name,
      });
    } else if (sourceChoice.startsWith('app:')) {
      const pid = Number(sourceChoice.slice(4));
      const app = apps.find((a) => a.pid === pid);
      if (!app) return;
      bridge.addRoute({
        sourceKind: 'app',
        sourcePid: app.pid,
        sourceExe: app.exe,
        sourceIdentityKey: app.identityKey,
        sourceName: app.name,
        destEndpointId: effectiveDest,
        destName: destEp?.name,
      });
    } else if (sourceChoice.startsWith('cap:')) {
      const capId = sourceChoice.slice(4);
      const inp = inputs.find((i) => i.id === capId);
      if (!inp) return;
      bridge.addRoute({
        sourceKind: 'capture',
        sourceEndpointId: inp.id,
        sourceName: inp.name,
        destEndpointId: effectiveDest,
        destName: destEp?.name,
      });
    }
  };

  const handleDrop = (e: React.DragEvent) => {
    e.preventDefault();
    setDragDepth(0);
    const raw = e.dataTransfer.getData('application/x-patchribbon-source');
    if (!raw || !effectiveDest) return;
    try {
      const src = JSON.parse(raw) as Partial<{ sourceKind: string; sourcePid: number; sourceEndpointId: string }>;
      const destEp = outputs.find((o) => o.id === effectiveDest);
      if (!destEp) return;
      const app = apps.find((entry) => entry.pid === src.sourcePid);
      const input = inputs.find((entry) => entry.id === src.sourceEndpointId);
      const destination = { destEndpointId: destEp.id, destName: destEp.name };
      if (src.sourceKind === 'app' && app) {
        bridge.addRoute({ ...destination, sourceKind: 'app', sourcePid: app.pid,
          sourceName: app.name, sourceExe: app.exe, sourceIdentityKey: app.identityKey });
      } else if (src.sourceKind === 'capture' && input) {
        bridge.addRoute({ ...destination, sourceKind: 'capture', sourceName: input.name, sourceEndpointId: input.id });
      } else if (src.sourceKind === 'system') {
        bridge.addRoute({ ...destination, sourceKind: 'system', sourceName: 'System Audio (All Apps)' });
      }
    } catch {
      // ignore invalid drag payload
    }
  };

  // Active destination buses (for pre-limiter Master VFD Meters!)
  const activeDestBuses = useMemo(() => {
    const ids = new Set(routes.filter((r) => r.enabled).map((r) => r.destEndpointId));
    return outputs.filter((o) => ids.has(o.id));
  }, [routes, outputs]);

  const firstPlayingApp = apps.find((a) => a.active);
  const altOutputForPlaying = bridge.isMac()
    ? macDestination(outputs, lastDestId, firstPlayingApp?.endpointId)
    : firstPlayingApp
      ? outputs.find((o) => o.id !== firstPlayingApp.endpointId) ?? outputs[0]
      : outputs[0];
  const defaultMic = inputs.find((i) => i.isDefault) ?? inputs[0];

  const appIconFor = (route: RouteItem) => {
    if (route.sourceKind !== 'app') return '';
    const app = apps.find(
      (a) =>
        (route.sourceIdentityKey && a.identityKey === route.sourceIdentityKey) ||
        a.pid === route.sourcePid,
    );
    return app ? bridge.getIcon(app.exePath) : '';
  };

  return (
    <div
      className="workspace-scroll"
      role="tabpanel"
      aria-label="Simple routing view"
      onDragEnter={(e) => {
        if (e.dataTransfer.types.includes('application/x-patchribbon-source')) {
          e.preventDefault();
          setDragDepth((d) => d + 1);
        }
      }}
      onDragOver={(e) => {
        if (e.dataTransfer.types.includes('application/x-patchribbon-source')) {
          e.preventDefault();
        }
      }}
      onDragLeave={() => setDragDepth((d) => Math.max(0, d - 1))}
      onDrop={handleDrop}
    >
      {/* Unified Quick Patch Bar */}
      <div
        className="quick-patch"
        style={
          dragDepth > 0
            ? { borderColor: 'var(--accent)', boxShadow: '0 0 18px var(--accent-glow)' }
            : undefined
        }
      >
        <span className="quick-patch-label">Patch</span>
        <select
          className="select-vfd"
          aria-label="Choose source application or microphone"
          value={sourceChoice}
          onChange={(e) => setSourceChoice(e.target.value)}
        >
          <option value="">Choose an app, mic, or system audio…</option>
          <option value="sys:all">System Audio (All Apps · starts muted)</option>
          {apps.length > 0 && (
            <optgroup label="Applications">
              {apps.map((a) => (
                <option key={a.identityKey || a.pid} value={`app:${a.pid}`}>
                  {a.name} ({a.active ? 'Playing' : 'Idle'})
                </option>
              ))}
            </optgroup>
          )}
          {inputs.length > 0 && (
            <optgroup label="Mics & Hardware Inputs (start muted)">
              {inputs.map((i) => (
                <option key={i.id} value={`cap:${i.id}`}>
                  {i.name} ({i.channels}ch)
                </option>
              ))}
            </optgroup>
          )}
        </select>

        <ArrowRight size={15} style={{ color: 'var(--accent)', flexShrink: 0 }} aria-hidden="true" />

        <select
          className="select-vfd"
          aria-label="Choose destination playback output"
          value={effectiveDest}
          onChange={(e) => onSelectDest(e.target.value)}
        >
          {missingDest && <option value="">Selected output offline · Choose an output</option>}
          {outputs.length === 0 && !missingDest && <option value="">No playback outputs detected</option>}
          {outputs.map((o) => {
            const isSameAsApp = selectedAppForPicker && selectedAppForPicker.endpointId === o.id;
            return (
              <option key={o.id} value={o.id}>
                {o.name}
                {o.isVirtual ? ' [VIRTUAL]' : ''}
                {o.channels > 2 ? ` (${o.channels}ch)` : ''}
                {isSameAsApp ? ' — already playing here' : ''}
              </option>
            );
          })}
        </select>

        <button
          className="btn-primary"
          disabled={!sourceChoice || !effectiveDest}
          onClick={handleQuickPatch}
        >
          <Plus size={15} /> Create Route
        </button>

        {routes.length > 0 && (
          <button
            className="btn-ghost"
            title="Clear all routes (undoable with Ctrl+Z)"
            onClick={() => {
              bridge.clearAllRoutes();
              onTriggerUndoToast('Cleared all routes');
            }}
          >
            Clear All
          </button>
        )}
      </div>

      {/* Output Bus Master VFD Meters (pre-limiter all-channel clip) */}
      {activeDestBuses.length > 0 && (
        <div className="bus-bar" aria-label="Active Output Bus Master Meters">
          {activeDestBuses.map((bus) => (
            <div key={bus.id} className="bus-card">
              <div className="bus-card-hdr">
                <span style={{ overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' }}>
                  BUS · {bus.name}
                </span>
                <span className="mono" style={{ fontSize: 10.5, color: 'var(--text-muted)' }}>
                  {bus.channels}ch
                </span>
              </div>
              <VfdMeter
                destId={bus.id}
                stage="master"
                label={bridge.isMac() ? 'POST-LIMITER' : 'SUM / PRE-LIMITER'}
                clipped={bus.busClipped}
                onClearClip={() => bridge.clearClips()}
                compact
              />
            </div>
          ))}
        </div>
      )}

      {/* Empty Stage — 3 Actionable One-Click Recipes */}
      {routes.length === 0 ? (
        <div className="recipes-stage">
          <div className="recipes-head">
            <div className="recipes-head-copy">
              <h2>Start with a Patch Recipe</h2>
              <p>
                Pick a one-click starting patch below, click <strong>+</strong> on any live source in
                the left rail, or switch to <strong>Matrix</strong> (<code>Ctrl+M</code>) for full
                channel crosspoints.
              </p>
            </div>
            <img
              src={recipeSpotUrl}
              alt=""
              aria-hidden="true"
              className="recipes-spot"
              draggable={false}
            />
          </div>
          <div className="recipes-grid">
            <button
              className="recipe-card"
              disabled={!firstPlayingApp || !altOutputForPlaying}
              onClick={() => {
                if (!firstPlayingApp || !altOutputForPlaying) return;
                onSelectDest(altOutputForPlaying.id);
                bridge.addRoute({
                  sourceKind: 'app',
                  sourcePid: firstPlayingApp.pid,
                  sourceExe: firstPlayingApp.exe,
                  sourceIdentityKey: firstPlayingApp.identityKey,
                  sourceName: firstPlayingApp.name,
                  destEndpointId: altOutputForPlaying.id,
                  destName: altOutputForPlaying.name,
                });
              }}
            >
              <span className="recipe-title">
                <AppWindow size={15} /> Route Active App
              </span>
              <span className="recipe-desc">
                {firstPlayingApp && altOutputForPlaying
                  ? `Patch ${firstPlayingApp.name} → ${altOutputForPlaying.name} with ${bridge.isMac() ? 'a Core Audio process tap' : 'isolated process loopback'}.`
                  : 'Play audio in Chrome, Spotify, or Discord to enable instant one-click routing.'}
              </span>
            </button>

            <button
              className="recipe-card"
              disabled={!defaultMic || !effectiveDest}
              onClick={() => {
                if (!defaultMic || !effectiveDest) return;
                const dst = outputs.find((o) => o.id === effectiveDest);
                bridge.addRoute({
                  sourceKind: 'capture',
                  sourceEndpointId: defaultMic.id,
                  sourceName: defaultMic.name,
                  destEndpointId: effectiveDest,
                  destName: dst?.name,
                });
              }}
            >
              <span className="recipe-title">
                <Mic size={15} /> Monitor Mic Safely
              </span>
              <span className="recipe-desc">
                {defaultMic
                  ? `Patch ${defaultMic.name} starting muted so you can check input levels before unmuting.`
                  : 'Connect a microphone or audio interface to monitor it safely.'}
              </span>
            </button>

            <button
              className="recipe-card"
              disabled={!effectiveDest}
              onClick={() => {
                if (!effectiveDest) return;
                const dst = outputs.find((o) => o.id === effectiveDest);
                bridge.addRoute({
                  sourceKind: 'system',
                  sourceName: 'System Audio (All Apps)',
                  destEndpointId: effectiveDest,
                  destName: dst?.name,
                });
              }}
            >
              <span className="recipe-title">
                <Globe size={15} /> Capture System Audio
              </span>
              <span className="recipe-desc">
                Route all {bridge.isMac() ? 'macOS' : 'Windows'} desktop audio (excluding Patch Ribbon) into a secondary monitor or
                virtual cable. Starts muted for loop safety.
              </span>
            </button>
          </div>
        </div>
      ) : (
        <div className="routes-stack">
          {routes.map((route) => {
            const icon = appIconFor(route);
            const destEp = outputs.find((o) => o.id === route.destEndpointId);
            const destChCount = destEp?.channels ?? 2;
            const isWarn =
              route.state === 'waiting_app' ||
              route.state === 'waiting_output' ||
              route.state === 'channel_unavailable' ||
              route.state === 'retrying';
            const isErr = route.state === 'error';

            return (
              <div
                key={route.id}
                tabIndex={0}
                className={`route-strip state-${route.state} ${
                  selectedRouteId === route.id ? 'selected' : ''
                }`}
                onClick={() => onSelectRoute(route.id)}
                onKeyDown={(e) => {
                  if (e.key === 'Enter' || e.key === ' ') {
                    onSelectRoute(route.id);
                  }
                }}
              >
                {/* Top Patch Header */}
                <div className="route-top">
                  <div className="route-endpoint-pill">
                    <div className="source-icon">
                      {route.sourceKind === 'capture' ? (
                        <Mic size={14} />
                      ) : route.sourceKind === 'system' ? (
                        <Globe size={14} />
                      ) : icon ? (
                        <img src={icon} alt="" />
                      ) : (
                        <AppWindow size={14} />
                      )}
                    </div>
                    <div className="route-endpoint-meta">
                      <span className="route-endpoint-title">
                        {route.sourceName || route.sourceExe}
                      </span>
                      <span className="route-endpoint-sub">
                        {route.sourceKind === 'app'
                          ? 'APP LOOPBACK'
                          : route.sourceKind === 'system'
                            ? 'SYSTEM LOOPBACK'
                            : `INPUT · ${route.inputMode === 'stereo' ? `CH ${route.srcChL + 1}/${route.srcChR + 1}` : route.inputMode === 'mono_l' ? `CH ${route.srcChL + 1} MONO` : `CH ${route.srcChR + 1} MONO`}`}
                      </span>
                    </div>
                  </div>

                  {/* Living Signal Ribbon */}
                  <SignalRibbon route={route} />

                  {/* Live-switchable Output Selector */}
                  <select
                    className="select-vfd route-dest-select"
                    aria-label={`Destination output for ${route.sourceName}`}
                    value={route.destEndpointId}
                    onClick={(e) => e.stopPropagation()}
                    onChange={(e) =>
                      bridge.updateRoute(route.id, { destEndpointId: e.target.value })
                    }
                  >
                    {!outputs.some((o) => o.id === route.destEndpointId) && (
                      <option value={route.destEndpointId}>{route.destName} (Offline)</option>
                    )}
                    {outputs.map((o) => (
                      <option key={o.id} value={o.id}>
                        {o.name}
                        {o.isVirtual ? ' [VIRTUAL]' : ''}
                      </option>
                    ))}
                  </select>

                  <div className="route-actions-top">
                    <button
                      className={`hw-btn ${route.enabled ? 'accent-on' : ''}`}
                      aria-pressed={route.enabled}
                      title={route.enabled ? 'Pause route' : 'Resume route'}
                      onClick={(e) => {
                        e.stopPropagation();
                        bridge.updateRoute(route.id, { enabled: !route.enabled });
                      }}
                    >
                      {route.enabled ? <Pause size={13} /> : <Play size={13} />}
                    </button>
                    <button
                      className="hw-btn"
                      aria-label={`Remove route ${route.sourceName}`}
                      title="Remove route (Ctrl+Z to undo)"
                      onClick={(e) => {
                        e.stopPropagation();
                        bridge.removeRoute(route.id);
                        onTriggerUndoToast(`Removed ${route.sourceName}`);
                      }}
                    >
                      <Trash2 size={13} />
                    </button>
                  </div>
                </div>

                {/* 60 FPS VFD Meters Deck */}
                <div className="meters-deck">
                  <VfdMeter routeId={route.id} stage="input" label="INPUT (PRE-FADER)" />
                  <VfdMeter
                    routeId={route.id}
                    stage="output"
                    label={`SEND (POST-FADER · CH ${route.destChL + 1}${route.destChL === route.destChR ? '' : `/${route.destChR + 1}`})`}
                    clipped={route.clipped}
                    onClearClip={() => bridge.clearClips()}
                  />
                </div>

                {/* Strip Fader & Tactile Controls */}
                <div className="strip-controls">
                  <AudioFader routeId={route.id} gainDb={route.gainDb} />

                  <div className="tactile-group">
                    {bridge.isMac() && route.sourceKind === 'capture' && (
                      <select className="select-compact" aria-label="Source channel pair"
                        value={`${route.srcChL}-${route.srcChR}`} onClick={(e) => e.stopPropagation()}
                        onChange={(e) => {
                          const [srcChL, srcChR] = e.target.value.split('-').map(Number);
                          bridge.updateRoute(route.id, { srcChL, srcChR });
                        }}>
                        {inputPairs(inputs.find((i) => i.id === route.sourceEndpointId), route).map(({ left, right }) => (
                          <option key={`${left}-${right}`} value={`${left}-${right}`}>
                            {left === right ? `Input ${left + 1}` : `Input ${left + 1}–${right + 1}`}
                          </option>
                        ))}
                      </select>
                    )}
                    {/* Input channel mode selector for hardware mics/interfaces */}
                    {route.sourceKind === 'capture' && (
                      <select
                        className="select-compact"
                        aria-label="Input channel mode"
                        value={route.inputMode}
                        onClick={(e) => e.stopPropagation()}
                        onChange={(e) =>
                          bridge.updateRoute(route.id, {
                            inputMode: e.target.value as InputChannelMode,
                          })
                        }
                      >
                        <option value="stereo">Stereo pair</option>
                        <option value="mono_l">Left channel mono</option>
                        <option value="mono_r">Right channel mono</option>
                      </select>
                    )}

                    {/* Output channel pair selector for multichannel outputs */}
                    {destChCount > 2 && (
                      <select
                        className="select-compact"
                        aria-label="Destination channel pair"
                        value={`${route.destChL}-${route.destChR}`}
                        onClick={(e) => e.stopPropagation()}
                        onChange={(e) => {
                          const [l, r] = e.target.value.split('-').map(Number);
                          bridge.updateRoute(route.id, { destChL: l, destChR: r });
                        }}
                      >
                        {Array.from({ length: Math.ceil(destChCount / 2) }, (_, p) => {
                          const l = p * 2;
                          const r = l + 1 < destChCount ? l + 1 : l;
                          return (
                            <option key={p} value={`${l}-${r}`}>
                              {l === r ? `Out Ch ${l + 1} (Mono)` : `Out Ch ${l + 1}–${r + 1}`}
                            </option>
                          );
                        })}
                      </select>
                    )}

                    <button
                      className={`hw-btn ${route.muted ? 'mute-on' : ''}`}
                      aria-pressed={route.muted}
                      title="Mute route (smooth 15ms ramp)"
                      onClick={(e) => {
                        e.stopPropagation();
                        bridge.updateRoute(route.id, { muted: !route.muted });
                      }}
                    >
                      {route.muted ? <VolumeX size={13} /> : 'M'}
                    </button>
                    <button
                      className={`hw-btn ${route.solo ? 'solo-on' : ''}`}
                      aria-pressed={route.solo}
                      title={`Solo on ${route.destName} only (does not mute other outputs)`}
                      onClick={(e) => {
                        e.stopPropagation();
                        bridge.updateRoute(route.id, { solo: !route.solo });
                      }}
                    >
                      S
                    </button>
                    <button
                      className={`hw-btn ${route.swapLR ? 'accent-on' : ''}`}
                      aria-pressed={route.swapLR}
                      title="Swap Left / Right channels"
                      onClick={(e) => {
                        e.stopPropagation();
                        bridge.updateRoute(route.id, { swapLR: !route.swapLR });
                      }}
                    >
                      <ArrowLeftRight size={12} /> L↔R
                    </button>
                    <button
                      className={`hw-btn ${route.mono ? 'accent-on' : ''}`}
                      aria-pressed={route.mono}
                      title="Sum stereo to mono"
                      onClick={(e) => {
                        e.stopPropagation();
                        bridge.updateRoute(route.id, { mono: !route.mono });
                      }}
                    >
                      MONO
                    </button>
                  </div>
                </div>

                {/* Feedback Safety Guard Notice */}
                {route.autoMutedForSafety && route.muted && (
                  <div className="route-alert info" onClick={(e) => e.stopPropagation()}>
                    <div className="route-alert-left">
                      <ShieldCheck size={14} style={{ color: 'var(--accent)', flexShrink: 0 }} />
                      <span>
                        Started muted to prevent acoustic or digital feedback. Check levels above,
                        then unmute when ready.
                      </span>
                    </div>
                    <button
                      className="btn-alert-action"
                      onClick={() => bridge.updateRoute(route.id, { muted: false })}
                    >
                      Unmute Now
                    </button>
                  </div>
                )}

                {/* Honest Windows Mixer Mute Rescue (verified: Windows mutes Process Loopback when app is muted!) */}
                {!bridge.isMac() && route.sourceKind === 'app' && route.originalMuted && (
                  <div className="route-alert" onClick={(e) => e.stopPropagation()}>
                    <div className="route-alert-left">
                      <AlertTriangle size={14} style={{ color: 'var(--warn)', flexShrink: 0 }} />
                      <span>
                        <strong>{route.sourceName} is muted in Windows Volume Mixer.</strong> Windows
                        silences app capture while an app is muted.
                      </span>
                    </div>
                    <button
                      className="btn-alert-action"
                      onClick={() => bridge.unmuteAppInWindows(route.id)}
                    >
                      Unmute in Windows
                    </button>
                  </div>
                )}

                {/* Honest Double-Monitoring Guidance (redirect original app via Windows App Volume) */}
                {route.doubleMonitoring && !route.originalMuted && (
                  <div className="route-alert" onClick={(e) => e.stopPropagation()}>
                    <div className="route-alert-left">
                      <AlertTriangle size={14} style={{ color: 'var(--warn)', flexShrink: 0 }} />
                      <span>
                        <strong>Double monitoring:</strong> {route.sourceName} is already playing on{' '}
                        <strong>{route.originalEndpointName}</strong>. {bridge.isMac()
                          ? 'Choose a different Patch Ribbon output to avoid hearing the app twice.'
                          : "Choose another output here or move the app's original playback to a virtual cable in Windows Sound."}
                      </span>
                    </div>
                    {!bridge.isMac() && (
                      <button className="btn-ghost" onClick={() => bridge.openAppVolumeSettings()}>
                        <ExternalLink size={12} /> Windows App Volume
                      </button>
                    )}
                  </div>
                )}

                {(isWarn || isErr || route.feedbackBlocked || (route.state === 'no_signal' && route.reason)) && (
                  <div
                    className={`route-alert ${isErr ? 'error' : ''}`}
                    onClick={(e) => e.stopPropagation()}
                  >
                    <div className="route-alert-left">
                      <AlertTriangle size={14} style={{ flexShrink: 0 }} />
                      <span>{route.reason}</span>
                    </div>
                    {route.state === 'channel_unavailable' && (
                      <button
                        className="btn-alert-action"
                        onClick={() => bridge.updateRoute(route.id, { destChL: 0, destChR: destChCount === 1 ? 0 : 1 })}
                      >
                        {destChCount === 1 ? 'Remap to Ch 1' : 'Remap to Ch 1–2'}
                      </button>
                    )}
                  </div>
                )}
              </div>
            );
          })}
        </div>
      )}
    </div>
  );
}
