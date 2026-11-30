import { describe, expect, it } from 'vitest';
import enRoute from './en-US/route';
import enStorage from './en-US/storage';
import zhRoute from './zh-CN/route';
import zhStorage from './zh-CN/storage';

describe('storage i18n', () => {
  it('keeps zh/en storage keys in sync', () => {
    expect(Object.keys(zhStorage).sort()).toEqual(Object.keys(enStorage).sort());
  });

  it('drops redundant attr and unused HDD status labels', () => {
    expect(zhStorage).not.toHaveProperty('attrRedundant');
    expect(zhStorage).not.toHaveProperty('statusSmart');
    expect(zhStorage).not.toHaveProperty('statusMismatch');
    expect(zhStorage).not.toHaveProperty('statusSleep');
    expect(zhStorage).not.toHaveProperty('statusOffline');
    expect(zhStorage.attrRw).toBe('读写');
    expect(zhStorage.attrReadonly).toBe('只读');
    expect(zhStorage.statusNormal).toBe('正常');
    expect(zhStorage.statusUnformatted).toBe('未格式化');
    expect(zhStorage.statusError).toBe('错误');
  });

  it('covers storage route titles', () => {
    expect(zhRoute.storage).toBe('存储管理');
    expect(zhRoute.hddManagement).toBe('硬盘管理');
    expect(zhRoute.alarmSearch).toBe('报警检索');
    expect(zhStorage.alarmId).toBe('编号');
    expect(enStorage.alarmId).toBe('ID');
    expect(enRoute.storage).toBe('Storage');
    expect(enRoute.hddManagement).toBe('HDD');
    expect(enRoute.alarmSearch).toBe('Alarm Search');
  });
});
