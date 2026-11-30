/** 视频组件内置的操作。页面只选择显示哪些，点击行为留在组件里。 */
export const WEBRTC_ACTIONS = ['shutter'] as const;

export type WebRTCAction = (typeof WEBRTC_ACTIONS)[number];

export const WEBRTC_ACTION_BAR_HEIGHT = {
  desktop: 36,
  mobile: 44,
} as const;

export interface WebRTCActionText {
  label: string;
  done: string;
  failed: string;
}

const ACTION_TEXT: Record<WebRTCAction, WebRTCActionText> = {
  shutter: {
    label: 'common.shutter',
    done: 'thermal.correctionDone',
    failed: 'thermal.correctionFailed',
  },
};

/** 丢掉未知名字，并按组件内固定顺序排列。 */
export function normalizeWebRTCActions(input: readonly unknown[] | null | undefined): WebRTCAction[] {
  const requested = new Set<WebRTCAction>();
  for (const item of input ?? []) {
    if (typeof item === 'string' && (WEBRTC_ACTIONS as readonly string[]).includes(item)) {
      requested.add(item as WebRTCAction);
    }
  }
  return WEBRTC_ACTIONS.filter((action) => requested.has(action));
}

export function webRTCActionText(action: WebRTCAction): WebRTCActionText {
  return ACTION_TEXT[action];
}

/** 操作条占掉的高度。横屏浮在画面上时不占布局高度。 */
export function actionBarReserve(
  actions: readonly WebRTCAction[],
  options: { mobile: boolean; overlay: boolean }
): number {
  if (actions.length === 0 || options.overlay) return 0;
  return options.mobile ? WEBRTC_ACTION_BAR_HEIGHT.mobile : WEBRTC_ACTION_BAR_HEIGHT.desktop;
}
