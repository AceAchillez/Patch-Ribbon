import { useEffect, useMemo, useState } from 'react';
import { AppWindow, Globe, Layers, Mic, SlidersHorizontal } from 'lucide-react';
import { bridge } from '../bridge';
import { inputPairs } from '../macRouting';
import type { AudioApp, AudioEndpoint, InputChannelMode, RouteItem } from '../types';

interface MatrixViewProps {
  apps: AudioApp[];
  inputs: AudioEndpoint[];
  outputs: AudioEndpoint[];
  routes: RouteItem[];
  selectedRouteId: string | null;
  onSelectRoute: (id: string) => void;
  onTriggerUndoToast: (msg: string) => void;
}

interface MatrixColumn {
  key: string;
  endpointId: string;
  endpointName: string;
  offline: boolean;
  channels: number;
  sampleRate: number;
  pairLabel: string;
  chL: number;
  chR: number;
}

interface DeviceGroup {
  id: string;
  name: string;
  offline: boolean;
  cols: MatrixColumn[];
}

interface SourceRow {
  key: string;
  kind: 'app' | 'capture' | 'system';
  name: string;
  sub: string;
  offline: boolean;
  icon: string;
  app?: AudioApp;
  input?: AudioEndpoint;
  offlineRoute?: RouteItem;
}

