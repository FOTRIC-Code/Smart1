import { defineStore } from 'pinia';
import { computed } from 'vue';
import projectSetting from '@/manager/config/projectSetting';
import { readBreakpoint } from '@/theme/breakpoints';
import type { IHeaderSetting } from '/#/config';

const { navTheme, headerSetting, isPageAnimate, pageAnimateType } = projectSetting;

interface ProjectSettingState {
  navTheme: string;
  headerSetting: IHeaderSetting;
  isPageAnimate: boolean;
  pageAnimateType: string;
  isMobile: boolean;
}

export const useProjectSettingStore = defineStore({
  id: 'app-project-setting',
  state: (): ProjectSettingState => ({
    navTheme,
    isMobile: readBreakpoint().isMobile,
    headerSetting,
    isPageAnimate,
    pageAnimateType,
  }),
  actions: {
    setIsMobile(value: boolean): void {
      this.isMobile = value;
    },
  },
});

export function useProjectSetting() {
  const projectStore = useProjectSettingStore();

  const navTheme = computed(() => projectStore.navTheme);
  const isMobile = computed(() => projectStore.isMobile);
  const headerSetting = computed(() => projectStore.headerSetting);
  const isPageAnimate = computed(() => projectStore.isPageAnimate);
  const pageAnimateType = computed(() => projectStore.pageAnimateType);

  return {
    navTheme,
    isMobile,
    headerSetting,
    isPageAnimate,
    pageAnimateType,
  };
}
