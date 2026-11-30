import { StorageAttr, StorageStatus } from '../data/enums';

/** Wire attr: 0=rw, 1=readonly. Legacy firmware sent 2=readonly. */
export function normalizeStorageAttr(attr: number): StorageAttr {
  if (attr === StorageAttr.ReadOnly || attr === 2) return StorageAttr.ReadOnly;
  return StorageAttr.ReadWrite;
}

export function storageAttrI18nKey(attr: number): string {
  return normalizeStorageAttr(attr) === StorageAttr.ReadOnly
    ? 'storage.attrReadonly'
    : 'storage.attrRw';
}

export function storageStatusI18nKey(status: number): string {
  if (status === StorageStatus.Normal) return 'storage.statusNormal';
  if (status === StorageStatus.Unformatted) return 'storage.statusUnformatted';
  return 'storage.statusError';
}

export function formatCapacityMb(mb: number): string {
  if (!Number.isFinite(mb) || mb < 0) return '';
  return `${Math.round(mb).toLocaleString('en-US')} MB`;
}

export function formatTimestampUs(us: number): string {
  if (!us) return '';
  const date = new Date(us / 1000);
  if (Number.isNaN(date.getTime())) return '';
  const pad = (value: number) => String(value).padStart(2, '0');
  return `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())} ${pad(
    date.getHours()
  )}:${pad(date.getMinutes())}:${pad(date.getSeconds())}`;
}

export const ALARM_RECORD_ROOT = '/userdata/parkia/record';

export function fileNameFromPath(path: string): string {
  if (!path) return '';
  const parts = path.split('/').filter(Boolean);
  return parts[parts.length - 1] || path;
}

/** Local record path → FTP path under the device FTP root. */
export function ftpRelFromRecordPath(absPath: string): string | null {
  if (!absPath || absPath.includes('..')) return null;
  if (absPath === ALARM_RECORD_ROOT) return '/';
  const prefix = `${ALARM_RECORD_ROOT}/`;
  if (!absPath.startsWith(prefix)) return null;
  return absPath.slice(ALARM_RECORD_ROOT.length);
}

export function ftpHostFromLocation(
  hostname = globalThis.location?.hostname ?? '',
  devUrl = import.meta.env.VITE_GLOB_API_WEBRTC_URL as string | undefined,
  prod = import.meta.env.PROD
): string {
  if (!prod && devUrl) {
    try {
      return new URL(devUrl).hostname || hostname;
    } catch {
      return hostname;
    }
  }
  return hostname;
}

/** Device FTP URL for a local record file. Not an HTTP API. */
export function ftpUrlFromRecordPath(
  absPath: string,
  host = ftpHostFromLocation(),
  port = 21
): string | null {
  const rel = ftpRelFromRecordPath(absPath);
  if (!rel || !host) return null;
  const path = rel.startsWith('/') ? rel : `/${rel}`;
  const portPart = port === 21 ? '' : `:${port}`;
  return `ftp://${host}${portPart}${path}`;
}

export interface AlarmDataSample {
  t_us: number;
  max?: number | null;
  min?: number | null;
  motion_level?: number;
}

export interface AlarmDataFile {
  type: number;
  samples: AlarmDataSample[];
}

function asFiniteNumber(value: unknown): number | null {
  if (typeof value !== 'number' || !Number.isFinite(value)) return null;
  return value;
}

export function parseAlarmDataJson(text: string): AlarmDataFile | null {
  try {
    const obj = JSON.parse(text) as { type?: unknown; samples?: unknown };
    if (!obj || typeof obj !== 'object') return null;
    const rawSamples = Array.isArray(obj.samples) ? obj.samples : [];
    const samples: AlarmDataSample[] = [];
    for (const item of rawSamples) {
      if (!item || typeof item !== 'object') continue;
      const row = item as Record<string, unknown>;
      const tUs = asFiniteNumber(row.t_us);
      if (tUs == null) continue;
      const sample: AlarmDataSample = { t_us: tUs };
      if ('max' in row) sample.max = asFiniteNumber(row.max);
      if ('min' in row) sample.min = asFiniteNumber(row.min);
      if ('motion_level' in row) {
        const motion = asFiniteNumber(row.motion_level);
        sample.motion_level = motion == null ? 0 : motion;
      }
      samples.push(sample);
    }
    return {
      type: asFiniteNumber(obj.type) ?? 0,
      samples,
    };
  } catch {
    return null;
  }
}

export function msRangeToUs(range: [number, number] | null | undefined): {
  start_us: number;
  stop_us: number;
} {
  if (!range) return { start_us: 0, stop_us: 0 };
  return {
    start_us: Math.max(0, Math.floor(range[0] * 1000)),
    stop_us: Math.max(0, Math.floor(range[1] * 1000)),
  };
}

export function defaultSearchRangeMs(now = Date.now()): [number, number] {
  return [now - 7 * 24 * 60 * 60 * 1000, now];
}

function formatNumber(value: unknown, digits: number): string {
  if (typeof value !== 'number' || !Number.isFinite(value)) return '';
  return value.toFixed(digits);
}

/** Compact alarm_info text for the search table (labels added by the page). */
export function alarmDetailParts(
  info: Record<string, unknown> | undefined,
  alarmType: number
): { key: string; value: string }[] {
  const parts: { key: string; value: string }[] = [];
  if (!info) return parts;
  if (alarmType === 2 && info.motion_level != null) {
    parts.push({ key: 'motionLevel', value: String(info.motion_level) });
  }
  if (alarmType === 3) {
    const temperature = formatNumber(info.temperature, 1);
    const threshold = formatNumber(info.threshold, 1);
    if (temperature) parts.push({ key: 'temperature', value: temperature });
    if (threshold) parts.push({ key: 'threshold', value: threshold });
  }
  if (alarmType === 4) {
    const temperature = formatNumber(info.temperature, 1);
    const baseline = formatNumber(info.baseline, 1);
    const slope = formatNumber(info.slope, 3);
    if (temperature) parts.push({ key: 'temperature', value: temperature });
    if (baseline) parts.push({ key: 'baseline', value: baseline });
    if (slope) parts.push({ key: 'slope', value: slope });
  }
  if (typeof info.message === 'string' && info.message) {
    parts.push({ key: 'message', value: info.message });
  }
  return parts;
}
