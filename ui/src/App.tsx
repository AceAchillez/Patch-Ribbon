import { useEffect, useMemo, useState } from 'react';
import { Grid3x3, Save, ShieldAlert, Sliders, Trash2 } from 'lucide-react';
import { bridge } from './bridge';
import { MatrixView } from './components/MatrixView';
import { SimpleView } from './components/SimpleView';
import { SourcesSidebar } from './components/SourcesSidebar';
import { TraceDrawer } from './components/TraceDrawer';
import type { AudioApp, AudioEndpoint, EngineState, SnapshotSlot } from './types';

const INITIAL_STATE: EngineState = {
  panicMute: false,
  anySolo: false,
  engineSampleRate: 48000,
  apps: [],
  inputs: [],
  outputs: [],
  routes: [],
  snapshots: [1, 2, 3, 4, 5, 6].map((slot) => ({
    slot,
    name: `Scene ${slot}`,
    populated: false,
    routeCount: 0,
  })),
};

export function App() {
  const [state, setState] = useState<EngineState>(INITIAL_STATE);
  const [mode, setMode] = useState<'simple' | 'matrix'>('simple');
  const [selectedRouteId, setSelectedRouteId] = useState<string | null>(null);
  const [editingSnap, setEditingSnap] = useState<SnapshotSlot | null>(null);
  const [snapNameDraft, setSnapNameDraft] = useState('');

  useEffect(() => {
    return bridge.subscribeState((next) => {
      setState(next);
      setSelectedRouteId((prev) => {
        if (prev && next.routes.some((r) => r.id === prev)) return prev;
        return next.routes[0]?.id ?? null;
      });
    });
  }, []);

  // Studio keyboard shortcuts (Ctrl+M = switch mode, Alt+M = Panic Mute)
  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      if (e.target instanceof HTMLInputElement || e.target instanceof HTMLSelectElement) return;
      if (e.altKey && e.key.toLowerCase() === 'm') {
        e.preventDefault();
        bridge.setPanicMute(!state.panicMute);
      } else if (e.ctrlKey && e.key.toLowerCase() === 'm') {
        e.preventDefault();
        setMode((m) => (m === 'simple' ? 'matrix' : 'simple'));
      }
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [state.panicMute]);

  const defaultOutput = useMemo(
    () => state.outputs.find((o) => o.isDefault) ?? state.outputs[0],
    [state.outputs],
  );

  const selectedRoute = useMemo(
    () => state.routes.find((r) => r.id === selectedRouteId) ?? state.routes[0],
    [state.routes, selectedRouteId],
  );

  const runningCount = state.routes.filter((r) => r.state === 'running').length;
  const anyClip = state.routes.some((r) => r.clipped);

  const handleQuickAddApp = (app: AudioApp) => {
    // Prefer an output that isn't the app's original playback endpoint to prevent double monitoring
    const preferredDest =
      state.outputs.find((o) => o.id !== app.endpointId) ?? defaultOutput;
    if (!preferredDest) return;
    bridge.addRoute({
      sourceKind: 'app',
      sourcePid: app.pid,
      sourceExe: app.exe,
      sourceName: app.name,
      destEndpointId: preferredDest.id,
      destName: preferredDest.name,
    });
  };

  const handleQuickAddInput = (input: AudioEndpoint) => {
    if (!defaultOutput) return;
    bridge.addRoute({
      sourceKind: 'capture',
      sourceEndpointId: input.id,
      sourceName: input.name,
      destEndpointId: defaultOutput.id,
      destName: defaultOutput.name,
    });
  };

  const openSnapEditor = (slot: SnapshotSlot) => {
    setEditingSnap(slot);
    setSnapNameDraft(slot.name);
  };

  return (
    <div className="app-shell">
      {/* Top Studio Console Bar */}
      <header className="topbar">
        <div className="topbar-left">
          <div className="brand">
            <div className="brand-mark" aria-hidden="true">
              <svg width="18" height="18" viewBox="0 0 18 18" fill="none">
                <path
                  d="M3 13C6.5 13 6.5 5 10.5 5C12.8 5 13.8 5 15 5"
                  stroke="#A8A399"
                  strokeWidth="1.7"
                  strokeLinecap="round"
                />
                <path
                  d="M3 5C6.5 5 6.5 13 10.5 13C12.8 13 13.8 13 15 13"
                  stroke="#85CED1"
                  strokeWidth="1.9"
                  strokeLinecap="round"
                />
                <circle cx="3" cy="5" r="2" fill="#85CED1" />
                <circle cx="3" cy="13" r="1.8" fill="#A8A399" />
                <circle cx="15" cy="13" r="2" fill="#85CED1" />
                <circle cx="15" cy="5" r="1.8" fill="#A8A399" />
              </svg>
            </div>
            <div>
              <div className="brand-name">Patch Ribbon</div>
              <div className="brand-sub">Audio Patchbay</div>
            </div>
          </div>

          <div className="mode-switch" role="tablist" aria-label="Routing view mode">
            <button
              role="tab"
              aria-selected={mode === 'simple'}
              className={`mode-btn ${mode === 'simple' ? 'active' : ''}`}
              onClick={() => setMode('simple')}
            >
              <Sliders size={13} /> Simple
            </button>
            <button
              role="tab"
              aria-selected={mode === 'matrix'}
              className={`mode-btn ${mode === 'matrix' ? 'active' : ''}`}
              onClick={() => setMode('matrix')}
            >
              <Grid3x3 size={13} /> Matrix
            </button>
          </div>

          {/* 6 Snapshot Slots */}
          <div
            className="snapshots-bar"
            title="Click a lit slot to recall · Click an empty slot or right-click any slot to save current patch"
          >
            <span className="snap-label">Scenes</span>
            {state.snapshots.map((slot) => (
              <button
                key={slot.slot}
                className={`snap-slot ${slot.populated ? 'populated' : ''}`}
                title={
                  slot.populated
                    ? `${slot.name} (${slot.routeCount} routes) — Click to recall, right-click to overwrite/clear`
                    : `Slot ${slot.slot} (Empty) — Click to save current routes`
                }
                onClick={() => {
                  if (slot.populated) bridge.recallSnapshot(slot.slot);
                  else openSnapEditor(slot);
                }}
                onContextMenu={(e) => {
                  e.preventDefault();
                  openSnapEditor(slot);
                }}
              >
                {slot.slot}
              </button>
            ))}
          </div>
        </div>

        <div className="topbar-right">
          <div className="vfd-readout" title="Audio engine status">
            <span
              className={`vfd-led ${
                state.panicMute ? 'muted' : runningCount > 0 ? 'live' : ''
              }`}
            />
            <span>{(state.engineSampleRate / 1000).toFixed(1)} kHz</span>
            <span>·</span>
            <span>
              {runningCount} / {state.routes.length} live
            </span>
          </div>

          <button
            className={`panic-btn ${state.panicMute ? 'engaged' : ''}`}
            title="Instant Safe Mute for all Patch Ribbon outputs (Alt+M)"
            onClick={() => bridge.setPanicMute(!state.panicMute)}
          >
            <ShieldAlert size={14} />
            {state.panicMute ? 'Muted (Safe)' : 'Safe Mute'}
          </button>
        </div>
      </header>

      {/* Main Split Workspace */}
      <div className="body-layout">
        <SourcesSidebar
          apps={state.apps}
          inputs={state.inputs}
          routes={state.routes}
          defaultOutput={defaultOutput}
          onQuickAddApp={handleQuickAddApp}
          onQuickAddInput={handleQuickAddInput}
        />

        <main className="workspace">
          {mode === 'simple' ? (
            <SimpleView
              apps={state.apps}
              inputs={state.inputs}
              outputs={state.outputs}
              routes={state.routes}
              selectedRouteId={selectedRouteId}
              onSelectRoute={setSelectedRouteId}
            />
          ) : (
            <MatrixView
              apps={state.apps}
              inputs={state.inputs}
              outputs={state.outputs}
              routes={state.routes}
              onSelectRoute={setSelectedRouteId}
            />
          )}
        </main>
      </div>

      {/* Bottom Signal Trace Bar */}
      <TraceDrawer route={selectedRoute} routeCount={state.routes.length} anyClip={anyClip} />

      {/* Snapshot Save / Overwrite Modal */}
      {editingSnap && (
        <div className="popover-backdrop" onClick={() => setEditingSnap(null)}>
          <div className="popover-card" onClick={(e) => e.stopPropagation()}>
            <h3>Scene Slot {editingSnap.slot}</h3>
            <div style={{ fontSize: 12, color: 'var(--text-secondary)' }}>
              Save the current <strong>{state.routes.length}</strong> active route
              {state.routes.length === 1 ? '' : 's'} into slot {editingSnap.slot}.
            </div>
            <input
              className="text-input"
              value={snapNameDraft}
              onChange={(e) => setSnapNameDraft(e.target.value)}
              placeholder="Scene name (e.g. Stream, Mastering, Call)"
              autoFocus
            />
            <div style={{ display: 'flex', justifyContent: 'space-between', gap: 8 }}>
              {editingSnap.populated ? (
                <button
                  className="btn-ghost"
                  onClick={() => {
                    bridge.clearSnapshot(editingSnap.slot);
                    setEditingSnap(null);
                  }}
                >
                  <Trash2 size={13} /> Clear
                </button>
              ) : (
                <span />
              )}
              <div style={{ display: 'flex', gap: 6 }}>
                <button className="btn-ghost" onClick={() => setEditingSnap(null)}>
                  Cancel
                </button>
                <button
                  className="btn-primary"
                  onClick={() => {
                    bridge.saveSnapshot(editingSnap.slot, snapNameDraft.trim() || `Scene ${editingSnap.slot}`);
                    setEditingSnap(null);
                  }}
                >
                  <Save size={13} /> Save Scene
                </button>
              </div>
            </div>
          </div>
        </div>
      )}
    </div>
  );
}
