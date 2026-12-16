export interface CurvePolyline {
  id: string;
  text: string;
  color: string;
  /** Screen coordinates (px, py) already clipped/projected in canvas pixels. */
  points: Array<{ x: number; y: number }>;
  /** Measured pill width in CSS pixels. */
  width: number;
  /** Measured pill height in CSS pixels. */
  height: number;
}

export interface PlotBounds {
  left: number;
  top: number;
  width: number;
  height: number;
}

export interface PlacedCurveLabel {
  id: string;
  text: string;
  color: string;
  /** Top-left of the label pill. */
  boxX: number;
  boxY: number;
  width: number;
  height: number;
  /** Exact point on the curve this label refers to. */
  anchorX: number;
  anchorY: number;
  /** Viewport X fraction [0..1] for gentle frame-to-frame stability. */
  xFrac: number;
}

function rectsOverlap(
  ax: number,
  ay: number,
  aw: number,
  ah: number,
  bx: number,
  by: number,
  bw: number,
  bh: number,
  pad: number,
): boolean {
  return (
    ax < bx + bw + pad &&
    ax + aw + pad > bx &&
    ay < by + bh + pad &&
    ay + ah + pad > by
  );
}

/** Linearly interpolate curve Y at a given screen X inside sorted points. */
function sampleCurveYAtX(
  pts: Array<{ x: number; y: number }>,
  targetX: number,
): { x: number; y: number; slope: number } | null {
  const n = pts.length;
  if (n === 0) return null;
  if (n === 1) {
    return Math.abs(pts[0].x - targetX) <= 24
      ? { x: pts[0].x, y: pts[0].y, slope: 0 }
      : null;
  }
  if (targetX < pts[0].x || targetX > pts[n - 1].x) return null;

  let lo = 0;
  let hi = n - 1;
  while (lo < hi) {
    const mid = (lo + hi) >> 1;
    if (pts[mid].x < targetX) lo = mid + 1;
    else hi = mid;
  }
  const idx = lo;
  if (idx === 0) {
    const dx = Math.max(1, pts[1].x - pts[0].x);
    return { x: pts[0].x, y: pts[0].y, slope: Math.abs(pts[1].y - pts[0].y) / dx };
  }
  const p0 = pts[idx - 1];
  const p1 = pts[idx];
  const dx = p1.x - p0.x;
  if (dx <= 1e-6) {
    return { x: p1.x, y: p1.y, slope: 0 };
  }
  const t = Math.max(0, Math.min(1, (targetX - p0.x) / dx));
  return {
    x: targetX,
    y: p0.y + (p1.y - p0.y) * t,
    slope: Math.abs(p1.y - p0.y) / dx,
  };
}

/**
 * Dynamically place a meaning label on every visible curve:
 * - Position is NOT fixed; it chooses an open, well-separated stretch along each curve.
 * - Strictly avoids overlapping any other placed label pill (guaranteed non-overlap when space exists).
 * - Uses gentle previous-xFrac hysteresis so live scrolling curves glide smoothly without flickering.
 */
