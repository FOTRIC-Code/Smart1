<template>
  <div :class="isMobile ? 'setting-actions' : desktopClass">
    <slot />
  </div>
</template>

<script lang="ts" setup>
  import { useBreakpoint } from '@/composables/useBreakpoint';

  defineOptions({
    name: 'SettingActions',
  });

  /**
   * `desktopClass` is the page's current button row, applied as-is.
   * On the phone shell the row is a full-width bar under the scrolling fields.
   * The bottom nav already includes the safe-area inset, so this bar does not.
   */
  defineProps<{
    desktopClass: string;
  }>();

  const { isMobile } = useBreakpoint();
</script>
