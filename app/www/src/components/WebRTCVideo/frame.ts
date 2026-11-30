/** 控件尺寸按视频原始宽高适配，放不进区域时缩小，不裁切。 */

export interface FrameBox {
  width: number;
  height: number;
}

export interface FitVideoOptions {
  /** 为 true 时可以放大到超过视频像素，以铺满限制框，仍保持完整画面。 */
  allowUpscale?: boolean;
}

/** 首帧到达前使用的占位宽高（4:3）。 */
export const PLACEHOLDER_VIDEO = { width: 640, height: 480 };

/**
 * 以视频像素为基准。限制为 0 时用视频本身的边长。
 * 默认不会放大到超过视频大小；`allowUpscale` 时放大到限制框内的最大完整画面。
 */
export function fitVideoBox(
  videoWidth: number,
  videoHeight: number,
  maxWidth: number,
  maxHeight: number,
  options?: FitVideoOptions
): FrameBox {
  if (videoWidth <= 0 || videoHeight <= 0) {
    return { width: 0, height: 0 };
  }
  const limitW = maxWidth > 0 ? maxWidth : videoWidth;
  const limitH = maxHeight > 0 ? maxHeight : videoHeight;
  const scaleCap = options?.allowUpscale ? Number.POSITIVE_INFINITY : 1;
  const scale = Math.min(scaleCap, limitW / videoWidth, limitH / videoHeight);
  return {
    width: Math.max(1, Math.floor(videoWidth * scale)),
    height: Math.max(1, Math.floor(videoHeight * scale)),
  };
}

/** Walk ancestors so an overlay wrapper around the video still finds the fill slot. */
export function findVideoFillHost(el: HTMLElement | null | undefined): HTMLElement | null {
  let node = el?.parentElement ?? null;
  while (node) {
    if (node.hasAttribute('data-video-fill')) return node;
    node = node.parentElement;
  }
  return null;
}
