import { useEffect, useRef } from 'react';
import { bridge } from '../bridge';

interface VfdMeterProps {
  routeId: string;
  stage: 'input' | 'output';
  label: string;
  clipped?: boolean;
  onClearClip?: () => void;
}

const SEGMENTS = 36;
const MIN_DB = -60;

function linearToDb(v: number): number {
  if (v <= 0.00001) return MIN_DB;
  return Math.max(MIN_DB, 20 * Math.log10(v));
}

function dbToNorm(db: number): number {
  return Math.max(0, Math.min(1, (db - MIN_DB) / (0 - MIN_DB)));
}

export function VfdMeter({ routeId, stage, label, clipped, onClearClip }: VfdMeterProps) {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const dbTextRef = useRef<HTMLSpanElement | null>(null);

  useEffect(() => {
    let raf = 0;
    let smoothL = MIN_DB;
    let smoothR = MIN_DB;
    let holdL = MIN_DB;
    let holdR = MIN_DB;
    let holdTimeL = 0;
    let holdTimeR = 0;
    let lastTs = performance.now();

    const draw = (now: number) => {
      const dt = Math.min(0.1, (now - lastTs) / 1000);
      lastTs = now;

      const m = bridge.getRouteMeter(routeId);
      const rawL = linearToDb(stage === 'input' ? m.inL : m.outL);
      const rawR = linearToDb(stage === 'input' ? m.inR : m.outR);

      // Fast attack, smooth studio ballistic falloff (~26 dB/sec)
      const decay = 26 * dt;
      smoothL = rawL > smoothL ? rawL : Math.max(MIN_DB, smoothL - decay);
      smoothR = rawR > smoothR ? rawR : Math.max(MIN_DB, smoothR - decay);

      if (rawL >= holdL) {
        holdL = rawL;
        holdTimeL = now + 1400;
      } else if (now > holdTimeL) {
        holdL = Math.max(smoothL, holdL - 18 * dt);
      }

      if (rawR >= holdR) {
        holdR = rawR;
        holdTimeR = now + 1400;
      } else if (now > holdTimeR) {
        holdR = Math.max(smoothR, holdR - 18 * dt);
      }

      const peakDisplay = Math.max(smoothL, smoothR);
      if (dbTextRef.current) {
        dbTextRef.current.textContent =
          peakDisplay <= MIN_DB + 0.5 ? '−∞ dBFS' : `${peakDisplay.toFixed(1)} dBFS`;
      }

      const canvas = canvasRef.current;
      if (canvas) {
        const dpr = window.devicePixelRatio || 1;
        const cssW = canvas.clientWidth || 220;
        const cssH = canvas.clientHeight || 28;
        if (canvas.width !== Math.round(cssW * dpr) || canvas.height !== Math.round(cssH * dpr)) {
          canvas.width = Math.round(cssW * dpr);
          canvas.height = Math.round(cssH * dpr);
        }
        const ctx = canvas.getContext('2d');
        if (ctx) {
          ctx.save();
          ctx.scale(dpr, dpr);
          ctx.clearRect(0, 0, cssW, cssH);

          const labelPad = 14;
          const barW = cssW - labelPad;
          const gap = 2;
          const segW = Math.max(2, (barW - gap * (SEGMENTS - 1)) / SEGMENTS);
          const barH = 7;

          const drawRow = (y: number, tag: string, levelDb: number, peakHoldDb: number) => {
            ctx.fillStyle = '#747067';
            ctx.font = '700 9px "Cascadia Mono", Consolas, monospace';
            ctx.textBaseline = 'middle';
            ctx.fillText(tag, 0, y + barH / 2 + 0.5);

            const litCount = Math.round(dbToNorm(levelDb) * SEGMENTS);
            const holdIdx =
              peakHoldDb > MIN_DB + 1 ? Math.min(SEGMENTS - 1, Math.floor(dbToNorm(peakHoldDb) * SEGMENTS)) : -1;

            for (let i = 0; i < SEGMENTS; i++) {
              const x = labelPad + i * (segW + gap);
              const segDb = MIN_DB + ((i + 1) / SEGMENTS) * (0 - MIN_DB);
              const isLit = i < litCount;
              const isHold = i === holdIdx && holdIdx >= litCount;

              let color = '#1f1e1b';
              if (isLit || isHold) {
                if (segDb > -3) color = '#FF5A4E';
                else if (segDb > -12) color = '#F5C259';
                else color = '#85CED1';
              }
              ctx.fillStyle = color;
              if (isLit || isHold) {
                ctx.shadowColor = color;
                ctx.shadowBlur = isHold ? 6 : 3;
              } else {
                ctx.shadowBlur = 0;
              }
              ctx.beginPath();
              ctx.roundRect(x, y, segW, barH, 1.5);
              ctx.fill();
            }
            ctx.shadowBlur = 0;
          };

          drawRow(1, 'L', smoothL, holdL);
          drawRow(11, 'R', smoothR, holdR);

          // Calibrated dB tick legend
          ctx.fillStyle = '#5c5850';
          ctx.font = '600 8px "Cascadia Mono", Consolas, monospace';
          ctx.textBaseline = 'top';
          for (const mark of [-48, -24, -12, -6, 0]) {
            const mx = labelPad + dbToNorm(mark) * (barW - 10);
            ctx.fillText(mark === 0 ? '0' : `${mark}`, mx, 20);
          }

          ctx.restore();
        }
      }

      raf = requestAnimationFrame(draw);
    };

    raf = requestAnimationFrame(draw);
    return () => cancelAnimationFrame(raf);
  }, [routeId, stage]);

  return (
    <div className="meter-block">
      <div className="meter-header">
        <span>{label}</span>
        <div style={{ display: 'flex', alignItems: 'center', gap: 6 }}>
          {clipped && (
            <button
              className="clip-tag"
              title="Clipped (> 0 dBFS). Click to reset."
              onClick={onClearClip}
            >
              CLIP
            </button>
          )}
          <span ref={dbTextRef} className="meter-db-val">
            −∞ dBFS
          </span>
        </div>
      </div>
      <canvas ref={canvasRef} style={{ width: '100%', height: 29, display: 'block' }} />
    </div>
  );
}
