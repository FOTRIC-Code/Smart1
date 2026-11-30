import { describe, expect, it } from 'vitest';
import {
  alarmDetailParts,
  defaultSearchRangeMs,
  fileNameFromPath,
  formatCapacityMb,
  formatTimestampUs,
  ftpRelFromRecordPath,
  ftpUrlFromRecordPath,
  msRangeToUs,
  normalizeStorageAttr,
  parseAlarmDataJson,
  storageAttrI18nKey,
  storageStatusI18nKey,
} from './storageDisplay';

describe('storageDisplay', () => {
  it('maps storage_info attr and status onto the web labels', () => {
    expect(normalizeStorageAttr(0)).toBe(0);
    expect(normalizeStorageAttr(1)).toBe(1);
    expect(normalizeStorageAttr(2)).toBe(1);
    expect(storageAttrI18nKey(0)).toBe('storage.attrRw');
    expect(storageAttrI18nKey(1)).toBe('storage.attrReadonly');
    expect(storageStatusI18nKey(0)).toBe('storage.statusNormal');
    expect(storageStatusI18nKey(1)).toBe('storage.statusUnformatted');
    expect(storageStatusI18nKey(2)).toBe('storage.statusError');
    expect(storageStatusI18nKey(3)).toBe('storage.statusError');
  });

  it('formats capacity in whole MB with thousand separators', () => {
    expect(formatCapacityMb(512)).toBe('512 MB');
    expect(formatCapacityMb(1536)).toBe('1,536 MB');
    expect(formatCapacityMb(20480)).toBe('20,480 MB');
    expect(formatCapacityMb(-1)).toBe('');
  });

  it('formats microsecond timestamps', () => {
    expect(formatTimestampUs(0)).toBe('');
    expect(formatTimestampUs(1_700_000_000_000_000)).toMatch(
      /^\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}$/
    );
  });

  it('takes the last path segment', () => {
    expect(fileNameFromPath('')).toBe('');
    expect(fileNameFromPath('/userdata/parkia/record/a/snapshot.jpg')).toBe('snapshot.jpg');
  });

  it('converts picker milliseconds to API microseconds', () => {
    expect(msRangeToUs(null)).toEqual({ start_us: 0, stop_us: 0 });
    expect(msRangeToUs([1_700_000_000_000, 1_700_000_001_000])).toEqual({
      start_us: 1_700_000_000_000_000,
      stop_us: 1_700_000_001_000_000,
    });
  });

  it('defaults search range to seven days', () => {
    const now = 1_700_000_000_000;
    expect(defaultSearchRangeMs(now)).toEqual([now - 7 * 24 * 60 * 60 * 1000, now]);
  });

  it('maps local record paths onto the device FTP root', () => {
    expect(ftpRelFromRecordPath('')).toBeNull();
    expect(ftpRelFromRecordPath('/tmp/snapshot.jpg')).toBeNull();
    expect(ftpRelFromRecordPath('/userdata/parkia/record/../etc/passwd')).toBeNull();
    expect(ftpRelFromRecordPath('/userdata/parkia/record')).toBe('/');
    expect(ftpRelFromRecordPath('/userdata/parkia/record/20261022/intrusion/12/snapshot.jpg')).toBe(
      '/20261022/intrusion/12/snapshot.jpg'
    );
    expect(
      ftpUrlFromRecordPath('/userdata/parkia/record/20261022/intrusion/12/snapshot.jpg', '192.168.1.100')
    ).toBe('ftp://192.168.1.100/20261022/intrusion/12/snapshot.jpg');
    expect(ftpUrlFromRecordPath('/tmp/x.jpg', '192.168.1.100')).toBeNull();
  });

  it('parses alarm data.json samples', () => {
    expect(parseAlarmDataJson('not json')).toBeNull();
    expect(
      parseAlarmDataJson(
        '{"type":2,"samples":[{"t_us":1700000000000000,"motion_level":7}]}'
      )
    ).toEqual({
      type: 2,
      samples: [{ t_us: 1700000000000000, motion_level: 7 }],
    });
    expect(
      parseAlarmDataJson('{"type":3,"samples":[{"t_us":1700000000000000,"max":38.5}]}')
    ).toEqual({
      type: 3,
      samples: [{ t_us: 1700000000000000, max: 38.5 }],
    });
    expect(
      parseAlarmDataJson(
        '{"type":2,"samples":[{"t_us":1700000000000000,"max":null,"min":null,"motion_level":7}]}'
      )
    ).toEqual({
      type: 2,
      samples: [{ t_us: 1700000000000000, max: null, min: null, motion_level: 7 }],
    });
  });

  it('summarizes alarm_info by type', () => {
    expect(alarmDetailParts({ motion_level: 2, message: 'intrusion alarm' }, 2)).toEqual([
      { key: 'motionLevel', value: '2' },
      { key: 'message', value: 'intrusion alarm' },
    ]);
    expect(alarmDetailParts({ temperature: 42.36, threshold: 38 }, 3)).toEqual([
      { key: 'temperature', value: '42.4' },
      { key: 'threshold', value: '38.0' },
    ]);
    expect(alarmDetailParts({ temperature: 40, baseline: 35, slope: 0.12 }, 4)).toEqual([
      { key: 'temperature', value: '40.0' },
      { key: 'baseline', value: '35.0' },
      { key: 'slope', value: '0.120' },
    ]);
  });
});
