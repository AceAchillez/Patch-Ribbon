import { useState } from 'react';
import {
  AlertTriangle,
  AppWindow,
  ArrowRight,
  ArrowLeftRight,
  Mic,
  Pause,
  Play,
  Plus,
  Trash2,
  Volume2,
  VolumeX,
  Waves,
} from 'lucide-react';
import { bridge } from '../bridge';
import type { AudioApp, AudioEndpoint, RouteItem } from '../types';
import { VfdMeter } from './VfdMeter';

interface SimpleViewProps {
  apps: AudioApp[];
  inputs: AudioEndpoint[];
  outputs: AudioEndpoint[];
  routes: RouteItem[];
  selectedRouteId: string | null;
  onSelectRoute: (id: string) => void;
}

export function SimpleView({
  apps,
  inputs,
  outputs,
  routes,
  selectedRouteId,
  onSelectRoute,
}: SimpleViewProps) {
  const [sourceChoice, setSourceChoice] = useState('');
  const [destChoice, setDestChoice] = useState('');
  const [dragOver, setDragOver] = useState(false);

  const effectiveDest = destChoice || outputs[0]?.id || '';

  const handleQuickPatch = () => {
    if (!sourceChoice || !effectiveDest) return;
    const destEp = outputs.find((o) => o.id === effectiveDest);
    if (sourceChoice.startsWith('app:')) {
      const pid = Number(sourceChoice.slice(4));
      const app = apps.find((a) => a.pid === pid);
      if (!app) return;
      bridge.addRoute({
        sourceKind: 'app',
        sourcePid: app.pid,
        sourceExe: app.exe,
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
    setDragOver(false);
    const raw = e.dataTransfer.getData('application/x-patchribbon-source');
    if (!raw || !effectiveDest) return;
    try {
      const src = JSON.parse(raw);
      const destEp = outputs.find((o) => o.id === effectiveDest);
      bridge.addRoute({
        ...src,
        destEndpointId: effectiveDest,
        destName: destEp?.name,
      });
    } catch {
      // ignore invalid drag payload
    }
  };

  const appIconFor = (route: RouteItem) => {
    if (route.sourceKind !== 'app') return '';
    return apps.find((a) => a.pid === route.sourcePid)?.icon || '';
  };

  return (
    <div
      className="workspace-scroll"
      onDragOver={(e) => {
        e.preventDefault();
        setDragOver(true);
      }}
      onDragLeave={() => setDragOver(false)}
      onDrop={handleDrop}
    >
      {/* Quick Patch Bar */}
      <div
        className="quick-patch"
        style={dragOver ? { borderColor: 'var(--accent)', boxShadow: '0 0 18px var(--accent-glow)' } : undefined}
      >
        <span className="quick-patch-label">Patch</span>
        <select
          className="select-vfd"
          value={sourceChoice}
          onChange={(e) => setSourceChoice(e.target.value)}
        >
          <option value="">Choose an app or microphone…</option>
          {apps.length > 0 && (
            <optgroup label="Playing & Idle Apps">
              {apps.map((a) => (
                <option key={a.pid} value={`app:${a.pid}`}>
                  {a.name} ({a.active ? 'Playing' : 'Idle'}) · PID {a.pid}
                </option>
              ))}
            </optgroup>
          )}
          {inputs.length > 0 && (
            <optgroup label="Mics & Hardware Inputs">
              {inputs.map((i) => (
                <option key={i.id} value={`cap:${i.id}`}>
                  {i.name} ({i.channels}ch)
                </option>
              ))}
            </optgroup>
          )}
        </select>

        <ArrowRight size={15} style={{ color: 'var(--accent)', flexShrink: 0 }} />

        <select
          className="select-vfd"
          value={effectiveDest}
          onChange={(e) => setDestChoice(e.target.value)}
        >
          {outputs.length === 0 && <option value="">No playback outputs detected</option>}
          {outputs.map((o) => (
            <option key={o.id} value={o.id}>
              {o.name} {o.channels > 2 ? `(${o.channels}ch)` : ''}
            </option>
          ))}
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
            title="Remove all routes"
            onClick={() => bridge.clearAllRoutes()}
          >
            Clear All
          </button>
        )}
      </div>

      {/* Empty Stage */}
      {routes.length === 0 ? (
        <div className="empty-stage">
          <div className="empty-icon">
            <Waves size={24} />
          </div>
          <h2>Ready to patch</h2>
          <p>
            Click <strong>+</strong> next to any app or microphone in the left rail, drag a source
            onto this deck, or use the quick patch bar above. Switch to <strong>Matrix</strong>{' '}
            anytime for full Omnibus-style channel patching.
          </p>
        </div>
      ) : (
        <div className="routes-stack">
          {routes.map((route) => {
            const icon = appIconFor(route);
            const isLive = route.state === 'running';
            const isWarn = route.state === 'waiting_app' || route.state === 'waiting_output';
            const isErr = route.state === 'error';
            const pipeClass = isErr ? 'error' : isWarn ? 'warn' : isLive ? 'live' : '';
            const statusText =
              route.state === 'running'
                ? `${(route.sampleRate / 1000).toFixed(1)}k · ${route.latencyMs.toFixed(0)}ms`
                : route.state === 'muted'
                  ? 'MUTED'
                  : route.state === 'waiting_app'
                    ? 'WAITING FOR APP'
                    : route.state === 'waiting_output'
                      ? 'OUTPUT OFFLINE'
                      : route.state === 'error'
                        ? 'FAULT'
                        : 'PAUSED';

            return (
              <div
                key={route.id}
                className={`route-strip state-${route.state} ${
                  selectedRouteId === route.id ? 'selected' : ''
                }`}
                onClick={() => onSelectRoute(route.id)}
              >
                {/* Top Patch Header */}
                <div className="route-top">
                  <div className="route-endpoint-pill">
                    <div className="source-icon">
                      {route.sourceKind === 'capture' ? (
                        <Mic size={15} />
                      ) : icon ? (
                        <img src={icon} alt="" />
                      ) : (
                        <AppWindow size={15} />
                      )}
                    </div>
                    <div className="route-endpoint-meta">
                      <span className="route-endpoint-title">{route.sourceName || route.sourceExe}</span>
                      <span className="route-endpoint-sub">
                        {route.sourceKind === 'app'
                          ? `APP · PID ${route.sourcePid || '—'}`
                          : 'HARDWARE INPUT'}
                      </span>
                    </div>
                  </div>

                  {/* Animated Signal Flow Connector */}
                  <div className="signal-pipe">
                    <div className={`pipe-line ${pipeClass}`} />
                    <span className={`pipe-status-badge ${pipeClass}`}>{statusText}</span>
                  </div>

                  {/* Live-switchable Output Selector */}
                  <select
                    className="select-vfd route-dest-select"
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
                      </option>
                    ))}
                  </select>

                  <div className="route-actions-top">
                    <button
                      className={`hw-btn ${route.enabled ? 'accent-on' : ''}`}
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
                      title="Remove route"
                      onClick={(e) => {
                        e.stopPropagation();
                        bridge.removeRoute(route.id);
                      }}
                    >
                      <Trash2 size={13} />
                    </button>
                  </div>
                </div>

                {/* 60 FPS VFD Meters Deck */}
                <div className="meters-deck">
                  <VfdMeter routeId={route.id} stage="input" label="INPUT PRE-FADER" />
                  <VfdMeter
                    routeId={route.id}
                    stage="output"
                    label={`OUTPUT CH ${route.destChL + 1}/${route.destChR + 1}`}
                    clipped={route.clipped}
                    onClearClip={() => bridge.clearClips()}
                  />
                </div>

                {/* Strip Fader & Tactile Controls */}
                <div className="strip-controls">
                  <div className="fader-group">
                    <Volume2 size={14} style={{ color: 'var(--text-muted)' }} />
                    <input
                      type="range"
                      className="gain-slider"
                      min={-60}
                      max={12}
                      step={0.5}
                      value={route.gainDb}
                      onClick={(e) => e.stopPropagation()}
                      onDoubleClick={(e) => {
                        e.stopPropagation();
                        bridge.updateRoute(route.id, { gainDb: 0 });
                      }}
                      onChange={(e) =>
                        bridge.updateRoute(route.id, { gainDb: Number(e.target.value) })
                      }
                    />
                    <button
                      className="gain-readout"
                      title="Click to reset to 0.0 dB unity"
                      onClick={(e) => {
                        e.stopPropagation();
                        bridge.updateRoute(route.id, { gainDb: 0 });
                      }}
                    >
                      {route.gainDb <= -60
                        ? '−∞ dB'
                        : `${route.gainDb > 0 ? '+' : ''}${route.gainDb.toFixed(1)} dB`}
                    </button>
                  </div>

                  <div className="tactile-group">
                    <button
                      className={`hw-btn ${route.muted ? 'mute-on' : ''}`}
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
                      title="Solo route"
                      onClick={(e) => {
                        e.stopPropagation();
                        bridge.updateRoute(route.id, { solo: !route.solo });
                      }}
                    >
                      S
                    </button>
                    <button
                      className={`hw-btn ${route.swapLR ? 'accent-on' : ''}`}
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

                {/* Actionable Signal Trace Alerts */}
                {route.doubleMonitoring && (
                  <div className="route-alert" onClick={(e) => e.stopPropagation()}>
                    <div className="route-alert-left">
                      <AlertTriangle size={14} style={{ color: 'var(--warn)', flexShrink: 0 }} />
                      <span>
                        <strong>Double monitoring:</strong> {route.sourceName} is also unmuted on{' '}
                        <strong>{route.originalEndpointName}</strong>.
                      </span>
                    </div>
                    <button
                      className="btn-alert-action"
                      onClick={() => bridge.setOriginalAppMute(route.id, true)}
                    >
                      Mute Original
                    </button>
                  </div>
                )}

                {!route.doubleMonitoring &&
                  route.sourceKind === 'app' &&
                  route.originalMuted &&
                  route.state === 'running' && (
                    <div className="route-alert info" onClick={(e) => e.stopPropagation()}>
                      <div className="route-alert-left">
                        <VolumeX size={14} style={{ color: 'var(--accent)', flexShrink: 0 }} />
                        <span>
                          Original Windows session on <strong>{route.originalEndpointName}</strong> is
                          muted (clean isolated route).
                        </span>
                      </div>
                      <button
                        className="btn-ghost"
                        onClick={() => bridge.setOriginalAppMute(route.id, false)}
                      >
                        Unmute Original
                      </button>
                    </div>
                  )}

                {(isWarn || isErr) && (
                  <div
                    className={`route-alert ${isErr ? 'error' : ''}`}
                    onClick={(e) => e.stopPropagation()}
                  >
                    <div className="route-alert-left">
                      <AlertTriangle size={14} style={{ flexShrink: 0 }} />
                      <span>{route.reason}</span>
                    </div>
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