export function MatrixView({
  apps,
  inputs,
  outputs,
  routes,
  selectedRouteId,
  onSelectRoute,
  onTriggerUndoToast,
}: MatrixViewProps) {
  const [expandMultichannel, setExpandMultichannel] = useState(false);
  const [hoverRow, setHoverRow] = useState<string | null>(null);
  const [hoverCol, setHoverCol] = useState<string | null>(null);
  const [, setIconTick] = useState(0);

  useEffect(() => bridge.subscribeIcons(() => setIconTick((t) => t + 1)), []);

  // Build destination device groups — RETAIN offline routed outputs so they never vanish!
  const deviceGroups = useMemo<DeviceGroup[]>(() => {
    const knownIds = new Set(outputs.map((o) => o.id));
    const allEndpoints: Array<{ ep: AudioEndpoint; offline: boolean }> = outputs.map((ep) => ({
      ep,
      offline: false,
    }));
    for (const r of routes) {
      if (!knownIds.has(r.destEndpointId)) {
        knownIds.add(r.destEndpointId);
        allEndpoints.push({
          offline: true,
          ep: {
            id: r.destEndpointId,
            name: r.destName || 'Offline Output',
            channels: Math.max(2, r.destChR + 1),
            sampleRate: r.sampleRate || 48000,
            isDefault: false,
            isVirtual: false,
          },
        });
      }
    }

    return allEndpoints.map(({ ep, offline }) => {
      const cols: MatrixColumn[] = [];
      if (expandMultichannel && ep.channels > 2) {
        const pairCount = Math.ceil(ep.channels / 2);
        for (let p = 0; p < pairCount; p++) {
          const chL = p * 2;
          const chR = chL + 1 < ep.channels ? chL + 1 : chL; // Clean mono column for odd channel counts
          cols.push({
            key: `${ep.id}:${chL}-${chR}`,
            endpointId: ep.id,
            endpointName: ep.name,
            offline,
            channels: ep.channels,
            sampleRate: ep.sampleRate,
            pairLabel: chL === chR ? `Ch ${chL + 1} (M)` : `Ch ${chL + 1}–${chR + 1}`,
            chL,
            chR,
          });
        }
      } else {
        cols.push({
          key: `${ep.id}:0-1`,
          endpointId: ep.id,
          endpointName: ep.name,
          offline,
          channels: ep.channels,
          sampleRate: ep.sampleRate,
          pairLabel: offline
            ? 'Offline'
            : `${ep.channels}ch · ${(ep.sampleRate / 1000).toFixed(1)}k`,
          chL: 0,
          chR: ep.channels === 1 ? 0 : 1,
        });
      }
      return { id: ep.id, name: ep.name, offline, cols };
    });
  }, [outputs, routes, expandMultichannel]);

  const flatCols = useMemo(() => deviceGroups.flatMap((g) => g.cols), [deviceGroups]);

  // Build source rows — RETAIN offline / waiting routed apps & inputs so they stay inspectable & unpatchable!
  const rows = useMemo<SourceRow[]>(() => {
    const list: SourceRow[] = [
      {
        key: 'sys:all',
        kind: 'system',
        name: 'System Audio (All Apps)',
        sub: 'SYSTEM LOOPBACK',
        offline: false,
        icon: '',
      },
      ...apps.map((app) => ({
        key: `app:${app.identityKey || app.pid}`,
        kind: 'app' as const,
        name: app.name,
        sub: app.active ? 'APP · PLAYING' : 'APP · IDLE',
        offline: false,
        icon: bridge.getIcon(app.exePath),
        app,
      })),
      ...inputs.map((input) => ({
        key: `cap:${input.id}`,
        kind: 'capture' as const,
        name: input.name,
        sub: `INPUT · ${input.channels}ch`,
        offline: false,
        icon: '',
        input,
      })),
    ];

    const presentKeys = new Set(list.map((r) => r.key));
    for (const r of routes) {
      const k =
        r.sourceKind === 'system'
          ? 'sys:all'
          : r.sourceKind === 'capture'
            ? `cap:${r.sourceEndpointId}`
            : `app:${r.sourceIdentityKey || r.sourcePid}`;
      if (!presentKeys.has(k)) {
        presentKeys.add(k);
        list.push({
          key: k,
          kind: r.sourceKind,
          name: r.sourceName || r.sourceExe || 'Offline Source',
          sub: r.sourceKind === 'app' ? 'WAITING FOR APP' : 'INPUT OFFLINE',
          offline: true,
          icon: '',
          offlineRoute: r,
        });
      }
    }
    return list;
  }, [apps, inputs, routes]);

  const matchingRoutes = (row: SourceRow, col: MatrixColumn): RouteItem[] =>
    routes.filter((r) => {
      const matchSrc =
        row.kind === 'system'
          ? r.sourceKind === 'system'
          : row.kind === 'app'
            ? r.sourceKind === 'app' &&
              ((row.app &&
                ((r.sourceIdentityKey && r.sourceIdentityKey === row.app.identityKey) ||
                  r.sourcePid === row.app.pid)) ||
                (row.offlineRoute && r.id === row.offlineRoute.id))
            : r.sourceKind === 'capture' &&
              r.sourceEndpointId === (row.input?.id ?? row.offlineRoute?.sourceEndpointId);
      if (!matchSrc || r.destEndpointId !== col.endpointId) return false;
      if (!expandMultichannel) return true; // Aggregate all pairs on collapsed device
      return r.destChL === col.chL && r.destChR === col.chR;
    });

  const handleCellClick = (row: SourceRow, col: MatrixColumn) => {
    const matches = matchingRoutes(row, col);
    if (matches.length > 0) {
      // Select into docked inspector instead of silently deleting on first click if multiple/offline
      if (selectedRouteId === matches[0].id && matches.length === 1) {
        bridge.removeRoute(matches[0].id);
        onTriggerUndoToast(`Unpatched ${matches[0].sourceName} → ${col.endpointName}`);
      } else {
        onSelectRoute(matches[0].id);
      }
      return;
    }
    if (row.offline || col.offline) return;

    if (row.kind === 'system') {
      bridge.addRoute({
        sourceKind: 'system',
        sourceName: 'System Audio (All Apps)',
        destEndpointId: col.endpointId,
        destName: col.endpointName,
        destChL: col.chL,
        destChR: col.chR,
      });
    } else if (row.kind === 'app' && row.app) {
      bridge.addRoute({
        sourceKind: 'app',
        sourcePid: row.app.pid,
        sourceExe: row.app.exe,
        sourceIdentityKey: row.app.identityKey,
        sourceName: row.app.name,
        destEndpointId: col.endpointId,
        destName: col.endpointName,
        destChL: col.chL,
        destChR: col.chR,
      });
    } else if (row.kind === 'capture' && row.input) {
      bridge.addRoute({
        sourceKind: 'capture',
        sourceEndpointId: row.input.id,
        sourceName: row.input.name,
        destEndpointId: col.endpointId,
        destName: col.endpointName,
        destChL: col.chL,
        destChR: col.chR,
      });
    }
  };

  const inspected = routes.find((r) => r.id === selectedRouteId) ?? routes[0] ?? null;

  return (
    <div className="workspace-scroll" role="tabpanel" aria-label="Channel routing matrix view">
      <div className="matrix-toolbar">
        <div>
          <div style={{ fontWeight: 700, fontSize: 14 }}>Channel Routing Matrix</div>
          <div style={{ fontSize: 12, color: 'var(--text-secondary)' }}>
            Click an empty jack to patch · Click an active jack to inspect (click again to unpatch,{' '}
            <code>Ctrl+Z</code> to undo).
          </div>
        </div>
        <div style={{ display: 'flex', gap: 8, alignItems: 'center' }}>
          <button
            className="btn-ghost"
            aria-pressed={expandMultichannel}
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
            <button
              className="btn-ghost"
              onClick={() => {
                bridge.clearAllRoutes();
                onTriggerUndoToast('Cleared matrix');
              }}
            >
              Clear Matrix
            </button>
          )}
        </div>
      </div>

      <div className="matrix-layout">
        <div className="matrix-main">
          <div className="matrix-wrap">
            <table className="matrix-table" role="grid" aria-label="Audio routing crosspoint matrix">
              <thead>
                {expandMultichannel ? (
                  <>
                    <tr>
                      <th className="matrix-corner" rowSpan={2}>
                        <span className="section-kicker">Sources ↓ / Outputs →</span>
                      </th>
                      {deviceGroups.map((g) => (
                        <th
                          key={g.id}
                          colSpan={g.cols.length}
                          className="matrix-group-hdr"
                          title={g.name}
                        >
                          {g.name}
                          {g.offline ? ' (Offline)' : ''}
                        </th>
                      ))}
                    </tr>
                    <tr>
                      {flatCols.map((col) => (
                        <th key={col.key} className="matrix-col-hdr">
                          <div className="matrix-col-sub">{col.pairLabel}</div>
                        </th>
                      ))}
                    </tr>
                  </>
                ) : (
                  <tr>
                    <th className="matrix-corner">
                      <span className="section-kicker">Sources ↓ / Outputs →</span>
                    </th>
                    {flatCols.map((col) => (
                      <th
                        key={col.key}
                        className="matrix-col-hdr single-row"
                        title={col.endpointName}
                      >
                        <div className="matrix-col-name">{col.endpointName}</div>
                        <div className="matrix-col-sub">{col.pairLabel}</div>
                      </th>
                    ))}
                  </tr>
                )}
              </thead>
              <tbody>
                {rows.map((row) => (
                  <tr key={row.key}>
                    <td className={`matrix-row-hdr ${row.offline ? 'offline-row' : ''}`}>
                      <div className="matrix-row-inner">
                        <div className="source-icon" style={{ width: 22, height: 22 }}>
                          {row.kind === 'capture' ? (
                            <Mic size={12} />
                          ) : row.kind === 'system' ? (
                            <Globe size={12} />
                          ) : row.icon ? (
                            <img src={row.icon} alt="" style={{ width: 15, height: 15 }} />
                          ) : (
                            <AppWindow size={12} />
                          )}
                        </div>
                        <div style={{ minWidth: 0, flex: 1 }}>
                          <div className="source-name" style={{ fontSize: 12 }}>
                            {row.name}
                          </div>
                          <div className="source-sub mono" style={{ fontSize: 10 }}>
                            {row.sub}
                          </div>
                        </div>
                      </div>
                    </td>
                    {flatCols.map((col) => {
                      const matches = matchingRoutes(row, col);
                      const primary = matches[0];
                      const isCross = hoverRow === row.key || hoverCol === col.key;
                      let stateCls = '';
                      if (primary) {
                        if (primary.state === 'error') stateCls = 'fault';
                        else if (
                          primary.state === 'waiting_app' ||
                          primary.state === 'waiting_output' ||
                          primary.state === 'channel_unavailable' ||
                          primary.state === 'retrying'
                        )
                          stateCls = 'warn';
                        else if (primary.state === 'muted' || primary.state === 'solo_suppressed')
                          stateCls = 'muted';
                        else stateCls = 'active';
                      }
                      const isSelected = Boolean(primary && primary.id === selectedRouteId);

                      return (
                        <td
                          key={col.key}
                          className={`matrix-cell ${isCross ? 'crosshair' : ''}`}
                          onMouseEnter={() => {
                            setHoverRow(row.key);
                            setHoverCol(col.key);
                          }}
                          onMouseLeave={() => {
                            setHoverRow(null);
                            setHoverCol(null);
                          }}
                        >
                          <button
                            className={`jack-btn ${stateCls} ${isSelected ? 'selected-jack' : ''}`}
                            aria-pressed={Boolean(primary)}
                            aria-label={
                              primary
                                ? `${row.name} patched to ${col.endpointName} ${col.pairLabel}, ${primary.state}, ${primary.gainDb.toFixed(1)} dB`
                                : `Patch ${row.name} to ${col.endpointName} ${col.pairLabel}`
                            }
                            title={
                              primary
                                ? `${row.name} → ${col.endpointName} (${primary.state}, ${primary.gainDb.toFixed(1)} dB)\nClick to inspect; click again while selected to unpatch`
                                : `Patch ${row.name} → ${col.endpointName} (${col.pairLabel})`
                            }
                            onClick={() => handleCellClick(row, col)}
                          >
                            <span className="jack-core" />
                            {matches.length > 1 && (
                              <span className="jack-badge">{matches.length}</span>
                            )}
                          </button>
                        </td>
                      );
                    })}
                  </tr>
                ))}
              </tbody>
            </table>
          </div>
        </div>

        {/* Docked Non-Blocking Crosspoint Inspector */}
        <aside className="matrix-inspector" aria-label="Crosspoint Inspector">
          <div style={{ display: 'flex', alignItems: 'center', gap: 7 }}>
            <SlidersHorizontal size={14} style={{ color: 'var(--accent)' }} />
            <span className="section-kicker" style={{ color: 'var(--text-primary)' }}>
              Crosspoint Inspector
            </span>
          </div>

          {!inspected ? (
            <p style={{ fontSize: 12, color: 'var(--text-secondary)' }}>
              Select any lit jack in the matrix to trim gain, mute, solo, swap channels, or unpatch
              without leaving the grid.
            </p>
          ) : (
            <>
              <div style={{ fontSize: 12.5, lineHeight: 1.45 }}>
                <div style={{ fontWeight: 700 }}>{inspected.sourceName}</div>
                <div style={{ color: 'var(--text-secondary)' }}>
                  → {inspected.destName}{' '}
                  <span className="mono">
                    (Ch {inspected.destChL + 1}
                    {inspected.destChL === inspected.destChR ? '' : `/${inspected.destChR + 1}`})
                  </span>
                </div>
                <div className="mono" style={{ fontSize: 11, color: 'var(--accent)', marginTop: 3 }}>
                  {inspected.state.toUpperCase()} · {inspected.reason}
                </div>
              </div>

              <div className="fader-group" style={{ minWidth: 0 }}>
                <input
                  type="range"
                  className="gain-slider"
                  aria-label="Crosspoint gain in dB"
                  min={-60}
                  max={12}
                  step={0.5}
                  value={inspected.gainDb}
                  onChange={(e) =>
                    bridge.updateRoute(inspected.id, { gainDb: Number(e.target.value) })
                  }
                />
                <button
                  className="gain-readout"
                  onClick={() => bridge.updateRoute(inspected.id, { gainDb: 0 })}
                >
                  {inspected.gainDb.toFixed(1)} dB
                </button>
              </div>

              {bridge.isMac() && inspected.sourceKind === 'capture' && (
                <select className="select-compact" aria-label="Source channel pair"
                  value={`${inspected.srcChL}-${inspected.srcChR}`}
                  onChange={(e) => {
                    const [srcChL, srcChR] = e.target.value.split('-').map(Number);
                    bridge.updateRoute(inspected.id, { srcChL, srcChR });
                  }}>
                  {inputPairs(inputs.find((i) => i.id === inspected.sourceEndpointId), inspected).map(({ left, right }) => (
                    <option key={`${left}-${right}`} value={`${left}-${right}`}>
                      {left === right ? `Input ${left + 1}` : `Input ${left + 1}–${right + 1}`}
                    </option>
                  ))}
                </select>
              )}
              {inspected.sourceKind === 'capture' && (
                <select
                  className="select-compact"
                  aria-label="Capture input channel mode"
                  value={inspected.inputMode}
                  onChange={(e) =>
                    bridge.updateRoute(inspected.id, {
                      inputMode: e.target.value as InputChannelMode,
                    })
                  }
                >
                  <option value="stereo">Stereo pair</option>
                  <option value="mono_l">Left channel mono</option>
                  <option value="mono_r">Right channel mono</option>
                </select>
              )}

              <div className="tactile-group">
                <button
                  className={`hw-btn ${inspected.muted ? 'mute-on' : ''}`}
                  aria-pressed={inspected.muted}
                  onClick={() => bridge.updateRoute(inspected.id, { muted: !inspected.muted })}
                >
                  MUTE
                </button>
                <button
                  className={`hw-btn ${inspected.solo ? 'solo-on' : ''}`}
                  aria-pressed={inspected.solo}
                  onClick={() => bridge.updateRoute(inspected.id, { solo: !inspected.solo })}
                >
                  SOLO
                </button>
                <button
                  className={`hw-btn ${inspected.swapLR ? 'accent-on' : ''}`}
                  aria-pressed={inspected.swapLR}
                  onClick={() => bridge.updateRoute(inspected.id, { swapLR: !inspected.swapLR })}
                >
                  L↔R
                </button>
                <button
                  className={`hw-btn ${inspected.mono ? 'accent-on' : ''}`}
                  aria-pressed={inspected.mono}
                  onClick={() => bridge.updateRoute(inspected.id, { mono: !inspected.mono })}
                >
                  MONO
                </button>
              </div>

              <button
                className="btn-ghost"
                style={{ justifyContent: 'center' }}
                onClick={() => {
                  bridge.removeRoute(inspected.id);
                  onTriggerUndoToast(`Unpatched ${inspected.sourceName}`);
                }}
              >
                Unpatch Route
              </button>
            </>
          )}
        </aside>
      </div>
    </div>
  );
}
