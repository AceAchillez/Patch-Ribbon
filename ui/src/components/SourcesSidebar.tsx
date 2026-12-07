import { useEffect, useState } from 'react';
import { AppWindow, Mic, Plus, Radio, Search } from 'lucide-react';
import { bridge } from '../bridge';
import type { AudioApp, AudioEndpoint, RouteItem } from '../types';

interface SourcesSidebarProps {
  apps: AudioApp[];
  inputs: AudioEndpoint[];
  routes: RouteItem[];
  defaultOutput: AudioEndpoint | undefined;
  onQuickAddApp: (app: AudioApp) => void;
  onQuickAddInput: (input: AudioEndpoint) => void;
}

export function SourcesSidebar({
  apps,
  inputs,
  routes,
  defaultOutput,
  onQuickAddApp,
  onQuickAddInput,
}: SourcesSidebarProps) {
  const [query, setQuery] = useState('');
  const [tab, setTab] = useState<'all' | 'apps' | 'inputs'>('all');
  const [livePeaks, setLivePeaks] = useState<Record<number, number>>({});

  // Light 8 Hz refresh strictly for the small pre-route app activity bars
  useEffect(() => {
    const id = window.setInterval(() => {
      const next: Record<number, number> = {};
      for (const a of apps) {
        next[a.pid] = bridge.getAppPeak(a.pid) || a.peak;
      }
      setLivePeaks(next);
    }, 120);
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
  const filteredInputs = inputs.filter((i) => !q || i.name.toLowerCase().includes(q));

  const routedPids = new Set(routes.filter((r) => r.sourceKind === 'app').map((r) => r.sourcePid));
  const routedCaps = new Set(routes.filter((r) => r.sourceKind === 'capture').map((r) => r.sourceEndpointId));

  return (
    <aside className="sources-rail">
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
            placeholder="Filter apps or mics…"
            value={query}
            onChange={(e) => setQuery(e.target.value)}
          />
        </div>
        <div className="filter-tabs">
          <button
            className={`filter-tab ${tab === 'all' ? 'active' : ''}`}
            onClick={() => setTab('all')}
          >
            All ({apps.length + inputs.length})
          </button>
          <button
            className={`filter-tab ${tab === 'apps' ? 'active' : ''}`}
            onClick={() => setTab('apps')}
          >
            Apps ({apps.length})
          </button>
          <button
            className={`filter-tab ${tab === 'inputs' ? 'active' : ''}`}
            onClick={() => setTab('inputs')}
          >
            Inputs ({inputs.length})
          </button>
        </div>
      </div>

      <div className="rail-list">
        {(tab === 'all' || tab === 'apps') && (
          <div className="rail-group">
            <div className="rail-group-hdr">
              <span className="section-kicker">Applications</span>
              <span className="mono" style={{ fontSize: 10, color: 'var(--text-muted)' }}>
                {filteredApps.length}
              </span>
            </div>
            {filteredApps.length === 0 ? (
              <div style={{ padding: '10px 6px', fontSize: 11.5, color: 'var(--text-muted)' }}>
                Play audio in any app to see it appear live here.
              </div>
            ) : (
              filteredApps.map((app) => {
                const pk = livePeaks[app.pid] ?? app.peak;
                const pct = Math.min(100, Math.round(Math.pow(pk, 0.55) * 100));
                const isRouted = routedPids.has(app.pid);
                return (
                  <div
                    key={app.pid}
                    className={`source-item ${isRouted ? 'routed' : ''}`}
                    draggable
                    onDragStart={(e) => {
                      e.dataTransfer.setData(
                        'application/x-patchribbon-source',
                        JSON.stringify({
                          sourceKind: 'app',
                          sourcePid: app.pid,
                          sourceExe: app.exe,
                          sourceName: app.name,
                        }),
                      );
                    }}
                    title={`${app.name} (${app.exe} · PID ${app.pid})\nPlaying on: ${app.endpoint}`}
                  >
                    <div className="source-icon">
                      {app.icon ? <img src={app.icon} alt="" /> : <AppWindow size={15} />}
                    </div>
                    <div className="source-info">
                      <div className="source-name-row">
                        <span
                          className={`vfd-led ${app.active ? 'live' : ''}`}
                          style={{ width: 6, height: 6, flexShrink: 0 }}
                        />
                        <span className="source-name">{app.name}</span>
                      </div>
                      <span className="source-sub">
                        {app.muted ? 'Muted · ' : ''}
                        {app.active ? 'Playing' : 'Idle'} · {app.endpoint}
                      </span>
                      <div className="mini-activity">
                        <div className="mini-activity-bar" style={{ width: `${pct}%` }} />
                      </div>
                    </div>
                    <button
                      className="btn-route-add"
                      title={
                        defaultOutput
                          ? `Route ${app.name} → ${defaultOutput.name}`
                          : 'No output device available'
                      }
                      disabled={!defaultOutput}
                      onClick={() => onQuickAddApp(app)}
                    >
                      <Plus size={14} />
                    </button>
                  </div>
                );
              })
            )}
          </div>
        )}

        {(tab === 'all' || tab === 'inputs') && (
          <div className="rail-group">
            <div className="rail-group-hdr">
              <span className="section-kicker">Mics &amp; Hardware Inputs</span>
              <span className="mono" style={{ fontSize: 10, color: 'var(--text-muted)' }}>
                {filteredInputs.length}
              </span>
            </div>
            {filteredInputs.length === 0 ? (
              <div style={{ padding: '10px 6px', fontSize: 11.5, color: 'var(--text-muted)' }}>
                No active Windows capture devices found.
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
                    title={`${inp.name}\n${inp.channels}ch · ${inp.sampleRate} Hz`}
                  >
                    <div className="source-icon">
                      <Mic size={15} />
                    </div>
                    <div className="source-info">
                      <div className="source-name-row">
                        <span className="source-name">{inp.name}</span>
                      </div>
                      <span className="source-sub mono">
                        {inp.channels}ch · {(inp.sampleRate / 1000).toFixed(1)} kHz
                        {inp.isDefault ? ' · Default' : ''}
                      </span>
                    </div>
                    <button
                      className="btn-route-add"
                      title={
                        defaultOutput
                          ? `Route ${inp.name} → ${defaultOutput.name}`
                          : 'No output device available'
                      }
                      disabled={!defaultOutput}
                      onClick={() => onQuickAddInput(inp)}
                    >
                      <Plus size={14} />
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
