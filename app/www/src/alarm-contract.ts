export const alarmTriggerTypes = [
  2,
  3,
  4,
] as const;

export type AlarmTriggerType = (typeof alarmTriggerTypes)[number];
export type AlarmSensitivity = 0 | 1 | 2;
export type AlarmRecordDuration = 30 | 60;

export const NET_MAX_ALARM_REGIONS = 1;
export const NET_MAX_MARKER_POINTS = 10;

export interface AlarmRegionPoint {
  x: number;
  y: number;
}

export interface AlarmRegion {
  id: number;
  points: AlarmRegionPoint[];
}

export function normalizeAlarmRegions(value: unknown): AlarmRegion[] {
  if (!Array.isArray(value))
    return [];
  return value.slice(0, NET_MAX_ALARM_REGIONS).map((item, index) => {
    const row = item && typeof item === 'object' ? item as Record<string, unknown> : {};
    const id = typeof row.id === 'number' && Number.isFinite(row.id) ? row.id >>> 0 : index + 1;
    const points = Array.isArray(row.points) ? row.points : [];
    return {
      id,
      points: points.slice(0, NET_MAX_MARKER_POINTS).flatMap((point) => {
        if (!point || typeof point !== 'object')
          return [];
        const p = point as Record<string, unknown>;
        const x = typeof p.x === 'number' && Number.isFinite(p.x) ? Math.trunc(p.x) : null;
        const y = typeof p.y === 'number' && Number.isFinite(p.y) ? Math.trunc(p.y) : null;
        if (x === null || y === null)
          return [];
        return [{ x: Math.max(0, Math.min(65535, x)), y: Math.max(0, Math.min(65535, y)) }];
      }),
    };
  });
}

export function isAlarmSensitivity(value: unknown): value is AlarmSensitivity {
  return value === 0 || value === 1 || value === 2;
}

export function isAlarmRecordDuration(value: unknown): value is AlarmRecordDuration {
  return value === 30 || value === 60;
}

export function normalizeAlarmSensitivity(value: unknown): AlarmSensitivity {
  return isAlarmSensitivity(value) ? value : 1;
}

export function normalizeAlarmRecordDuration(value: unknown): AlarmRecordDuration {
  return isAlarmRecordDuration(value) ? value : 30;
}

export function alarmTriggerPath(type: AlarmTriggerType): string {
  return `/alarm/triggers/${type}`;
}

export function alarmSchedulePath(type: AlarmTriggerType): string {
  return `/alarm/schedule/${type}`;
}

/** Wire value of alarm_schedule.days[].weekday. */
export enum Weekday {
  Monday = 1,
  Tuesday = 2,
  Wednesday = 3,
  Thursday = 4,
  Friday = 5,
  Saturday = 6,
  Sunday = 7,
}

export const weekdays = [
  Weekday.Monday,
  Weekday.Tuesday,
  Weekday.Wednesday,
  Weekday.Thursday,
  Weekday.Friday,
  Weekday.Saturday,
  Weekday.Sunday,
] as const;

export const weekdayWorkdays = [
  Weekday.Monday,
  Weekday.Tuesday,
  Weekday.Wednesday,
  Weekday.Thursday,
  Weekday.Friday,
] as const;

export const weekdayWeekend = [Weekday.Saturday, Weekday.Sunday] as const;

export function isWeekday(value: unknown): value is Weekday {
  return weekdays.some((day) => day === value);
}

export interface AlarmPeriod {
  start_time: string; // HH:mm:ss
  end_time: string; // HH:mm:ss
}

export interface AlarmDaySchedule {
  weekday: Weekday;
  periods: AlarmPeriod[];
}

export interface AlarmSchedule {
  days: AlarmDaySchedule[];
}

/**
 * Normalizes AlarmSchedule input.
 * Wire: { days: [{ weekday, periods: [{ start_time, end_time }] }] }
 */
