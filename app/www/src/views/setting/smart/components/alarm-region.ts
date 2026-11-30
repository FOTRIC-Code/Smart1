import {
  NET_MAX_ALARM_REGIONS,
  type AlarmRegion,
  type AlarmRegionPoint,
} from '@/alarm-contract';

export const ALARM_REGION_MIN_POINTS = 3;
export const ALARM_REGION_VERTEX_RADIUS_DESKTOP = 5;
export const ALARM_REGION_VERTEX_RADIUS_MOBILE = 9;
export const ALARM_REGION_HIT_WIDTH_DESKTOP = 12;
export const ALARM_REGION_HIT_WIDTH_MOBILE = 24;
export const ALARM_REGION_CLOSE_RADIUS_DESKTOP = 12;
export const ALARM_REGION_CLOSE_RADIUS_MOBILE = 28;

export function alarmRegionVertexRadius(isMobile: boolean): number {
  return isMobile ? ALARM_REGION_VERTEX_RADIUS_MOBILE : ALARM_REGION_VERTEX_RADIUS_DESKTOP;
}

export function alarmRegionHitWidth(isMobile: boolean): number {
  return isMobile ? ALARM_REGION_HIT_WIDTH_MOBILE : ALARM_REGION_HIT_WIDTH_DESKTOP;
}

export function alarmRegionCloseRadius(isMobile: boolean): number {
  return isMobile ? ALARM_REGION_CLOSE_RADIUS_MOBILE : ALARM_REGION_CLOSE_RADIUS_DESKTOP;
}

export function alarmRegionDragThreshold(isMobile: boolean): number {
  return isMobile ? 8 : 1;
}

export function isNearAlarmRegionPoint(
  a: AlarmRegionPoint,
  b: AlarmRegionPoint,
  radius: number,
): boolean {
  const dx = a.x - b.x;
  const dy = a.y - b.y;
  return dx * dx + dy * dy <= radius * radius;
}

export function cloneAlarmRegionPoints(points: AlarmRegionPoint[]): AlarmRegionPoint[] {
  return points.map((point) => ({ x: point.x, y: point.y }));
}

export function scaleAlarmRegionPoints(points: AlarmRegionPoint[], scale: number): AlarmRegionPoint[] {
  return points.map((point) => ({ x: point.x * scale, y: point.y * scale }));
}

export function unscaleAlarmRegionPoints(points: AlarmRegionPoint[], scale: number): AlarmRegionPoint[] {
  const s = scale || 1;
  return points.map((point) => ({
    x: Math.round(point.x / s),
    y: Math.round(point.y / s),
  }));
}

export function overlayScale(displayWidth: number, sourceWidth: number): number {
  if (!sourceWidth) return 1;
  return displayWidth / sourceWidth;
}

export function clampAlarmRegionPoint(
  point: AlarmRegionPoint,
  width: number,
  height: number,
): AlarmRegionPoint {
  const maxX = width > 0 ? width - 1 : 65535;
  const maxY = height > 0 ? height - 1 : 65535;
  return {
    x: Math.max(0, Math.min(maxX, Math.round(point.x))),
    y: Math.max(0, Math.min(maxY, Math.round(point.y))),
  };
}

export function clampAlarmRegionPoints(
  points: AlarmRegionPoint[],
  width: number,
  height: number,
): AlarmRegionPoint[] {
  return points.map((point) => clampAlarmRegionPoint(point, width, height));
}

export function nextAlarmRegionId(regions: Array<{ id: number }>): number {
  const used = new Set(regions.map((region) => region.id));
  let id = 1;
  while (used.has(id)) id += 1;
  return id >>> 0;
}

export function alarmRegionPointsAttr(points: AlarmRegionPoint[]): string {
  return points.map((point) => `${point.x},${point.y}`).join(' ');
}

export function canAddAlarmRegion(regions: AlarmRegion[]): boolean {
  return regions.length < NET_MAX_ALARM_REGIONS;
}

export function hasUsableAlarmRegion(regions: AlarmRegion[]): boolean {
  return regions.some((region) => region.points.length >= ALARM_REGION_MIN_POINTS);
}