export function layoutCurveLabels(
  curves: CurvePolyline[],
  bounds: PlotBounds,
  options?: {
    avoidXs?: number[];
    prevXFracs?: ReadonlyMap<string, number>;
    topReserve?: number;
    gap?: number;
  },
): PlacedCurveLabel[] {
  const pad = options?.gap ?? 4;
  const topReserve = options?.topReserve ?? 22;
  const avoidXs = options?.avoidXs ?? [];
  const prevXFracs = options?.prevXFracs;

  const minBoxX = bounds.left + 4;
  const maxRight = bounds.left + bounds.width - 4;
  const minBoxY = bounds.top + topReserve;
  const maxBottom = bounds.top + bounds.height - 4;
  if (maxRight - minBoxX < 40 || maxBottom - minBoxY < 20) return [];

  const candidateFracs = [
    0.1, 0.17, 0.24, 0.31, 0.38, 0.45, 0.52, 0.59, 0.66, 0.73, 0.8, 0.87, 0.92,
  ];

  // Pre-sample every curve across candidate viewport fractions.
  const sampled = new Map<
    string,
    Array<{ frac: number; x: number; y: number; slope: number }>
  >();
  for (const c of curves) {
    const arr: Array<{ frac: number; x: number; y: number; slope: number }> = [];
    for (const frac of candidateFracs) {
      const targetX = bounds.left + bounds.width * frac;
      const hit = sampleCurveYAtX(c.points, targetX);
      if (hit && hit.y >= bounds.top && hit.y <= bounds.top + bounds.height) {
        arr.push({ frac, ...hit });
      }
    }
    // Fallback if curve occupies only a narrow visible slice (e.g. first few seconds of data).
    if (arr.length === 0 && c.points.length > 0) {
      const visiblePts = c.points.filter(
        (p) =>
          p.x >= bounds.left &&
          p.x <= bounds.left + bounds.width &&
          p.y >= bounds.top &&
          p.y <= bounds.top + bounds.height,
      );
      if (visiblePts.length > 0) {
        const pick = visiblePts[Math.floor(visiblePts.length * 0.65)];
        const frac = Math.max(
          0.05,
          Math.min(0.95, (pick.x - bounds.left) / Math.max(1, bounds.width)),
        );
        arr.push({ frac, x: pick.x, y: pick.y, slope: 0 });
      }
    }
    sampled.set(c.id, arr);
  }

  // Most constrained curves (fewest candidate samples) place first so they aren't starved.
  const order = [...curves]
    .filter((c) => (sampled.get(c.id)?.length ?? 0) > 0)
    .sort((a, b) => (sampled.get(a.id)!.length - sampled.get(b.id)!.length));

  const placed: PlacedCurveLabel[] = [];

  const collides = (bx: number, by: number, bw: number, bh: number) =>
    placed.some((p) =>
      rectsOverlap(bx, by, bw, bh, p.boxX, p.boxY, p.width, p.height, pad),
    );

  const clampBox = (cx: number, cy: number, bw: number, bh: number) => ({
    boxX: Math.max(minBoxX, Math.min(maxRight - bw, cx - bw / 2)),
    boxY: Math.max(minBoxY, Math.min(maxBottom - bh, cy - bh / 2)),
  });

  for (let idx = 0; idx < order.length; idx++) {
    const curve = order[idx];
    const pts = sampled.get(curve.id)!;
    const prevFrac = prevXFracs?.get(curve.id);
    // Gentle staggered target band so simultaneous overlapping curves naturally spread out across X.
    const naturalFrac = 0.14 + ((idx * 0.6180339887) % 1) * 0.72;

    let best: (PlacedCurveLabel & { score: number }) | null = null;

    for (const pt of pts) {
      // Compute nearest vertical clearance to OTHER curves at this same X fraction.
      let minOtherDist = 120;
      for (const other of order) {
        if (other.id === curve.id) continue;
        const otherPts = sampled.get(other.id)!;
        const match = otherPts.find((o) => Math.abs(o.frac - pt.frac) < 0.01);
        if (match) {
          minOtherDist = Math.min(minOtherDist, Math.abs(match.y - pt.y));
        }
      }

      // Try placing slightly above, slightly below, or further offset if needed.
      const yOffsets = [-(curve.height / 2 + 8), curve.height / 2 + 8, -(curve.height + 16), curve.height + 16];
      for (const dy of yOffsets) {
        const { boxX, boxY } = clampBox(pt.x, pt.y + dy, curve.width, curve.height);
        if (collides(boxX, boxY, curve.width, curve.height)) continue;

        let score = 0;
        // Prefer stretches where this curve is vertically separated from other curves.
        score += Math.min(minOtherDist, 80) * 1.4;
        // Prefer flatter segments so the badge reads cleanly alongside the line.
        score -= Math.min(pt.slope, 4) * 8;
        // Prefer closer to the actual curve anchor (smaller leader offset).
        const centerY = boxY + curve.height / 2;
        score -= Math.abs(centerY - pt.y) * 0.65;
        // Penalize covering other curves' lines at this box position.
        for (const other of order) {
          if (other.id === curve.id) continue;
          const otherPts = sampled.get(other.id)!;
          const match = otherPts.find((o) => Math.abs(o.frac - pt.frac) < 0.01);
          if (match && match.y >= boxY - 2 && match.y <= boxY + curve.height + 2) {
            score -= 32;
          }
        }
        // Avoid measurement cursor vertical lines.
        for (const ax of avoidXs) {
          if (ax >= boxX - 8 && ax <= boxX + curve.width + 8) {
            score -= 45;
          }
        }
        // Spread horizontally from already placed labels.
        for (const p of placed) {
          const xDist = Math.abs(boxX + curve.width / 2 - (p.boxX + p.width / 2));
          if (xDist < curve.width * 0.7) score -= 14;
        }
        // Gentle hysteresis keeps live scrolling labels calm unless another curve encroaches.
        if (prevFrac !== undefined) {
          score -= Math.abs(pt.frac - prevFrac) * 24;
        } else {
          score -= Math.abs(pt.frac - naturalFrac) * 16;
        }

        if (!best || score > best.score) {
          best = {
            id: curve.id,
            text: curve.text,
            color: curve.color,
            boxX,
            boxY,
            width: curve.width,
            height: curve.height,
            anchorX: pt.x,
            anchorY: pt.y,
            xFrac: pt.frac,
            score,
          };
        }
      }
    }

    // Guaranteed non-overlapping fallback: sweep stepped grid near the curve's best anchor.
    if (!best) {
      const anchor =
        pts[Math.min(pts.length - 1, Math.floor(naturalFrac * pts.length))] ?? pts[0];
      const stepY = curve.height + pad;
      const stepX = Math.max(48, Math.floor(curve.width * 0.55));
      let fallback: PlacedCurveLabel | null = null;
      let fallbackDist = Infinity;

      for (let bx = minBoxX; bx <= maxRight - curve.width; bx += stepX) {
        for (let by = minBoxY; by <= maxBottom - curve.height; by += stepY) {
          if (collides(bx, by, curve.width, curve.height)) continue;
          const d = Math.hypot(
            bx + curve.width / 2 - anchor.x,
            by + curve.height / 2 - anchor.y,
          );
          if (d < fallbackDist) {
            fallbackDist = d;
            fallback = {
              id: curve.id,
              text: curve.text,
              color: curve.color,
              boxX: bx,
              boxY: by,
              width: curve.width,
              height: curve.height,
              anchorX: anchor.x,
              anchorY: anchor.y,
              xFrac: anchor.frac,
            };
          }
        }
      }
      if (fallback) placed.push(fallback);
    } else {
      const { score: _s, ...item } = best;
      placed.push(item);
    }
  }

  return placed;
}