export function normalizeAlarmSchedule(data: any): AlarmSchedule {
  const result: AlarmSchedule = { days: [] };
  const sourceDays = data && Array.isArray(data.days) ? data.days : [];

  weekdays.forEach((weekday) => {
    const day = sourceDays.find((d: any) => d?.weekday === weekday);
    result.days.push({
      weekday,
      periods: Array.isArray(day?.periods)
        ? day.periods.map((p: any) => ({
            start_time: p.start_time || '00:00:00',
            end_time: p.end_time || '23:59:59',
          }))
        : [],
    });
  });

  return result;
}

export function validateAlarmPeriod(period: AlarmPeriod): string | null {
  const parse = (t: string, allow24End: boolean): number | null => {
    const m = /^(\d{2}):(\d{2}):(\d{2})$/.exec(t);
    if (!m) return null;
    const h = Number(m[1]);
    const mm = Number(m[2]);
    const s = Number(m[3]);
    if (!Number.isFinite(h) || !Number.isFinite(mm) || !Number.isFinite(s)) return null;
    if (mm < 0 || mm > 59 || s < 0 || s > 59) return null;
    if (h === 24) {
      if (!allow24End || mm !== 0 || s !== 0) return null;
      return 24 * 3600;
    }
    if (h < 0 || h > 23) return null;
    return h * 3600 + mm * 60 + s;
  };

  const start = parse(period.start_time, false);
  const end = parse(period.end_time, true);
  if (start == null) return 'Invalid start time';
  if (end == null) return 'Invalid end time';
  if (start >= end) return 'Start must be before end';

  return null;
}

export function validateAlarmSchedule(schedule: AlarmSchedule): string | null {
  if (!schedule || !Array.isArray(schedule.days) ||
      schedule.days.length < 0 || schedule.days.length > weekdays.length) {
    return 'Invalid schedule days';
  }
  const seen = new Set<Weekday>();
  for (const day of schedule.days) {
    if (!isWeekday(day.weekday) || seen.has(day.weekday)) {
      return 'Invalid weekday';
    }
    seen.add(day.weekday);
    if (!Array.isArray(day.periods) || day.periods.length > ALARM_SCHEDULE_MAX_PERIODS) {
      return 'Invalid periods';
    }
    for (const p of day.periods) {
      const err = validateAlarmPeriod(p);
      if (err) return err;
    }
  }
  return null;
}

export const ALARM_DAY_SECONDS = 24 * 3600;
export const ALARM_SCHEDULE_MAX_PERIODS = 8;
export const ALARM_SCHEDULE_SNAP_SECONDS = 15 * 60;
export const ALARM_SCHEDULE_MIN_PERIOD_SECONDS = 15 * 60;

function pad2(value: number): string {
  return String(value).padStart(2, '0');
}

/** 23:59:59 and 24:00:00 both map to end-of-day so a full-day bar fills the track. */
export function alarmTimeToSeconds(time: string): number {
  const m = /^(\d{2}):(\d{2}):(\d{2})$/.exec(time);
  if (!m) return 0;
  const h = Number(m[1]);
  const mm = Number(m[2]);
  const s = Number(m[3]);
  if (h === 24 && mm === 0 && s === 0) return ALARM_DAY_SECONDS;
  if (h === 23 && mm === 59 && s === 59) return ALARM_DAY_SECONDS;
  if (!Number.isFinite(h) || !Number.isFinite(mm) || !Number.isFinite(s)) return 0;
  return Math.max(0, Math.min(ALARM_DAY_SECONDS, h * 3600 + mm * 60 + s));
}

export function secondsToAlarmTime(seconds: number): string {
  const sec = Math.max(0, Math.min(ALARM_DAY_SECONDS, Math.round(seconds)));
  if (sec >= ALARM_DAY_SECONDS) return '23:59:59';
  const h = Math.floor(sec / 3600);
  const m = Math.floor((sec % 3600) / 60);
  const s = sec % 60;
  return `${pad2(h)}:${pad2(m)}:${pad2(s)}`;
}

