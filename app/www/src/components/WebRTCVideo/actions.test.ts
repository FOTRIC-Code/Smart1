import { describe, expect, it } from 'vitest';
import enCommon from '../../resource/i18n/en-US/common';
import zhCommon from '../../resource/i18n/zh-CN/common';
import enThermal from '../../resource/i18n/en-US/thermal';
import zhThermal from '../../resource/i18n/zh-CN/thermal';
import { actionBarReserve, normalizeWebRTCActions, webRTCActionText } from './actions';

describe('webrtc actions', () => {
  it('keeps only known actions in component order', () => {
    expect(normalizeWebRTCActions(['nope', 'shutter', 'shutter'])).toEqual(['shutter']);
    expect(normalizeWebRTCActions(undefined)).toEqual([]);
    expect(normalizeWebRTCActions(['capture'])).toEqual([]);
  });

  it('reserves a bar under the picture and none when the bar overlays', () => {
    expect(actionBarReserve(['shutter'], { mobile: false, overlay: false })).toBe(36);
    expect(actionBarReserve(['shutter'], { mobile: true, overlay: false })).toBe(44);
    expect(actionBarReserve(['shutter'], { mobile: true, overlay: true })).toBe(0);
    expect(actionBarReserve([], { mobile: false, overlay: false })).toBe(0);
  });

  it('names the shutter action inside the video component', () => {
    const text = webRTCActionText('shutter');
    expect(zhCommon.shutter).toBe('打挡片');
    expect(enCommon.shutter).toBe('Shutter');
    expect(text.label).toBe('common.shutter');
    expect(zhThermal.correctionDone).toBe('校正完成');
    expect(enThermal.correctionDone).toBe('Calibration done');
    expect(text.done).toBe('thermal.correctionDone');
    expect(text.failed).toBe('thermal.correctionFailed');
  });
});
