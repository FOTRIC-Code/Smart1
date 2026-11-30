import { describe, expect, it } from 'vitest';
import { NET_MAX_ALARM_REGIONS } from '@/alarm-contract';
import {
  alarmRegionCloseRadius,
  alarmRegionHitWidth,
  alarmRegionPointsAttr,
  alarmRegionVertexRadius,
  canAddAlarmRegion,
  clampAlarmRegionPoint,
  hasUsableAlarmRegion,
  isNearAlarmRegionPoint,
  nextAlarmRegionId,
  overlayScale,
  scaleAlarmRegionPoints,
  unscaleAlarmRegionPoints,
} from './alarm-region';
import enSmart from '@/resource/i18n/en-US/smart';
import zhSmart from '@/resource/i18n/zh-CN/smart';

describe('alarm region overlay', () => {
  it('converts display pixels back to source pixels', () => {
    const source = [{ x: 10, y: 20 }, { x: 200, y: 150 }];
    const scaled = scaleAlarmRegionPoints(source, 0.5);
    expect(scaled).toEqual([{ x: 5, y: 10 }, { x: 100, y: 75 }]);
    expect(unscaleAlarmRegionPoints(scaled, 0.5)).toEqual(source);
  });

  it('matches the displayed video box to the stream size', () => {
    expect(overlayScale(320, 640)).toBe(0.5);
    expect(overlayScale(640, 640)).toBe(1);
    expect(overlayScale(640, 0)).toBe(1);
  });

  it('assigns the next unused region id', () => {
    expect(nextAlarmRegionId([])).toBe(1);
    expect(nextAlarmRegionId([{ id: 1 }, { id: 3 }])).toBe(2);
  });

  it('stops at one region', () => {
    expect(canAddAlarmRegion([])).toBe(true);
    expect(canAddAlarmRegion([{ id: 1, points: [] }])).toBe(false);
    expect(NET_MAX_ALARM_REGIONS).toBe(1);
  });

  it('treats fewer than three points as unused', () => {
    expect(hasUsableAlarmRegion([])).toBe(false);
    expect(hasUsableAlarmRegion([{ id: 1, points: [{ x: 0, y: 0 }, { x: 1, y: 1 }] }])).toBe(false);
    expect(hasUsableAlarmRegion([{
      id: 1,
      points: [{ x: 0, y: 0 }, { x: 1, y: 0 }, { x: 1, y: 1 }],
    }])).toBe(true);
  });

  it('uses larger close and hit targets on the phone shell', () => {
    expect(alarmRegionVertexRadius(true)).toBeGreaterThan(alarmRegionVertexRadius(false));
    expect(alarmRegionHitWidth(true)).toBeGreaterThan(alarmRegionHitWidth(false));
    expect(alarmRegionCloseRadius(true)).toBeGreaterThan(alarmRegionCloseRadius(false));
    expect(isNearAlarmRegionPoint({ x: 0, y: 0 }, { x: 20, y: 0 }, 28)).toBe(true);
    expect(isNearAlarmRegionPoint({ x: 0, y: 0 }, { x: 20, y: 0 }, 12)).toBe(false);
  });

  it('clamps vertices to the video frame', () => {
    expect(clampAlarmRegionPoint({ x: -4, y: 900 }, 320, 240)).toEqual({ x: 0, y: 239 });
  });

  it('serializes svg points', () => {
    expect(alarmRegionPointsAttr([{ x: 1, y: 2 }, { x: 3, y: 4 }])).toBe('1,2 3,4');
  });

  it('keeps zh/en smart region keys in sync', () => {
    expect(Object.keys(zhSmart).sort()).toEqual(Object.keys(enSmart).sort());
    expect(zhSmart.region).toBe('区域');
    expect(enSmart.region).toBe('Region');
    expect(zhSmart.regionRequired).toBeTruthy();
    expect(enSmart.regionRequired).toBeTruthy();
    expect(zhSmart.regionFinish).toBeTruthy();
    expect(enSmart.regionFinish).toBeTruthy();
  });
});