export function snapAlarmSeconds(seconds: number): number {
  const step = ALARM_SCHEDULE_SNAP_SECONDS;
  return Math.max(0, Math.min(ALARM_DAY_SECONDS, Math.round(seconds / step) * step));
}

export function alarmPeriodRange(period: AlarmPeriod): { start: number; end: number } {
  const start = alarmTimeToSeconds(period.start_time);
  const end = alarmTimeToSeconds(period.end_time);
  return { start, end: Math.max(start, end) };
}

export function alarmNeighborLimits(
  periods: AlarmPeriod[],
  index: number,
): { minStart: number; maxEnd: number } {
  const { start, end } = alarmPeriodRange(periods[index] || { start_time: '00:00:00', end_time: '00:00:00' });
  let minStart = 0;
  let maxEnd = ALARM_DAY_SECONDS;
  periods.forEach((period, i) => {
    if (i === index) return;
    const range = alarmPeriodRange(period);
    if (range.end <= start) minStart = Math.max(minStart, range.end);
    if (range.start >= end) maxEnd = Math.min(maxEnd, range.start);
  });
  return { minStart, maxEnd };
}

export function alarmCreateLimits(
  periods: AlarmPeriod[],
  seconds: number,
): { minStart: number; maxEnd: number } | null {
  let minStart = 0;
  let maxEnd = ALARM_DAY_SECONDS;
  for (const period of periods) {
    const range = alarmPeriodRange(period);
    if (seconds >= range.start && seconds <= range.end) return null;
    if (range.end <= seconds) minStart = Math.max(minStart, range.end);
    if (range.start >= seconds) maxEnd = Math.min(maxEnd, range.start);
  }
  return { minStart, maxEnd };
}

export function clampAlarmPeriod(
  start: number,
  end: number,
  minStart: number,
  maxEnd: number,
): { start: number; end: number } {
  const minLen = ALARM_SCHEDULE_MIN_PERIOD_SECONDS;
  const lo = Math.max(0, minStart);
  const hi = Math.min(ALARM_DAY_SECONDS, maxEnd);
  if (hi - lo < minLen) return { start: lo, end: hi };
  let nextStart = Math.min(Math.max(start, lo), hi - minLen);
  let nextEnd = Math.max(Math.min(end, hi), lo + minLen);
  if (nextEnd - nextStart < minLen) nextEnd = nextStart + minLen;
  if (nextEnd > hi) {
    nextEnd = hi;
    nextStart = Math.max(lo, nextEnd - minLen);
  }
  return { start: nextStart, end: nextEnd };
}

export function moveAlarmPeriod(
  start: number,
  end: number,
  newStart: number,
  minStart: number,
  maxEnd: number,
): { start: number; end: number } {
  const duration = Math.max(end - start, ALARM_SCHEDULE_MIN_PERIOD_SECONDS);
  const lo = Math.max(0, minStart);
  const hi = Math.min(ALARM_DAY_SECONDS, maxEnd);
  const nextStart = Math.min(Math.max(newStart, lo), Math.max(lo, hi - duration));
  return { start: nextStart, end: Math.min(hi, nextStart + duration) };
}

export type AlarmTrackHit =
  | { kind: 'create' }
  | { kind: 'move' | 'resize-start' | 'resize-end'; index: number };

export function hitAlarmPeriod(
  periods: AlarmPeriod[],
  seconds: number,
  handleSeconds: number,
): AlarmTrackHit {
  const handle = Math.max(1, handleSeconds);
  for (let index = 0; index < periods.length; index += 1) {
    const { start, end } = alarmPeriodRange(periods[index]);
    if (seconds < start || seconds > end) continue;
    const width = end - start;
    if (width <= handle * 2) {
      return { kind: seconds < start + width / 2 ? 'resize-start' : 'resize-end', index };
    }
    if (seconds <= start + handle) return { kind: 'resize-start', index };
    if (seconds >= end - handle) return { kind: 'resize-end', index };
    return { kind: 'move', index };
  }
  return { kind: 'create' };
}
