import { Activity, ChevronRight } from 'lucide-react';
import { bridge } from '../bridge';
import type { RouteItem } from '../types';

interface TraceDrawerProps {
  route: RouteItem | undefined;
  routeCount: number;
  anyClip: boolean;
}

export function TraceDrawer({ route, routeCount, anyClip }: TraceDrawerProps) {
  if (!route) {
    return (
      <footer className="trace-drawer">
        <div className="trace-stages">
          <Activity size={13} style={{ color: 'var(--accent)' }} />
          <span style={{ color: 'var(--text-muted)' }}>
            Signal Trace · Select or create a route to inspect live stage health, clock latency, and buffer counters.
          </span>
        </div>
        <div className="trace-metrics">
          <span>Engine: 48.0 kHz 32-bit Float · MMCSS Pro Audio</span>
          <span>Routes: {routeCount}</span>
        </div>
      </footer>
    );
  }

  const srcCls =
    route.state === 'waiting_app' ? 'warn' : route.state === 'error' ? 'err' : 'ok';
  const dstCls =
    route.state === 'waiting_output' ? 'warn' : route.state === 'error' ? 'err' : 'ok';

  return (
    <footer className="trace-drawer">
      <div className="trace-stages">
        <Activity size={13} style={{ color: 'var(--accent)', flexShrink: 0 }} />
        <span className={`stage-chip ${srcCls}`}>{route.sourceName}</span>
        <ChevronRight size={12} style={{ color: 'var(--text-muted)', flexShrink: 0 }} />
        <span className="stage-chip ok">
          {(route.sampleRate / 1000).toFixed(1)}k Float · {route.bufferFrames || 480}f
        </span>
        <ChevronRight size={12} style={{ color: 'var(--text-muted)', flexShrink: 0 }} />
        <span className={`stage-chip ${dstCls}`}>
          {route.destName} (Ch {route.destChL + 1}/{route.destChR + 1})
        </span>
      </div>

      <div className="trace-metrics">
        <span>Lat ~{route.latencyMs.toFixed(1)} ms</span>
        <span>Underruns {route.underruns}</span>
        <span>Overruns {route.overruns}</span>
        <span>Disc {route.discontinuities}</span>
        {anyClip && (
          <button className="clip-tag" onClick={() => bridge.clearClips()}>
            Clear Clips
          </button>
        )}
      </div>
    </footer>
  );
}
