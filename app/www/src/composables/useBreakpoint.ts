import { computed, ref } from 'vue';
import { useProjectSettingStore } from '@/data/stores/projectSetting';
import { bindBreakpoint } from '@/theme/breakpoints';

const isMobileWidth = ref(false);
const isMobileLandscape = ref(false);
let stopSync: (() => void) | null = null;

/** Start the matchMedia listener once, before the first navigation. */
export function startBreakpointSync(): void {
  if (stopSync) return;
  const settingStore = useProjectSettingStore();
  stopSync = bindBreakpoint((state) => {
    isMobileWidth.value = state.isMobileWidth;
    isMobileLandscape.value = state.isMobileLandscape;
    settingStore.setIsMobile(state.isMobile);
  });
}

if (import.meta.hot) {
  import.meta.hot.dispose(() => {
    stopSync?.();
    stopSync = null;
  });
}

/** Compact-shell flags. Width checks belong here, not in page components. */
export function useBreakpoint() {
  const settingStore = useProjectSettingStore();
  return {
    isMobile: computed(() => settingStore.isMobile),
    isMobileWidth: computed(() => isMobileWidth.value),
    isMobileLandscape: computed(() => isMobileLandscape.value),
  };
}
