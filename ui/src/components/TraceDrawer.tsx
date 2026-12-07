import { Activity, ChevronRight } from 'lucide-react';
import { bridge } from '../bridge';
import type { RouteItem } from '../types';

interface TraceDrawerProps {
  route: RouteItem | undefined;
  routeCount: number;
  mmcssActive: boolean;
  sampleRate: number;
  anyClip: boolean;
  saveError: string;
}

export function TraceDrawer({
  route,
  routeCount,
  mmcssActive,
  sampleRate,
  anyClip,
  saveError,
}: TraceDrawerProps) {
  if (!route) {
    return (
      <footer className="trace-drawer" aria-label="Signal Trace">
        <div className="trace-stages">
          <Activity size={13} style={{ color: 'var(--accent)', flexShrink: 0 }} />
          <span style={{ color: 'var(--text-secondary)' }}>
            {saveError
              ? `Save warning: ${saveError}`
              : 'Signal Trace · Select or create a route to inspect independent Source, Engine, and Output health.'}
          </span>
        </div>
        <div className="trace-metrics">
          <span>Engine: {sampleRate ? `${(sampleRate / 1000).toFixed(1)} kHz Float` : 'No output'} · {bridge.isMac() ? 'Core Audio' : mmcssActive ? 'MMCSS Pro Audio' : 'Standby'}</span>
          <span>Routes: {routeCount}</span>
        </div>
      </footer>
    );
  }

  const srcCls =
    route.sourceState === 'error'
      ? 'err'
      : route.sourceState === 'waiting_app' ||
          route.sourceState === 'waiting_output' ||
          route.sourceState === 'retrying'
        ? 'warn'
        : 'ok';
  const dstCls =
    route.destState === 'error'
      ? 'err'
      : route.destState === 'waiting_output' ||
          route.destState === 'retrying' ||
          route.state === 'channel_unavailable'
        ? 'warn'
        : 'ok';

  return (
    <footer className="trace-drawer" aria-label="Signal Trace">
      <div className="trace-stages">
        <Activity size={13} style={{ color: 'var(--accent)', flexShrink: 0 }} />
        <span className={`stage-chip ${srcCls}`} title={`Source state: ${route.sourceState}`}>
          {route.sourceName}
          {route.sourceKind === 'app' && route.sourcePid ? ` (#${route.sourcePid})` : ''}
        </span>
        <ChevronRight size={12} style={{ color: 'var(--text-muted)', flexShrink: 0 }} />
        <span className="stage-chip ok" title="Measured ring fill and drift resampler trim">
          {(route.sampleRate / 1000).toFixed(1)}k · Q {route.measuredFillFrames}f ·{' '}
          {route.driftPpm >= 0 ? '+' : ''}
          {route.driftPpm.toFixed(0)} ppm
        </span>
        <ChevronRight size={12} style={{ color: 'var(--text-muted)', flexShrink: 0 }} />
        <span className={`stage-chip ${dstCls}`} title={`Output state: ${route.destState}`}>
          {route.destName} (Ch {route.destChL + 1}
          {route.destChL === route.destChR ? '' : `/${route.destChR + 1}`})
        </span>
      </div>

      <div className="trace-metrics">
        <span>~{route.latencyMs > 0 ? route.latencyMs.toFixed(1) : '—'} ms est</span>
        <span>Buf {route.bufferFrames ? `${route.bufferFrames}f` : '—'}</span>
        <span>
          XRuns {route.underruns}/{route.overruns}/{route.hardResets}
        </span>
        <span>{bridge.isMac() ? 'Core Audio' : mmcssActive ? 'MMCSS' : 'Normal prio'}</span>
        {anyClip && (
          <button className="clip-tag" onClick={() => bridge.clearClips()}>
            Clear Clips
          </button>
        )}
      </div>
    </footer>
  );
}
