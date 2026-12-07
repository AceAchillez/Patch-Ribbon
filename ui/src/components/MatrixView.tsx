import { useState } from 'react';
import { AppWindow, Layers, Mic, SlidersHorizontal } from 'lucide-react';
import { bridge } from '../bridge';
import type { AudioApp, AudioEndpoint, RouteItem } from '../types';

interface MatrixViewProps {
  apps: AudioApp[];
  inputs: AudioEndpoint[];
  outputs: AudioEndpoint[];
  routes: RouteItem[];
  onSelectRoute: (id: string) => void;
}

interface MatrixColumn {
  key: string;
  endpoint: AudioEndpoint;
  label: string;
  sub: string;
  chL: number;
  chR: number;
}

export function MatrixView({
  apps,
  inputs,
  outputs,
  routes,
  onSelectRoute,
}: MatrixViewProps) {
  const [expandMultichannel, setExpandMultichannel] = useState(false);
  const [inspectRouteId, setInspectRouteId] = useState<string | null>(null);

  // Build destination columns (stereo pairs by default, or expanded pairs for multichannel interfaces)
  const columns: MatrixColumn[] = [];
  for (const out of outputs) {
    if (expandMultichannel && out.channels > 2) {
      const pairs = Math.min(8, Math.ceil(out.channels / 2));
      for (let p = 0; p < pairs; p++) {
        const chL = p * 2;
        const chR = Math.min(out.channels - 1, p * 2 + 1);
        columns.push({
          key: `${out.id}:${chL}-${chR}`,
          endpoint: out,
          label: out.name,
          sub: `Ch ${chL + 1}–${chR + 1} · ${(out.sampleRate / 1000).toFixed(1)}k`,
          chL,
          chR,
        });
      }
    } else {
      columns.push({
        key: `${out.id}:0-1`,
        endpoint: out,
        label: out.name,
        sub: `${out.channels}ch · ${(out.sampleRate / 1000).toFixed(1)}k`,
        chL: 0,
        chR: 1,
      });
    }
  }

  type SourceRow =
    | { key: string; kind: 'app'; app: AudioApp }
    | { key: string; kind: 'capture'; input: AudioEndpoint };

  const rows: SourceRow[] = [
    ...apps.map((app) => ({ key: `app:${app.pid}`, kind: 'app' as const, app })),
    ...inputs.map((input) => ({ key: `cap:${input.id}`, kind: 'capture' as const, input })),
  ];

  const findRoute = (row: SourceRow, col: MatrixColumn): RouteItem | undefined =>
    routes.find((r) => {
      const matchSrc =
        row.kind === 'app'
          ? r.sourceKind === 'app' && r.sourcePid === row.app.pid
          : r.sourceKind === 'capture' && r.sourceEndpointId === row.input.id;
      return (
        matchSrc &&
        r.destEndpointId === col.endpoint.id &&
        r.destChL === col.chL &&
        r.destChR === col.chR
      );
    });

  const toggleCrosspoint = (row: SourceRow, col: MatrixColumn) => {
    const existing = findRoute(row, col);
    if (existing) {
      bridge.removeRoute(existing.id);
      if (inspectRouteId === existing.id) setInspectRouteId(null);
      return;
    }
    if (row.kind === 'app') {
      bridge.addRoute({
        sourceKind: 'app',
        sourcePid: row.app.pid,
        sourceExe: row.app.exe,
        sourceName: row.app.name,
        destEndpointId: col.endpoint.id,
        destName: col.endpoint.name,
        destChL: col.chL,
        destChR: col.chR,
      });
    } else {
      bridge.addRoute({
        sourceKind: 'capture',
        sourceEndpointId: row.input.id,
        sourceName: row.input.name,
        destEndpointId: col.endpoint.id,
        destName: col.endpoint.name,
        destChL: col.chL,
        destChR: col.chR,
      });
    }
  };

  const inspected = routes.find((r) => r.id === inspectRouteId) ?? null;

  return (
    <div className="workspace-scroll">
      <div className="matrix-toolbar">
        <div>
          <div style={{ fontWeight: 700, fontSize: 14 }}>Channel Routing Matrix</div>
          <div style={{ fontSize: 11.5, color: 'var(--text-muted)' }}>
            Left-click any crosspoint jack to patch or unpatch · Right-click an active jack to trim gain, mute, or swap L/R.
          </div>
        </div>
        <div style={{ display: 'flex', gap: 8, alignItems: 'center' }}>
          <button
            className={`btn-ghost ${expandMultichannel ? 'accent-on' : ''}`}
            style={
              expandMultichannel
                ? { borderColor: 'var(--accent)', color: 'var(--accent)', background: 'var(--accent-dim)' }
                : undefined
            }
            onClick={() => setExpandMultichannel((v) => !v)}
          >
            <Layers size={13} /> {expandMultichannel ? 'Multichannel Expanded' : 'Expand Multichannel'}
          </button>
          {routes.length > 0 && (
            <button className="btn-ghost" onClick={() => bridge.clearAllRoutes()}>
              Clear Matrix
            </button>
          )}
        </div>
      </div>

      <div className="matrix-wrap">
        <table className="matrix-table">
          <thead>
            <tr>
              <th className="matrix-corner">
                <span className="section-kicker">Sources ↓ &nbsp;/&nbsp; Outputs →</span>
              </th>
              {columns.map((col) => (
                <th key={col.key} className="matrix-col-hdr" title={col.endpoint.name}>
                  <div className="matrix-col-name">{col.label}</div>
                  <div className="matrix-col-sub">{col.sub}</div>
                </th>
              ))}
            </tr>
          </thead>
          <tbody>
            {rows.length === 0 ? (
              <tr>
                <td
                  colSpan={Math.max(2, columns.length + 1)}
                  style={{ padding: 32, textAlign: 'center', color: 'var(--text-muted)' }}
                >
                  Start playback in an app or connect a microphone to populate the matrix.
                </td>
              </tr>
            ) : (
              rows.map((row) => (
                <tr key={row.key}>
                  <td className="matrix-row-hdr">
                    <div className="matrix-row-inner">
                      <div className="source-icon" style={{ width: 24, height: 24 }}>
                        {row.kind === 'capture' ? (
                          <Mic size={13} />
                        ) : row.app.icon ? (
                          <img src={row.app.icon} alt="" style={{ width: 16, height: 16 }} />
                        ) : (
                          <AppWindow size={13} />
                        )}
                      </div>
                      <div style={{ minWidth: 0, flex: 1 }}>
                        <div className="source-name" style={{ fontSize: 12 }}>
                          {row.kind === 'app' ? row.app.name : row.input.name}
                        </div>
                        <div className="source-sub mono" style={{ fontSize: 9.5 }}>
                          {row.kind === 'app'
                            ? `APP · PID ${row.app.pid}`
                            : `INPUT · ${row.input.channels}ch`}
                        </div>
                      </div>
                    </div>
                  </td>
                  {columns.map((col) => {
                    const activeRoute = findRoute(row, col);
                    return (
                      <td
                        key={col.key}
                        className="matrix-cell"
                        onClick={() => toggleCrosspoint(row, col)}
                        onContextMenu={(e) => {
                          e.preventDefault();
                          if (activeRoute) {
                            onSelectRoute(activeRoute.id);
                            setInspectRouteId(activeRoute.id);
                          }
                        }}
                      >
                        <button
                          className={`jack-btn ${
                            activeRoute
                              ? activeRoute.muted
                                ? 'muted'
                                : 'active'
                              : ''
                          }`}
                          title={
                            activeRoute
                              ? `${activeRoute.sourceName} → ${col.label} (${activeRoute.gainDb.toFixed(1)} dB)\nClick to unpatch · Right-click to inspect`
                              : `Patch to ${col.label} (${col.sub})`
                          }
                        >
                          <span className="jack-core" />
                          {activeRoute && Math.abs(activeRoute.gainDb) >= 0.5 && (
                            <span className="jack-gain-tag">
                              {activeRoute.gainDb > 0 ? '+' : ''}
                              {Math.round(activeRoute.gainDb)}
                            </span>
                          )}
                        </button>
                      </td>
                    );
                  })}
                </tr>
              ))
            )}
          </tbody>
        </table>
      </div>

      {/* Crosspoint Quick Inspector Modal */}
      {inspected && (
        <div className="popover-backdrop" onClick={() => setInspectRouteId(null)}>
          <div className="popover-card" onClick={(e) => e.stopPropagation()}>
            <div style={{ display: 'flex', alignItems: 'center', gap: 8 }}>
              <SlidersHorizontal size={15} style={{ color: 'var(--accent)' }} />
              <h3>Crosspoint Trim</h3>
            </div>
            <div style={{ fontSize: 12, color: 'var(--text-secondary)' }}>
              <strong>{inspected.sourceName}</strong> → <strong>{inspected.destName}</strong>{' '}
              <span className="mono">
                (Ch {inspected.destChL + 1}/{inspected.destChR + 1})
              </span>
            </div>
            <div className="fader-group">
              <input
                type="range"
                className="gain-slider"
                min={-60}
                max={12}
                step={0.5}
                value={inspected.gainDb}
                onChange={(e) =>
                  bridge.updateRoute(inspected.id, { gainDb: Number(e.target.value) })
                }
              />
              <span className="gain-readout" onClick={() => bridge.updateRoute(inspected.id, { gainDb: 0 })}>
                {inspected.gainDb.toFixed(1)} dB
              </span>
            </div>
            <div className="tactile-group" style={{ justifyContent: 'space-between' }}>
              <div style={{ display: 'flex', gap: 5 }}>
                <button
                  className={`hw-btn ${inspected.muted ? 'mute-on' : ''}`}
                  onClick={() => bridge.updateRoute(inspected.id, { muted: !inspected.muted })}
                >
                  MUTE
                </button>
                <button
                  className={`hw-btn ${inspected.solo ? 'solo-on' : ''}`}
                  onClick={() => bridge.updateRoute(inspected.id, { solo: !inspected.solo })}
                >
                  SOLO
                </button>
                <button
                  className={`hw-btn ${inspected.swapLR ? 'accent-on' : ''}`}
                  onClick={() => bridge.updateRoute(inspected.id, { swapLR: !inspected.swapLR })}
                >
                  L↔R
                </button>
                <button
                  className={`hw-btn ${inspected.mono ? 'accent-on' : ''}`}
                  onClick={() => bridge.updateRoute(inspected.id, { mono: !inspected.mono })}
                >
                  MONO
                </button>
              </div>
              <button
                className="btn-ghost"
                onClick={() => {
                  bridge.removeRoute(inspected.id);
                  setInspectRouteId(null);
                }}
              >
                Unpatch
              </button>
            </div>
          </div>
        </div>
      )}
    </div>
  );
}
