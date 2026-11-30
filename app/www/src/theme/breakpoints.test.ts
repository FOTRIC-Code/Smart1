import { describe, expect, it } from 'vitest';
import {
  BOTTOM_NAV_HEIGHT,
  DESKTOP_MIN_WIDTH,
  MOBILE_HEADER_HEIGHT,
  MOBILE_LANDSCAPE_MAX_HEIGHT,
  MOBILE_LANDSCAPE_MEDIA_QUERY,
  MOBILE_MAX,
  MOBILE_MEDIA_QUERY,
  readVisualViewportBox,
  resolveBreakpoint,
} from './breakpoints';

describe('breakpoints', () => {
  it('treats widths below 768px as the only mobile width', () => {
    expect(MOBILE_MAX).toBe(767);
    expect(DESKTOP_MIN_WIDTH).toBe(768);
    expect(MOBILE_MEDIA_QUERY).toBe('(max-width: 767px)');
    expect(MOBILE_HEADER_HEIGHT).toBe(48);
    expect(BOTTOM_NAV_HEIGHT).toBe(56);
  });

  it('treats short landscape as its own flag and still uses the compact shell', () => {
    expect(MOBILE_LANDSCAPE_MAX_HEIGHT).toBe(499);
    expect(MOBILE_LANDSCAPE_MEDIA_QUERY).toBe('(orientation: landscape) and (max-height: 499px)');
    expect(resolveBreakpoint(false, true)).toEqual({
      isMobileWidth: false,
      isMobileLandscape: true,
      isMobile: true,
    });
  });

  it('keeps a wide, tall viewport on the desktop shell', () => {
    expect(resolveBreakpoint(false, false)).toEqual({
      isMobileWidth: false,
      isMobileLandscape: false,
      isMobile: false,
    });
    expect(resolveBreakpoint(true, false).isMobile).toBe(true);
    expect(resolveBreakpoint(true, true)).toMatchObject({
      isMobileWidth: true,
      isMobileLandscape: true,
      isMobile: true,
    });
  });
});

describe('readVisualViewportBox', () => {
  it('uses the visual viewport when it has a positive height', () => {
    expect(readVisualViewportBox({ height: 921.4, offsetTop: 0 }, 1100)).toEqual({
      height: 921,
      offsetTop: 0,
    });
    expect(readVisualViewportBox({ height: 700.2, offsetTop: 48.6 }, 800)).toEqual({
      height: 700,
      offsetTop: 49,
    });
  });

  it('falls back to innerHeight when the visual viewport is missing or empty', () => {
    expect(readVisualViewportBox(null, 952.2)).toEqual({ height: 952, offsetTop: 0 });
    expect(readVisualViewportBox(undefined, 412)).toEqual({ height: 412, offsetTop: 0 });
    expect(readVisualViewportBox({ height: 0, offsetTop: 20 }, 922)).toEqual({
      height: 922,
      offsetTop: 0,
    });
  });

  it('rejects a non-positive viewport so the shell is not collapsed', () => {
    expect(readVisualViewportBox(null, 0)).toBeNull();
    expect(readVisualViewportBox({ height: Number.NaN, offsetTop: 0 }, -1)).toBeNull();
  });

  it('does not lift the shell with a negative offset', () => {
    expect(readVisualViewportBox({ height: 800, offsetTop: -12 }, 900)).toEqual({
      height: 800,
      offsetTop: 0,
    });
  });
});
