import { defineStore } from 'pinia';
import { computed } from 'vue';
import designSetting, { themeTokens, type ThemeTokens } from '@/theme/designSetting';
import i18n, { resolveLocale } from '@/manager/i18n';
import { LOCALE_I18N } from '@/data/storageKeys';
import { lighten } from '@/utils/index';

const { darkTheme, appTheme } = designSetting;

interface DesignSettingState {
  darkTheme: boolean;
  appTheme: string;
  locale: any;
}

export const useDesignSettingStore = defineStore({
  id: 'app-design-setting',
  state: (): DesignSettingState => ({
    darkTheme,
    appTheme,
    locale: resolveLocale(),
  }),
  getters: {
    getThemeTokens(): ThemeTokens {
      return {
        ...themeTokens,
        colors: {
          ...themeTokens.colors,
          primary: this.appTheme,
          primaryHover: lighten(this.appTheme, 6),
          primaryPressed: lighten(this.appTheme, 6),
        },
      };
    },
  },
  actions: {
    setLocale(value): void {
      if (!value) return;
      this.locale = value;
      sessionStorage.setItem(LOCALE_I18N, value);
      const i18nLocale = i18n.global.locale as { value: string } | string;
      if (typeof i18nLocale === 'object' && i18nLocale) {
        i18nLocale.value = value;
      } else {
        (i18n.global as any).locale = value;
      }
    },
  },
});

export function useDesignSetting() {
  const designStore = useDesignSettingStore();
  const getDarkTheme = computed(() => designStore.darkTheme);

  return {
    getDarkTheme,
  };
}
