import { describe, expect, it } from 'vitest';
import { isUpgradeBinFile, UPGRADE_FILE_ACCEPT } from './upgrade-file';

describe('upgrade file selection', () => {
  it('offers only bin files in the picker', () => {
    expect(UPGRADE_FILE_ACCEPT).toBe('.bin');
  });

  it('accepts a firmware bin name regardless of case', () => {
    expect(isUpgradeBinFile('parkia_cube_tiny_fw_V1.0.0.0.bin')).toBe(true);
    expect(isUpgradeBinFile('Firmware.BIN')).toBe(true);
    expect(isUpgradeBinFile('  C:\\updates\\fw.bin  ')).toBe(true);
  });

  it('rejects other packages and names that only contain bin', () => {
    expect(isUpgradeBinFile('update.img')).toBe(false);
    expect(isUpgradeBinFile('update.fw')).toBe(false);
    expect(isUpgradeBinFile('notes.bin.txt')).toBe(false);
    expect(isUpgradeBinFile('.bin')).toBe(false);
    expect(isUpgradeBinFile('')).toBe(false);
  });
});
