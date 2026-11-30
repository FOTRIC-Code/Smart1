import { describe, expect, it } from 'vitest';
import { PLACEHOLDER_VIDEO, findVideoFillHost, fitVideoBox } from './frame';

describe('video frame', () => {
  it('uses the video pixel size when the area is large enough', () => {
    expect(fitVideoBox(640, 480, 1200, 800)).toEqual({ width: 640, height: 480 });
    expect(fitVideoBox(480, 640, 1200, 800)).toEqual({ width: 480, height: 640 });
  });

  it('shrinks a portrait frame to stay inside a short area', () => {
    const box = fitVideoBox(480, 640, 1168, 400);
    expect(box.width).toBeLessThanOrEqual(1168);
    expect(box.height).toBeLessThanOrEqual(400);
    expect(box.width / box.height).toBeCloseTo(480 / 640, 2);
  });

  it('falls back to the video size when no limit is given', () => {
    expect(fitVideoBox(320, 240, 0, 0)).toEqual({ width: 320, height: 240 });
  });

  it('does not upscale unless asked', () => {
    expect(fitVideoBox(320, 240, 1000, 800)).toEqual({ width: 320, height: 240 });
  });

  it('upscales to the largest full frame inside the area', () => {
    expect(fitVideoBox(640, 480, 1280, 960, { allowUpscale: true })).toEqual({ width: 1280, height: 960 });
    const box = fitVideoBox(100, 50, 300, 80, { allowUpscale: true });
    expect(box).toEqual({ width: 160, height: 80 });
    expect(box.width).toBeLessThanOrEqual(300);
    expect(box.height).toBeLessThanOrEqual(80);
  });

  it('keeps a portrait frame whole when upscaling into a wide short area', () => {
    const box = fitVideoBox(480, 640, 844, 390, { allowUpscale: true });
    expect(box.width).toBeLessThanOrEqual(844);
    expect(box.height).toBeLessThanOrEqual(390);
    expect(box.width / box.height).toBeCloseTo(480 / 640, 2);
  });

  it('fits the 4:3 placeholder into a fill slot without cropping', () => {
    const box = fitVideoBox(PLACEHOLDER_VIDEO.width, PLACEHOLDER_VIDEO.height, 343, 300);
    expect(box.width / box.height).toBeCloseTo(640 / 480, 2);
    expect(box.width).toBeLessThanOrEqual(343);
    expect(box.height).toBeLessThanOrEqual(300);
  });

  it('keeps the placeholder at intrinsic pixels when the parent is not a fill slot', () => {
    expect(fitVideoBox(PLACEHOLDER_VIDEO.width, PLACEHOLDER_VIDEO.height, 0, 0)).toEqual({
      width: 640,
      height: 480,
    });
  });

  it('walks ancestors to find the video fill slot', () => {
    const fill = { hasAttribute: (name: string) => name === 'data-video-fill', parentElement: null };
    const wrap = { hasAttribute: () => false, parentElement: fill };
    const root = { parentElement: wrap } as unknown as HTMLElement;
    expect(findVideoFillHost(root)).toBe(fill);
    expect(findVideoFillHost({ parentElement: wrap } as unknown as HTMLElement)).toBe(fill);
    expect(findVideoFillHost({ parentElement: { hasAttribute: () => false, parentElement: null } } as unknown as HTMLElement)).toBeNull();
  });
});
