import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  Grid3x3,
  Power,
  RotateCcw,
  Save,
  Settings,
  ShieldAlert,
  Sliders,
  Trash2,
} from 'lucide-react';
import { bridge } from './bridge';
import { macDestination } from './macRouting';
import { MatrixView } from './components/MatrixView';
import { SimpleView } from './components/SimpleView';
import { SourcesSidebar } from './components/SourcesSidebar';
import { TraceDrawer } from './components/TraceDrawer';
import { BrandMark } from './components/BrandMark';
import type { AudioApp, AudioEndpoint, EngineState, SnapshotSlot } from './types';

const INITIAL_STATE: EngineState = {
  revision: 0,
  panicMute: false,
  restoreOnLaunch: true,
  canUndo: false,
  undoLabel: '',
  activeSceneSlot: 0,
  sceneModified: false,
  mmcssActive: false,
  globalHotkeyActive: true,
  engineSampleRate: 48000,
  saveError: '',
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
  const [lastDestId, setLastDestId] = useState('');
  const [editingSnap, setEditingSnap] = useState<SnapshotSlot | null>(null);
  const [snapNameDraft, setSnapNameDraft] = useState('');
  const [showSettings, setShowSettings] = useState(false);
  const [toastMsg, setToastMsg] = useState<string | null>(null);
  const toastTimerRef = useRef<number>(0);

  const triggerUndoToast = useCallback((msg: string) => {
    setToastMsg(msg);
    window.clearTimeout(toastTimerRef.current);
    toastTimerRef.current = window.setTimeout(() => setToastMsg(null), 5000);
  }, []);

  useEffect(() => {
    return bridge.subscribeState((next) => {
      setState(next);
      setSelectedRouteId((prev) => {
        if (prev && next.routes.some((r) => r.id === prev)) return prev;
        return next.routes[0]?.id ?? null;
      });
    });
  }, []);

  // Studio keyboard shortcuts: Ctrl+Z Undo, Ctrl+M mode, Alt+M Safe Mute, Alt+1..6 Recall, Escape close modals
  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      if (e.key === 'Escape') {
        setEditingSnap(null);
        setShowSettings(false);
        return;
      }
      if (e.target instanceof HTMLInputElement || e.target instanceof HTMLSelectElement) return;
      const mac = bridge.isMac();
      const muteKey = mac ? e.code === 'KeyM' : e.key.toLowerCase() === 'm';
      const sceneKey = mac ? e.code.replace(/^Digit/, '') : e.key;
      if ((mac ? e.metaKey : e.ctrlKey) && !e.shiftKey && e.key.toLowerCase() === 'z') {
        if (state.canUndo) {
          e.preventDefault();
          bridge.undo();
          setToastMsg(null);
        }
      } else if (e.altKey && muteKey) {
        e.preventDefault();
        bridge.setPanicMute(!state.panicMute);
      } else if (e.ctrlKey && e.key.toLowerCase() === 'm') {
        e.preventDefault();
        setMode((m) => (m === 'simple' ? 'matrix' : 'simple'));
      } else if (e.altKey && /^[1-6]$/.test(sceneKey)) {
        const slot = Number(sceneKey);
        const snap = state.snapshots.find((s) => s.slot === slot);
        if (snap?.populated) {
          e.preventDefault();
          bridge.recallSnapshot(slot);
          triggerUndoToast(`Recalled ${snap.name}`);
        }
      } else if (e.ctrlKey && e.shiftKey && /^[1-6]$/.test(sceneKey)) {
        const slot = Number(sceneKey);
        const snap = state.snapshots.find((s) => s.slot === slot);
        if (snap) {
          e.preventDefault();
          setEditingSnap(snap);
          setSnapNameDraft(snap.name);
        }
      }
    };
    window.addEventListener('keydown', onKey);
    return () => window.removeEventListener('keydown', onKey);
  }, [state.canUndo, state.panicMute, state.snapshots, triggerUndoToast]);

  const targetOutput = useMemo(() => {
    if (bridge.isMac()) return macDestination(state.outputs, lastDestId);
    if (lastDestId && state.outputs.some((o) => o.id === lastDestId)) {
      return state.outputs.find((o) => o.id === lastDestId);
    }
    return state.outputs.find((o) => o.isDefault) ?? state.outputs[0];
  }, [lastDestId, state.outputs]);

  const selectedRoute = useMemo(
    () => state.routes.find((r) => r.id === selectedRouteId) ?? state.routes[0],
    [state.routes, selectedRouteId],
  );

  const runningCount = state.routes.filter(
    (r) => r.state === 'running' || r.state === 'no_signal',
  ).length;
  const anyClip =
    state.routes.some((r) => r.clipped) || state.outputs.some((o) => Boolean(o.busClipped));

  const outputForApp = (app: AudioApp) => bridge.isMac()
    ? macDestination(state.outputs, lastDestId, app.endpointId)
    : targetOutput;

  const handleQuickAddApp = (app: AudioApp) => {
    const output = outputForApp(app);
    if (!output) return;
    bridge.addRoute({
      sourceKind: 'app',
      sourcePid: app.pid,
      sourceExe: app.exe,
      sourceIdentityKey: app.identityKey,
      sourceName: app.name,
      destEndpointId: output.id,
      destName: output.name,
    });
  };

  const handleQuickAddInput = (input: AudioEndpoint) => {
    if (!targetOutput) return;
    bridge.addRoute({
      sourceKind: 'capture',
      sourceEndpointId: input.id,
      sourceName: input.name,
      destEndpointId: targetOutput.id,
      destName: targetOutput.name,
    });
  };

  const handleQuickAddSystem = () => {
    if (!targetOutput) return;
    bridge.addRoute({
      sourceKind: 'system',
      sourceName: 'System Audio (All Apps)',
      destEndpointId: targetOutput.id,
      destName: targetOutput.name,
    });
  };

  const openSnapEditor = (slot: SnapshotSlot) => {
    setEditingSnap(slot);
    setSnapNameDraft(slot.name);
  };

  return (
    <div className={`app-shell ${bridge.isMac() ? 'mac' : ''} ${state.panicMute ? 'safe-muted' : ''}`}>
      {/* Top Studio Console Bar */}
      <header className="topbar">
        <div className="topbar-left">
          <div className="brand">
            <div className="brand-mark" aria-hidden="true">
              <BrandMark size={20} />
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

          {/* 6 Named Scene Keys + Explicit Save Button */}
          <div className="snapshots-bar" aria-label="Routing scene snapshots">
            <span className="snap-label">Scenes</span>
            {state.snapshots.map((slot) => {
              const isActive = state.activeSceneSlot === slot.slot;
              return (
                <button
                  key={slot.slot}
                  className={`snap-slot ${slot.populated ? 'populated' : ''} ${
                    isActive ? 'active-scene' : ''
                  }`}
                  aria-label={
                    slot.populated
                      ? `Recall scene ${slot.slot}: ${slot.name} (${slot.routeCount} routes)`
                      : `Save to empty scene slot ${slot.slot}`
                  }
                  title={
                    slot.populated
                      ? `${slot.name} (${slot.routeCount} routes) — Click to recall (Alt+${slot.slot}), Shift+click or right-click to edit`
                      : `Slot ${slot.slot} (Empty) — Click to save current patch`
                  }
                  onClick={(e) => {
                    if (e.shiftKey || !slot.populated) openSnapEditor(slot);
                    else {
                      bridge.recallSnapshot(slot.slot);
                      triggerUndoToast(`Recalled ${slot.name}`);
                    }
                  }}
                  onContextMenu={(e) => {
                    e.preventDefault();
                    openSnapEditor(slot);
                  }}
                >
                  <span>{slot.slot}{slot.populated && <span className="snap-name">:{slot.name.slice(0, 8)}</span>}</span>
                  {isActive && state.sceneModified && <span className="snap-mod-dot" title="Modified" />}
                </button>
              );
            })}
            <button
              className="snap-save-trigger"
              aria-label="Save current routes to a scene slot"
              title="Save current routes to a scene slot"
              onClick={() => {
                const target =
                  state.snapshots.find((s) => s.slot === state.activeSceneSlot) ??
                  state.snapshots.find((s) => !s.populated) ??
                  state.snapshots[0];
                openSnapEditor(target);
              }}
            >
              <Save size={13} />
            </button>
          </div>
        </div>

        <div className="topbar-right">
          {state.canUndo && (
            <button
              className="btn-ghost"
              title={`Undo: ${state.undoLabel} (Ctrl+Z)`}
              onClick={() => {
                bridge.undo();
                setToastMsg(null);
              }}
            >
              <RotateCcw size={13} /> Undo
            </button>
          )}

          <div className="vfd-readout" title="Audio engine status">
            <span
              className={`vfd-led ${
                state.panicMute ? 'muted' : runningCount > 0 ? 'live' : ''
              }`}
            />
            <span>{(state.engineSampleRate / 1000).toFixed(1)} kHz</span>
            <span>·</span>
            <span>
              {runningCount}/{state.routes.length} live
            </span>
          </div>

          <button
            className={`panic-btn ${state.panicMute ? 'engaged' : ''}`}
            aria-pressed={state.panicMute}
            title={`Safe Mute all Patch Ribbon outputs (${bridge.isMac() ? 'Control+Option+Shift+M' : 'Ctrl+Alt+Shift+M'})`}
            onClick={() => bridge.setPanicMute(!state.panicMute)}
          >
            <ShieldAlert size={14} />
            {state.panicMute ? 'Safe Muted' : 'Safe Mute'}
          </button>

          <button
            className="btn-ghost"
            aria-label="Settings and Quit"
            title="Settings & Quit"
            onClick={() => setShowSettings(true)}
          >
            <Settings size={14} />
          </button>
        </div>
      </header>

      {/* Main Split Workspace */}
      <div className="body-layout">
        <SourcesSidebar
          apps={state.apps}
          inputs={state.inputs}
          routes={state.routes}
          targetOutput={targetOutput}
          outputForApp={outputForApp}
          onQuickAddApp={handleQuickAddApp}
          onQuickAddInput={handleQuickAddInput}
          onQuickAddSystem={handleQuickAddSystem}
        />

        <main className="workspace">
          {mode === 'simple' ? (
            <SimpleView
              apps={state.apps}
              inputs={state.inputs}
              outputs={state.outputs}
              routes={state.routes}
              selectedRouteId={selectedRouteId}
              lastDestId={lastDestId}
              onSelectDest={setLastDestId}
              onSelectRoute={setSelectedRouteId}
              onTriggerUndoToast={triggerUndoToast}
            />
          ) : (
            <MatrixView
              apps={state.apps}
              inputs={state.inputs}
              outputs={state.outputs}
              routes={state.routes}
              selectedRouteId={selectedRouteId}
              onSelectRoute={setSelectedRouteId}
              onTriggerUndoToast={triggerUndoToast}
            />
          )}
        </main>
      </div>

      {/* Bottom Signal Trace Bar */}
      <TraceDrawer
        route={selectedRoute}
        routeCount={state.routes.length}
        mmcssActive={state.mmcssActive}
        sampleRate={state.engineSampleRate}
        anyClip={anyClip}
        saveError={state.saveError}
      />

      {/* Non-blocking 5s Undo Toast */}
      {toastMsg && state.canUndo && (
        <div className="undo-toast" role="status" aria-live="polite">
          <span>{toastMsg}</span>
          <button
            className="btn-alert-action"
            onClick={() => {
              bridge.undo();
              setToastMsg(null);
            }}
          >
            Undo (Ctrl+Z)
          </button>
        </div>
      )}

      {/* Scene Save / Overwrite Modal */}
      {editingSnap && (
        <div
          className="popover-backdrop"
          role="dialog"
          aria-modal="true"
          aria-label={`Save scene slot ${editingSnap.slot}`}
          onClick={() => setEditingSnap(null)}
        >
          <div className="popover-card" onClick={(e) => e.stopPropagation()}>
            <h3>Scene Slot {editingSnap.slot}</h3>
            <div style={{ fontSize: 12, color: 'var(--text-secondary)' }}>
              Save the current <strong>{state.routes.length}</strong> active route
              {state.routes.length === 1 ? '' : 's'} into slot {editingSnap.slot}.
            </div>
            <input
              className="text-input"
              aria-label="Scene name"
              value={snapNameDraft}
              onChange={(e) => setSnapNameDraft(e.target.value)}
              onKeyDown={(e) => {
                if (e.key === 'Enter') {
                  bridge.saveSnapshot(
                    editingSnap.slot,
                    snapNameDraft.trim() || `Scene ${editingSnap.slot}`,
                  );
                  setEditingSnap(null);
                }
              }}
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
                    bridge.saveSnapshot(
                      editingSnap.slot,
                      snapNameDraft.trim() || `Scene ${editingSnap.slot}`,
                    );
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

      {/* Settings & Quit Modal */}
      {showSettings && (
        <div
          className="popover-backdrop"
          role="dialog"
          aria-modal="true"
          aria-label="Patch Ribbon settings"
          onClick={() => setShowSettings(false)}
        >
          <div className="popover-card" onClick={(e) => e.stopPropagation()}>
            <div style={{ display: 'flex', alignItems: 'center', gap: 10 }}>
              <div className="brand-mark" style={{ width: 28, height: 28 }} aria-hidden="true">
                <BrandMark size={18} />
              </div>
              <h3>Patch Ribbon Settings</h3>
            </div>

            <label className="setting-row" style={{ cursor: 'pointer' }}>
              <div>
                <div style={{ fontWeight: 600 }}>Restore last workspace on launch</div>
                <div style={{ fontSize: 11, color: 'var(--text-secondary)' }}>
                  Starts with Safe Mute engaged so speakers never blast on boot.
                </div>
              </div>
              <input
                type="checkbox"
                checked={state.restoreOnLaunch}
                onChange={(e) => bridge.setRestoreOnLaunch(e.target.checked)}
              />
            </label>

            <div className="setting-row">
              <div>
                <div style={{ fontWeight: 600 }}>Global Safe Mute Hotkey</div>
                <div className="mono" style={{ fontSize: 11, color: 'var(--text-secondary)' }}>
                  {bridge.isMac() ? 'Control+Option+Shift+M' : 'Ctrl+Alt+Shift+M'}
                </div>
              </div>
              <span
                className="mono"
                style={{
                  fontSize: 11,
                  color: state.globalHotkeyActive ? 'var(--accent)' : 'var(--warn)',
                }}
              >
                {state.globalHotkeyActive ? 'ACTIVE' : 'IN USE BY OS'}
              </span>
            </div>

            <div style={{ fontSize: 11.5, color: 'var(--text-secondary)' }}>
              Closing the window keeps routes running. Reopen Patch Ribbon from the {bridge.isMac() ? 'menu bar' : 'Windows system tray'}.
            </div>

            <div style={{ display: 'flex', justifyContent: 'space-between', gap: 8 }}>
              <button
                className="btn-ghost"
                style={{ borderColor: 'var(--danger-border)', color: 'var(--danger)' }}
                onClick={() => bridge.quitApp()}
              >
                <Power size={13} /> Quit Patch Ribbon
              </button>
              <button className="btn-primary" onClick={() => setShowSettings(false)}>
                Done
              </button>
            </div>
          </div>
        </div>
      )}
    </div>
  );
}
