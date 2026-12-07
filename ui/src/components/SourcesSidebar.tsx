import { useEffect, useState } from 'react';
import { AppWindow, ChevronDown, ChevronRight, Globe, Mic, Plus, Radio, Search } from 'lucide-react';
import { bridge } from '../bridge';
import type { AudioApp, AudioEndpoint, RouteItem } from '../types';

interface SourcesSidebarProps {
  apps: AudioApp[];
  inputs: AudioEndpoint[];
  routes: RouteItem[];
  targetOutput: AudioEndpoint | undefined;
  outputForApp: (app: AudioApp) => AudioEndpoint | undefined;
  onQuickAddApp: (app: AudioApp) => void;
  onQuickAddInput: (input: AudioEndpoint) => void;
  onQuickAddSystem: () => void;
}

export function SourcesSidebar({
  apps,
  inputs,
  routes,
  targetOutput,
  outputForApp,
  onQuickAddApp,
  onQuickAddInput,
  onQuickAddSystem,
}: SourcesSidebarProps) {
  const [query, setQuery] = useState('');
  const [tab, setTab] = useState<'all' | 'apps' | 'inputs'>('all');
  const [showIdle, setShowIdle] = useState(false);
  const [livePeaks, setLivePeaks] = useState<Record<number, number>>({});
  const [, setIconTick] = useState(0);

  useEffect(() => bridge.subscribeIcons(() => setIconTick((t) => t + 1)), []);

  useEffect(() => {
    const id = window.setInterval(() => {
      if (document.hidden) return;
      const next: Record<number, number> = {};
      for (const a of apps) {
        next[a.pid] = bridge.getAppPeak(a.pid);
      }
      setLivePeaks(next);
    }, 200);
    return () => window.clearInterval(id);
  }, [apps]);

  const q = query.trim().toLowerCase();
  const filteredApps = apps.filter(
    (a) =>
      !q ||
      a.name.toLowerCase().includes(q) ||
      a.exe.toLowerCase().includes(q) ||
      a.endpoint.toLowerCase().includes(q),
  );
  const playingApps = filteredApps.filter((a) => a.active);
  const idleApps = filteredApps.filter((a) => !a.active);
  const filteredInputs = inputs.filter((i) => !q || i.name.toLowerCase().includes(q));

  const routedKeys = new Set(
    routes.filter((r) => r.sourceKind === 'app').map((r) => r.sourceIdentityKey || String(r.sourcePid)),
  );
  const routedCaps = new Set(routes.filter((r) => r.sourceKind === 'capture').map((r) => r.sourceEndpointId));
  const systemRouted = routes.some((r) => r.sourceKind === 'system');

  const renderAppRow = (app: AudioApp, isIdle: boolean) => {
    const appOutput = outputForApp(app);
    const pk = livePeaks[app.pid] ?? 0;
    const pct = Math.min(100, Math.round(Math.pow(pk, 0.55) * 100));
    const isRouted = routedKeys.has(app.identityKey) || routedKeys.has(String(app.pid));
    const icon = bridge.getIcon(app.exePath);

    return (
      <div
        key={app.identityKey || app.pid}
        className={`source-item ${isRouted ? 'routed' : ''} ${isIdle ? 'idle-dim' : ''}`}
        draggable
        onDragStart={(e) => {
          e.dataTransfer.setData(
            'application/x-patchribbon-source',
            JSON.stringify({
              sourceKind: 'app',
              sourcePid: app.pid,
              sourceExe: app.exe,
              sourceIdentityKey: app.identityKey,
              sourceName: app.name,
            }),
          );
        }}
        title={`${app.name} (${app.exe} · ${app.streamCount} stream${app.streamCount === 1 ? '' : 's'})\nCurrent ${bridge.isMac() ? 'macOS' : 'Windows'} output: ${app.endpoint}`}
      >
        <div className="source-icon">
          {icon ? <img src={icon} alt="" /> : <AppWindow size={14} />}
        </div>
        <div className="source-info">
          <div className="source-name-row">
            <span className={`vfd-led ${app.active ? 'live' : ''}`} style={{ width: 6, height: 6 }} />
            <span className="source-name">{app.name}</span>
            {app.streamCount > 1 && <span className="tag-count">×{app.streamCount}</span>}
          </div>
          <span className="source-sub">
            {app.muted ? 'Win Muted · ' : ''}
            {app.endpoint}
          </span>
          {app.active && (
            <div className="mini-activity">
              <div className="mini-activity-bar" style={{ transform: `scaleX(${pct / 100})` }} />
            </div>
          )}
        </div>
        <button
          className="btn-route-add"
          aria-label={`Route ${app.name} to ${appOutput?.name ?? 'output'}`}
          title={
            appOutput
              ? `Route ${app.name} → ${appOutput.name}`
              : 'No output device available'
          }
          disabled={!appOutput}
          onClick={() => onQuickAddApp(app)}
        >
          <Plus size={13} />
        </button>
      </div>
    );
  };

  return (
    <aside className="sources-rail" aria-label="Audio Sources">
      <div className="rail-header">
        <div className="rail-title-row">
          <span className="section-kicker">Sources</span>
          <span className="live-pill">
            <Radio size={11} /> LIVE
          </span>
        </div>
        <div className="search-box">
          <Search size={13} />
          <input
            className="search-input"
            aria-label="Filter audio sources"
            placeholder="Filter apps or mics…"
            value={query}
            onChange={(e) => setQuery(e.target.value)}
          />
        </div>
        <div className="filter-tabs" role="tablist" aria-label="Source category filter">
          <button
            role="tab"
            aria-selected={tab === 'all'}
            className={`filter-tab ${tab === 'all' ? 'active' : ''}`}
            onClick={() => setTab('all')}
          >
            All ({apps.length + inputs.length + 1})
          </button>
          <button
            role="tab"
            aria-selected={tab === 'apps'}
            className={`filter-tab ${tab === 'apps' ? 'active' : ''}`}
            onClick={() => setTab('apps')}
          >
            Apps ({apps.length})
          </button>
          <button
            role="tab"
            aria-selected={tab === 'inputs'}
            className={`filter-tab ${tab === 'inputs' ? 'active' : ''}`}
            onClick={() => setTab('inputs')}
          >
            Inputs ({inputs.length})
          </button>
        </div>
      </div>

      <div className="rail-list">
        {/* Built-in Whole-System Audio Capture */}
        {(tab === 'all' || tab === 'apps') && (!q || 'system audio all apps'.includes(q)) && (
          <div className="rail-group">
            <div className="rail-group-hdr">
              <span className="section-kicker">System</span>
            </div>
            <div
              className={`source-item ${systemRouted ? 'routed' : ''}`}
              draggable
              onDragStart={(e) => {
                e.dataTransfer.setData(
                  'application/x-patchribbon-source',
                  JSON.stringify({ sourceKind: 'system', sourceName: 'System Audio (All Apps)' }),
                );
              }}
              title={`Captures ${bridge.isMac() ? 'macOS' : 'Windows'} desktop audio except Patch Ribbon (starts muted to prevent feedback)`}
            >
              <div className="source-icon">
                <Globe size={14} />
              </div>
              <div className="source-info">
                <div className="source-name-row">
                  <span className="source-name">System Audio (All Apps)</span>
                </div>
                <span className="source-sub">Excludes Patch Ribbon · Starts muted</span>
              </div>
              <button
                className="btn-route-add"
                aria-label="Route System Audio (starts muted)"
                title={
                  targetOutput
                    ? `Route System Audio → ${targetOutput.name} (starts muted)`
                    : 'No output device available'
                }
                disabled={!targetOutput}
                onClick={onQuickAddSystem}
              >
                <Plus size={13} />
              </button>
            </div>
          </div>
        )}

        {/* Playing Applications */}
        {(tab === 'all' || tab === 'apps') && (
          <div className="rail-group">
            <div className="rail-group-hdr">
              <span className="section-kicker">Playing Apps</span>
              <span className="mono" style={{ fontSize: 10.5, color: 'var(--text-muted)' }}>
                {playingApps.length}
              </span>
            </div>
            {playingApps.length === 0 ? (
              <div style={{ padding: '6px 5px', fontSize: 11.5, color: 'var(--text-muted)' }}>
                {q ? 'No playing apps match your filter.' : 'Play audio in any app to see it live here.'}
              </div>
            ) : (
              playingApps.map((app) => renderAppRow(app, false))
            )}

            {/* Collapsible Idle Apps */}
            {idleApps.length > 0 && (
              <>
                <button
                  className="disclosure-btn"
                  aria-expanded={showIdle || Boolean(q)}
                  onClick={() => setShowIdle((v) => !v)}
                >
                  <span className="section-kicker" style={{ display: 'inline-flex', alignItems: 'center', gap: 4 }}>
                    {showIdle || q ? <ChevronDown size={12} /> : <ChevronRight size={12} />}
                    Idle Apps
                  </span>
                  <span className="mono" style={{ fontSize: 10.5 }}>
                    {idleApps.length}
                  </span>
                </button>
                {(showIdle || Boolean(q)) && idleApps.map((app) => renderAppRow(app, true))}
              </>
            )}
          </div>
        )}

        {/* Hardware Inputs / Microphones */}
        {(tab === 'all' || tab === 'inputs') && (
          <div className="rail-group">
            <div className="rail-group-hdr">
              <span className="section-kicker">Mics &amp; Hardware Inputs</span>
              <span className="mono" style={{ fontSize: 10.5, color: 'var(--text-muted)' }}>
                {filteredInputs.length}
              </span>
            </div>
            {filteredInputs.length === 0 ? (
              <div style={{ padding: '6px 5px', fontSize: 11.5, color: 'var(--text-muted)' }}>
                No active {bridge.isMac() ? 'macOS' : 'Windows'} capture devices found.
              </div>
            ) : (
              filteredInputs.map((inp) => {
                const isRouted = routedCaps.has(inp.id);
                return (
                  <div
                    key={inp.id}
                    className={`source-item ${isRouted ? 'routed' : ''}`}
                    draggable
                    onDragStart={(e) => {
                      e.dataTransfer.setData(
                        'application/x-patchribbon-source',
                        JSON.stringify({
                          sourceKind: 'capture',
                          sourceEndpointId: inp.id,
                          sourceName: inp.name,
                        }),
                      );
                    }}
                    title={`${inp.name}\n${inp.channels}ch · ${inp.sampleRate} Hz (starts muted to prevent feedback)`}
                  >
                    <div className="source-icon">
                      <Mic size={14} />
                    </div>
                    <div className="source-info">
                      <div className="source-name-row">
                        <span className="source-name">{inp.name}</span>
                        {inp.isVirtual && <span className="tag-virtual">VIRTUAL</span>}
                      </div>
                      <span className="source-sub mono">
                        {inp.channels}ch · {(inp.sampleRate / 1000).toFixed(1)}k
                        {inp.isDefault ? ' · Default' : ''}
                      </span>
                    </div>
                    <button
                      className="btn-route-add"
                      aria-label={`Route ${inp.name} (starts muted)`}
                      title={
                        targetOutput
                          ? `Route ${inp.name} → ${targetOutput.name} (starts muted to prevent feedback)`
                          : 'No output device available'
                      }
                      disabled={!targetOutput}
                      onClick={() => onQuickAddInput(inp)}
                    >
                      <Plus size={13} />
                    </button>
                  </div>
                );
              })
            )}
          </div>
        )}
      </div>
    </aside>
  );
}
