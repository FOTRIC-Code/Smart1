import type { GlobalThemeOverrides } from 'naive-ui';

// ---------------------------------------------------------------------------
// Theme Token Types
// ---------------------------------------------------------------------------

export interface ThemeTokens {
  layout: {
    headerHeight: number;
    sidebarWidth: number;
  };
  colors: {
    primary: string;
    primaryHover: string;
    primaryPressed: string;
    textBase: string;
    textSecondary: string;
    textMuted: string;
    textHeading: string;
    pageBackground: string;
    cardBackground: string;
    borderColor: string;
    borderColorLight: string;
    warning: string;
    darkBackground: string;
    shadowColor: string;
  };
  components: {
    button: { borderRadius: string };
  };
}

// ---------------------------------------------------------------------------
// Default theme tokens
// ---------------------------------------------------------------------------

export const themeTokens: ThemeTokens = {
  layout: {
    headerHeight: 64,
    sidebarWidth: 200,
  },
  colors: {
    primary: '#0f766e',
    primaryHover: '#0d9488',
    primaryPressed: '#115e59',
    textBase: '#44403c',
    textSecondary: '#78716c',
    textMuted: '#57534e',
    textHeading: '#1c1917',
    pageBackground: '#f3f1ec',
    cardBackground: '#fff',
    borderColor: '#e7e5e4',
    borderColorLight: '#f5f5f4',
    warning: '#c2410c',
    darkBackground: '#1c1917',
    shadowColor: '#dde0e0',
  },
  components: {
    button: { borderRadius: '8px' },
  },
};

// ---------------------------------------------------------------------------
// Naive UI theme overrides generator
// ---------------------------------------------------------------------------

export function generateNaiveOverrides(tokens: ThemeTokens): GlobalThemeOverrides {
  return {
    common: {
      primaryColor: tokens.colors.primary,
      primaryColorHover: tokens.colors.primaryHover,
      primaryColorPressed: tokens.colors.primaryPressed,
      primaryColorSuppl: tokens.colors.primary,
    },
    Checkbox: {
      colorChecked: tokens.colors.primary,
    },
    Button: {
      borderRadiusMedium: tokens.components.button.borderRadius,
      borderRadiusLarge: tokens.components.button.borderRadius,
      borderRadiusSmall: tokens.components.button.borderRadius,
    },
    LoadingBar: {
      colorLoading: tokens.colors.primary,
    },
  };
}

/** Touch size for phone controls. Applied only while the compact shell is on. */
export const MOBILE_CONTROL_HEIGHT = '44px';
export const MOBILE_CONTROL_FONT_SIZE = '16px';

/**
 * Desktop overrides plus phone control size. Switches, radios, and checkboxes
 * keep their drawn size; their hit area is expanded in mobile-controls.less.
 */
export function generateMobileNaiveOverrides(tokens: ThemeTokens): GlobalThemeOverrides {
  const base = generateNaiveOverrides(tokens);
  const controlSize = {
    heightSmall: MOBILE_CONTROL_HEIGHT,
    heightMedium: MOBILE_CONTROL_HEIGHT,
    heightLarge: MOBILE_CONTROL_HEIGHT,
    fontSizeSmall: MOBILE_CONTROL_FONT_SIZE,
    fontSizeMedium: MOBILE_CONTROL_FONT_SIZE,
    fontSizeLarge: MOBILE_CONTROL_FONT_SIZE,
  };
  return {
    ...base,
    Input: controlSize,
    InternalSelection: controlSize,
    Button: {
      ...base.Button,
      ...controlSize,
    },
    // Modal width and the close hit area live in mobile-controls.less. Card
    // modals set an inline width that theme tokens cannot override, and a
    // 44px closeSize paints a filled focus tile. Message max width is a theme
    // length, so it belongs here.
    Message: {
      maxWidth: 'calc(100vw - 32px)',
      minWidth: '0',
    },
  };
}

// ---------------------------------------------------------------------------
// Default export (backward-compatible)
// ---------------------------------------------------------------------------

const setting = {
  darkTheme: false,
  appTheme: '#2d8cf0',
};

export default setting;
