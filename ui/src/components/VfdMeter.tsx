import { useEffect, useRef } from 'react';
import { bridge } from '../bridge';

interface VfdMeterProps {
  routeId?: string;
  destId?: string;
  stage: 'input' | 'output' | 'master';
  label: string;
  clipped?: boolean;
  onClearClip?: () => void;
  compact?: boolean;
}

const MIN_DB = -60;

function linearToDb(v: number): number {
  if (v <= 0.00001) return MIN_DB;
  return Math.max(MIN_DB, 20 * Math.log10(v));
}

// Piecewise studio scale: compress -60..-20 dBFS into 35% width, expand -20..0 dBFS across 65%
function dbToNorm(db: number): number {
  const c = Math.max(MIN_DB, Math.min(0, db));
  if (c <= -20) {
    return ((c - MIN_DB) / (-20 - MIN_DB)) * 0.35;
  }
  return 0.35 + ((c - -20) / 20) * 0.65;
}

function normToDb(n: number): number {
  if (n <= 0.35) return MIN_DB + (n / 0.35) * 40;
  return -20 + ((n - 0.35) / 0.65) * 20;
}

export function VfdMeter({
  routeId,
  destId,
  stage,
  label,
  clipped,
  onClearClip,
  compact = false,
}: VfdMeterProps) {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const dbTextRef = useRef<HTMLSpanElement | null>(null);

  useEffect(() => {
    let smoothPeakL = MIN_DB;
    let smoothPeakR = MIN_DB;
    let smoothRmsL = MIN_DB;
    let smoothRmsR = MIN_DB;
    let holdL = MIN_DB;
    let holdR = MIN_DB;
    let holdUntilL = 0;
    let holdUntilR = 0;
    let lastTs = -1;

    // Single shared rAF scheduler across all meters — zero per-segment shadowBlur overhead
    return bridge.registerMeterPainter((now, dt) => {
      let rawPkL = MIN_DB;
      let rawPkR = MIN_DB;
      let rawRmsL = MIN_DB;
      let rawRmsR = MIN_DB;
      let frameTs = 0;

      if (stage === 'master' && destId) {
        const d = bridge.getDestMeter(destId);
        frameTs = d.ts;
        rawPkL = linearToDb(d.peakL);
        rawPkR = linearToDb(d.peakR);
        rawRmsL = linearToDb(d.rmsL);
        rawRmsR = linearToDb(d.rmsR);
      } else if (routeId) {
        const m = bridge.getRouteMeter(routeId);
        frameTs = m.ts;
        if (stage === 'input') {
          rawPkL = linearToDb(m.inL);
          rawPkR = linearToDb(m.inR);
          rawRmsL = linearToDb(m.inRmsL);
          rawRmsR = linearToDb(m.inRmsR);
        } else {
          rawPkL = linearToDb(m.outL);
          rawPkR = linearToDb(m.outR);
          rawRmsL = linearToDb(m.rmsL);
          rawRmsR = linearToDb(m.rmsR);
        }
      }

      const freshFrame = frameTs !== lastTs && frameTs > 0;
      if (freshFrame) lastTs = frameTs;

      const decay = 24 * dt;
      smoothPeakL = freshFrame && rawPkL > smoothPeakL ? rawPkL : Math.max(MIN_DB, smoothPeakL - decay);
      smoothPeakR = freshFrame && rawPkR > smoothPeakR ? rawPkR : Math.max(MIN_DB, smoothPeakR - decay);
      smoothRmsL = freshFrame && rawRmsL > smoothRmsL ? rawRmsL : Math.max(MIN_DB, smoothRmsL - decay * 0.85);
      smoothRmsR = freshFrame && rawRmsR > smoothRmsR ? rawRmsR : Math.max(MIN_DB, smoothRmsR - decay * 0.85);

      // Update 1.4s peak hold ONLY on fresh readings so stale frames never artificially extend hold
      if (freshFrame && rawPkL >= holdL) {
        holdL = rawPkL;
        holdUntilL = now + 1400;
      } else if (now > holdUntilL) {
        holdL = Math.max(smoothPeakL, holdL - 18 * dt);
      }
      if (freshFrame && rawPkR >= holdR) {
        holdR = rawPkR;
        holdUntilR = now + 1400;
      } else if (now > holdUntilR) {
        holdR = Math.max(smoothPeakR, holdR - 18 * dt);
      }

      // Show held peak in dBFS readout
      const heldDisplay = Math.max(holdL, holdR);
      if (dbTextRef.current) {
        dbTextRef.current.textContent =
          heldDisplay <= MIN_DB + 0.5 ? '−∞ dBFS' : `${heldDisplay.toFixed(1)} dBFS`;
      }

      const canvas = canvasRef.current;
      if (!canvas) return;
      const dpr = window.devicePixelRatio || 1;
      const cssW = canvas.clientWidth || 220;
      const cssH = canvas.clientHeight || (compact ? 20 : 30);
      if (canvas.width !== Math.round(cssW * dpr) || canvas.height !== Math.round(cssH * dpr)) {
        canvas.width = Math.round(cssW * dpr);
        canvas.height = Math.round(cssH * dpr);
      }
      const ctx = canvas.getContext('2d');
      if (!ctx) return;

      ctx.save();
      ctx.scale(dpr, dpr);
      ctx.clearRect(0, 0, cssW, cssH);

      const labelPad = 14;
      const barW = Math.max(60, cssW - labelPad);
      const gap = 2;
      // Adapt segment count to actual width so bars never clip on narrow viewports
      const segCount = Math.max(18, Math.min(40, Math.floor((barW + gap) / 6)));
      const segW = (barW - gap * (segCount - 1)) / segCount;
      const barH = compact ? 5.5 : 7;

      const drawRow = (y: number, tag: string, rmsDb: number, pkDb: number, holdDb: number) => {
        ctx.fillStyle = '#989389';
        ctx.font = '700 9.5px "Cascadia Mono", Consolas, monospace';
        ctx.textBaseline = 'middle';
        ctx.fillText(tag, 0, y + barH / 2 + 0.5);

        const rmsCount = Math.round(dbToNorm(rmsDb) * segCount);
        const pkIdx = pkDb > MIN_DB + 1 ? Math.min(segCount - 1, Math.floor(dbToNorm(pkDb) * segCount)) : -1;
        const holdIdx = holdDb > MIN_DB + 1 ? Math.min(segCount - 1, Math.floor(dbToNorm(holdDb) * segCount)) : -1;

        for (let i = 0; i < segCount; i++) {
          const x = labelPad + i * (segW + gap);
          const segDb = normToDb((i + 1) / segCount);
          const inRms = i < rmsCount;
          const isPkTip = i === pkIdx && pkIdx >= rmsCount;
          const isHold = i === holdIdx && holdIdx >= 0;

          if (inRms || isPkTip || isHold) {
            if (segDb > -3) ctx.fillStyle = '#FF5A4E';
            else if (segDb > -12) ctx.fillStyle = '#F5C259';
            else ctx.fillStyle = isPkTip || isHold ? '#B3F1F4' : '#85CED1';
          } else {
            // Authentic VFD unlit ghost phosphor segment (zero shadowBlur!)
            ctx.fillStyle =
              segDb > -3
                ? 'rgba(255, 90, 78, 0.11)'
                : segDb > -12
                  ? 'rgba(245, 194, 89, 0.10)'
                  : 'rgba(133, 206, 209, 0.09)';
          }
          ctx.fillRect(x, y, segW, barH);
        }
      };

      drawRow(1, 'L', smoothRmsL, smoothPeakL, holdL);
      drawRow(compact ? 9 : 11, 'R', smoothRmsR, smoothPeakR, holdR);

      if (!compact) {
        // Exact segment-aligned calibrated dB scale (WCAG legible #989389)
        ctx.fillStyle = '#989389';
        ctx.font = '600 9px "Cascadia Mono", Consolas, monospace';
        ctx.textBaseline = 'top';
        for (const mark of [-48, -20, -12, -6, 0]) {
          const norm = dbToNorm(mark);
          const mx = labelPad + norm * barW;
          ctx.textAlign = mark === 0 ? 'right' : mark === -48 ? 'left' : 'center';
          ctx.fillText(mark === 0 ? '0' : `${mark}`, mx, 20);
        }
      }

      ctx.restore();
    });
  }, [routeId, destId, stage, compact]);

  return (
    <div className="meter-block" role="meter" aria-label={label}>
      <div className="meter-header">
        <span>{label}</span>
        <div style={{ display: 'flex', alignItems: 'center', gap: 6 }}>
          {clipped && (
            <button
              className="clip-tag"
              title="Clipped (> 0 dBFS). Click to clear all clip latches."
              onClick={(e) => {
                e.stopPropagation();
                onClearClip?.();
              }}
            >
              CLIP
            </button>
          )}
          <span ref={dbTextRef} className="meter-db-val">
            −∞ dBFS
          </span>
        </div>
      </div>
      <canvas
        ref={canvasRef}
        style={{ width: '100%', height: compact ? 16 : 31, display: 'block' }}
      />
    </div>
  );
}
