import { describe, expect, it } from 'vitest';
import {
  ALARM_DAY_SECONDS,
  ALARM_SCHEDULE_MIN_PERIOD_SECONDS,
  alarmCreateLimits,
  alarmNeighborLimits,
  alarmSchedulePath,
  alarmTimeToSeconds,
  alarmTriggerPath,
  alarmTriggerTypes,
  clampAlarmPeriod,
  hitAlarmPeriod,
  isAlarmRecordDuration,
  isAlarmSensitivity,
  moveAlarmPeriod,
  normalizeAlarmRecordDuration,
  normalizeAlarmRegions,
  normalizeAlarmSchedule,
  normalizeAlarmSensitivity,
  secondsToAlarmTime,
  snapAlarmSeconds,
  validateAlarmSchedule,
  Weekday,
  weekdays,
} from './alarm-contract';
import type { AlarmTrigger } from './api';

describe('alarm contract', () => {
  it('keeps one alarm region and up to ten points', () => {
    expect(normalizeAlarmRegions(undefined)).toEqual([]);
    expect(normalizeAlarmRegions([
      { id: 1, points: [{ x: 10, y: 20 }, { x: 200, y: 20 }, { x: 200, y: 150 }] },
      { id: 2, points: [{ x: 1, y: 1 }, { x: 2, y: 2 }, { x: 3, y: 3 }] },
    ])).toHaveLength(1);
    expect(normalizeAlarmRegions([{
      id: 8,
      points: Array.from({ length: 12 }, (_, i) => ({ x: i, y: i })),
    }])[0].points).toHaveLength(10);
  });

  it('maps every public alarm type to its trigger path', () => {
    expect(alarmTriggerTypes.map(alarmTriggerPath)).toEqual([
      '/alarm/triggers/2',
      '/alarm/triggers/3',
      '/alarm/triggers/4',
    ]);
  });

  it('maps every public alarm type to its schedule path', () => {
    expect(alarmTriggerTypes.map(alarmSchedulePath)).toEqual([
      '/alarm/schedule/2',
      '/alarm/schedule/3',
      '/alarm/schedule/4',
    ]);
  });

  it('defines all per-alarm linkage switches', () => {
    const trigger: AlarmTrigger = {
      type: 2,
      trigger_ftp_enabled: false,
      trigger_webhook_enabled: false,
      trigger_record_enabled: true,
    };
    expect(Object.keys(trigger)).toEqual([
      'type',
      'trigger_ftp_enabled',
      'trigger_webhook_enabled',
      'trigger_record_enabled',
    ]);
  });

  it('accepts only customer-contract sensitivity values', () => {
    expect([0, 1, 2].every(isAlarmSensitivity)).toBe(true);
    expect([-1, 3, '1'].some(isAlarmSensitivity)).toBe(false);
  });

  it('accepts only supported recording durations', () => {
    expect([30, 60].every(isAlarmRecordDuration)).toBe(true);
    expect([0, 10, 20, 90, '30'].some(isAlarmRecordDuration)).toBe(false);
  });

  it('normalizes malformed device values to safe defaults', () => {
    expect(normalizeAlarmSensitivity(7)).toBe(1);
    expect(normalizeAlarmRecordDuration(45)).toBe(30);
    expect(normalizeAlarmRecordDuration(10)).toBe(30);
  });

  describe('normalizeAlarmSchedule', () => {
    it('returns a full week with no periods when data is null/undefined', () => {
      const schedule = normalizeAlarmSchedule(null);
      expect(schedule.days.length).toBe(weekdays.length);
      expect(schedule.days.every((day) => day.periods.length === 0)).toBe(true);
    });

    it('normalizes primary shape', () => {
      const input = {
        days: [
          { weekday: Weekday.Monday, periods: [{ start_time: '08:00:00', end_time: '12:00:00' }] }
        ]
      };
      const schedule = normalizeAlarmSchedule(input);
      expect(schedule.days[0].weekday).toBe(Weekday.Monday);
      expect(schedule.days[0].periods).toEqual([{ start_time: '08:00:00', end_time: '12:00:00' }]);
      // Other days should be empty periods if not provided in primary shape input
      expect(schedule.days[1].periods).toEqual([]);
    });

    it('accepts a partial week of weekday+periods', () => {
      const input = {
        days: [
          {
            weekday: Weekday.Monday,
            periods: [
              { start_time: '08:00:00', end_time: '12:00:00' },
              { start_time: '14:00:00', end_time: '18:00:00' },
            ],
          },
          {
            weekday: Weekday.Tuesday,
            periods: [{ start_time: '08:00:00', end_time: '18:00:00' }],
          },
        ],
      };
      expect(validateAlarmSchedule(input)).toBeNull();
    });

    it('handles empty periods for disarmed days', () => {
      const input = { days: [{ weekday: Weekday.Monday, periods: [] }] };
      const schedule = normalizeAlarmSchedule(input);
      expect(schedule.days[0].periods).toEqual([]);
    });

    it('rejects invalid periods via validateAlarmSchedule', () => {
      const bad = normalizeAlarmSchedule({
        days: [{ weekday: Weekday.Monday, periods: [{ start_time: '18:00:00', end_time: '08:00:00' }] }],
      });
      expect(validateAlarmSchedule(bad)).toBeTruthy();
      expect(validateAlarmSchedule(normalizeAlarmSchedule(null))).toBeNull();
      expect(validateAlarmSchedule(normalizeAlarmSchedule({
        days: [{ weekday: Weekday.Monday, periods: [{ start_time: '24:00:00', end_time: '24:00:01' }] }],
      }))).toBeTruthy();
    });
  });

  describe('schedule track math', () => {
    it('treats 23:59:59 and 24:00:00 as the end of the day', () => {
      expect(alarmTimeToSeconds('00:00:00')).toBe(0);
      expect(alarmTimeToSeconds('12:00:00')).toBe(12 * 3600);
      expect(alarmTimeToSeconds('23:59:59')).toBe(ALARM_DAY_SECONDS);
      expect(alarmTimeToSeconds('24:00:00')).toBe(ALARM_DAY_SECONDS);
      expect(secondsToAlarmTime(0)).toBe('00:00:00');
      expect(secondsToAlarmTime(8 * 3600)).toBe('08:00:00');
      expect(secondsToAlarmTime(ALARM_DAY_SECONDS)).toBe('23:59:59');
    });

    it('snaps to 15-minute steps', () => {
      expect(snapAlarmSeconds(8 * 3600 + 7 * 60)).toBe(8 * 3600);
      expect(snapAlarmSeconds(8 * 3600 + 8 * 60)).toBe(8 * 3600 + 15 * 60);
      expect(snapAlarmSeconds(ALARM_DAY_SECONDS - 1)).toBe(ALARM_DAY_SECONDS);
    });

    it('clamps a resize against neighbors and a minimum length', () => {
      expect(clampAlarmPeriod(10 * 3600, 11 * 3600, 8 * 3600, 18 * 3600)).toEqual({
        start: 10 * 3600,
        end: 11 * 3600,
      });
      expect(clampAlarmPeriod(7 * 3600, 18 * 3600, 8 * 3600, 12 * 3600)).toEqual({
        start: 8 * 3600,
        end: 12 * 3600,
      });
      const squeezed = clampAlarmPeriod(8 * 3600, 8 * 3600 + 60, 8 * 3600, 18 * 3600);
      expect(squeezed.end - squeezed.start).toBe(ALARM_SCHEDULE_MIN_PERIOD_SECONDS);
    });

    it('moves a period without overlapping neighbors', () => {
      const moved = moveAlarmPeriod(8 * 3600, 10 * 3600, 16 * 3600, 0, 18 * 3600);
      expect(moved).toEqual({ start: 16 * 3600, end: 18 * 3600 });
    });

    it('finds the gap used to create a new period', () => {
      const periods = [
        { start_time: '08:00:00', end_time: '12:00:00' },
        { start_time: '18:00:00', end_time: '20:00:00' },
      ];
      expect(alarmCreateLimits(periods, 14 * 3600)).toEqual({
        minStart: 12 * 3600,
        maxEnd: 18 * 3600,
      });
      expect(alarmCreateLimits(periods, 9 * 3600)).toBeNull();
    });

    it('reports neighbor limits for the selected period', () => {
      const periods = [
        { start_time: '08:00:00', end_time: '12:00:00' },
        { start_time: '14:00:00', end_time: '16:00:00' },
        { start_time: '18:00:00', end_time: '20:00:00' },
      ];
      expect(alarmNeighborLimits(periods, 1)).toEqual({
        minStart: 12 * 3600,
        maxEnd: 18 * 3600,
      });
    });

    it('hits resize handles, the bar body, or empty track', () => {
      const periods = [{ start_time: '08:00:00', end_time: '12:00:00' }];
      const handle = 15 * 60;
      expect(hitAlarmPeriod(periods, 8 * 3600 + 60, handle)).toEqual({ kind: 'resize-start', index: 0 });
      expect(hitAlarmPeriod(periods, 12 * 3600 - 60, handle)).toEqual({ kind: 'resize-end', index: 0 });
      expect(hitAlarmPeriod(periods, 10 * 3600, handle)).toEqual({ kind: 'move', index: 0 });
      expect(hitAlarmPeriod(periods, 14 * 3600, handle)).toEqual({ kind: 'create' });
    });
  });
});
