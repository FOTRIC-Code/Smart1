/**
 * Single source of truth for the phone shell (checklist M13).
 *
 * Width: mobile is `max-width: 767px` (narrower than 768px). CSS must not
 * repeat that query. `bindBreakpoint()` listens with matchMedia and toggles
 * `is-mobile` on `<html>`. Mobile rules live under `html.is-mobile`.
 *
 * Landscape: `is-mobile-landscape` is set when the viewport is landscape and
 * shorter than 500px (`max-height: 499px`). A phone turned sideways is often
 * wider than 767px (for example 844×390), so the compact shell — store
 * `isMobile`, header, bottom nav — is on when either query matches.
 *
 * Heights written here, not in a second media query:
 *   --header-height       48px on the compact shell, otherwise the theme token
 *   --bottom-nav-height   56px on the compact shell, otherwise 0
 *   --vv-height           visible viewport height in px (visualViewport)
 *   --vv-offset-top       visualViewport offset, so the shell stays on screen
 * Safe-area insets (--safe-top/right/bottom/left) are defined in
 * `theme/styles/shell.less` and are not a breakpoint.
 *
 * Do not size the shell with 100dvh. In Chrome's device toolbar that unit is
 * taller than the emulated screen (Pixel 9 Pro / Pixel 9 Pro Fold), which
 * clips the bottom tab and the save/cancel row. CSS caps the shell at 100%
 * of the layout viewport; these variables track the visible area when the
 * browser toolbar or keyboard changes it.
 */
import { themeTokens } from './designSetting';

export const MOBILE_MAX = 767;
export const DESKTOP_MIN_WIDTH = MOBILE_MAX + 1;
export const MOBILE_LANDSCAPE_MAX_HEIGHT = 499;
export const MOBILE_HEADER_HEIGHT = 48;
export const BOTTOM_NAV_HEIGHT = 56;

export const MOBILE_MEDIA_QUERY = `(max-width: ${MOBILE_MAX}px)`;
export const MOBILE_LANDSCAPE_MEDIA_QUERY =
  `(orientation: landscape) and (max-height: ${MOBILE_LANDSCAPE_MAX_HEIGHT}px)`;

export interface BreakpointState {
  /** Viewport is narrower than 768px. */
  isMobileWidth: boolean;
  /** Landscape and height < 500. */
  isMobileLandscape: boolean;
  /** Compact shell: narrow width or short landscape. */
  isMobile: boolean;
}

export interface VisualViewportBox {
  height: number;
  offsetTop: number;
}

export function resolveBreakpoint(matchesMobileWidth: boolean, matchesMobileLandscape: boolean): BreakpointState {
  return {
    isMobileWidth: matchesMobileWidth,
    isMobileLandscape: matchesMobileLandscape,
    isMobile: matchesMobileWidth || matchesMobileLandscape,
  };
}

/**
 * Visible viewport box. Prefer visualViewport so a mobile toolbar or keyboard
 * does not leave the tab bar below the screen. Fall back to innerHeight.
 * Non-positive heights are rejected so a zero jsdom viewport cannot collapse the shell.
 */
export function readVisualViewportBox(
  view: { height: number; offsetTop: number } | null | undefined,
  innerHeight: number,
): VisualViewportBox | null {
  const useView = !!view && Number.isFinite(view.height) && view.height > 0;
  const height = useView ? view!.height : innerHeight;
  const offsetTop = useView && Number.isFinite(view!.offsetTop) ? view!.offsetTop : 0;
  if (!Number.isFinite(height) || height <= 0) return null;
  return {
    height: Math.round(height),
    offsetTop: Math.max(0, Math.round(offsetTop)),
  };
}

export function readBreakpoint(): BreakpointState {
  if (typeof window === 'undefined' || typeof window.matchMedia !== 'function') {
    return resolveBreakpoint(false, false);
  }
  return resolveBreakpoint(
    window.matchMedia(MOBILE_MEDIA_QUERY).matches,
    window.matchMedia(MOBILE_LANDSCAPE_MEDIA_QUERY).matches,
  );
}

/** Keep shell custom properties aligned with the `is-mobile` class. */
export function applyShellCssVariables(): void {
  if (typeof document === 'undefined') return;
  const root = document.documentElement;
  const mobile = root.classList.contains('is-mobile');
  root.style.setProperty(
    '--header-height',
    `${mobile ? MOBILE_HEADER_HEIGHT : themeTokens.layout.headerHeight}px`,
  );
  root.style.setProperty('--bottom-nav-height', `${mobile ? BOTTOM_NAV_HEIGHT : 0}px`);
}

/** Write the visible viewport size used by the phone shell. */
export function applyVisualViewportCssVariables(): void {
  if (typeof window === 'undefined' || typeof document === 'undefined') return;
  const box = readVisualViewportBox(window.visualViewport, window.innerHeight);
  if (!box) return;
  const root = document.documentElement;
  root.style.setProperty('--vv-height', `${box.height}px`);
  root.style.setProperty('--vv-offset-top', `${box.offsetTop}px`);
}

export function syncBreakpointDom(state: BreakpointState): void {
  if (typeof document === 'undefined') return;
  const root = document.documentElement;
  root.classList.toggle('is-mobile', state.isMobile);
  root.classList.toggle('is-mobile-landscape', state.isMobileLandscape);
  applyShellCssVariables();
  applyVisualViewportCssVariables();
}

function watchMedia(query: MediaQueryList, onChange: () => void): () => void {
  if (typeof query.addEventListener === 'function') {
    query.addEventListener('change', onChange);
    return () => query.removeEventListener('change', onChange);
  }
  query.addListener(onChange);
  return () => query.removeListener(onChange);
}

/** Subscribe to both media queries. Calls `onChange` once immediately. */
export function bindBreakpoint(onChange?: (state: BreakpointState) => void): () => void {
  const apply = () => {
    const state = readBreakpoint();
    syncBreakpointDom(state);
    onChange?.(state);
  };
  apply();
  if (typeof window === 'undefined' || typeof window.matchMedia !== 'function') {
    return () => undefined;
  }
  const stops = [MOBILE_MEDIA_QUERY, MOBILE_LANDSCAPE_MEDIA_QUERY].map((source) =>
    watchMedia(window.matchMedia(source), apply),
  );
  window.addEventListener('resize', apply);
  const viewport = window.visualViewport;
  viewport?.addEventListener('resize', apply);
  viewport?.addEventListener('scroll', apply);
  return () => {
    stops.forEach((stop) => stop());
    window.removeEventListener('resize', apply);
    viewport?.removeEventListener('resize', apply);
    viewport?.removeEventListener('scroll', apply);
  };
}
