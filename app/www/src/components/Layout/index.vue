<template>
  <div
    v-if="isMobile"
    class="mobile-shell"
    :class="{
      'layout--immersive': immersiveLandscape,
      'layout--compact': compactLandscape,
      'layout-default-background': getDarkTheme === false,
    }"
  >
    <header class="mobile-shell-top">
      <PageHeader :inverted="inverted" />
    </header>
    <main class="mobile-shell-main">
      <MainView />
    </main>
    <BottomNav />
  </div>
  <n-layout
    v-else
    class="layout"
    :position="fixedMenu"
    has-sider
  >
    <n-layout :inverted="inverted">
      <n-layout-header :inverted="getHeaderInverted" :position="fixedHeader">
        <PageHeader :inverted="inverted" />
      </n-layout-header>
      <div class="flex-1 overflow-hidden" :class="{ 'layout-default-background': getDarkTheme === false }">
        <MainView />
      </div>
    </n-layout>
  </n-layout>
</template>

<script lang="ts" setup>
  import { unref, computed } from 'vue';
  import { useRoute } from 'vue-router';
  import { MainView } from './components/Main';
  import { PageHeader } from './components/Header';
  import { BottomNav } from './components/BottomNav';
  import { useProjectSetting } from '@/data/stores/projectSetting';
  import { useDesignSetting } from '@/data/stores/designSetting';
  import { useBreakpoint } from '@/composables/useBreakpoint';

  const { getDarkTheme } = useDesignSetting();
  const { navTheme, headerSetting } = useProjectSetting();
  const { isMobile, isMobileLandscape } = useBreakpoint();
  const route = useRoute();

  /** Live (and any route that opts in) hides the shell while the phone is sideways. */
  const immersiveLandscape = computed(
    () =>
      isMobileLandscape.value &&
      route.matched.some((record) => record.meta.immersiveLandscape === true)
  );

  /** Preview settings pages hide the bottom nav while the phone is sideways. */
  const compactLandscape = computed(
    () =>
      isMobileLandscape.value &&
      route.matched.some((record) => record.meta.compactLandscape === true)
  );

  const fixedHeader = computed(() => {
    const { fixed } = unref(headerSetting);
    return fixed ? 'absolute' : 'static';
  });

  const fixedMenu = computed(() => {
    const { fixed } = unref(headerSetting);
    return fixed ? 'absolute' : 'static';
  });

  const inverted = computed(() => {
    return ['dark', 'header-dark'].includes(unref(navTheme));
  });

  const getHeaderInverted = computed(() => {
    return ['light', 'header-dark'].includes(unref(navTheme)) ? unref(inverted) : !unref(inverted);
  });

</script>

<style lang="less">
  .n-layout-scroll-container {
    display: flex;
    flex-direction: column;
  }
</style>
<style lang="less" scoped>
  .layout {
    display: flex;
    flex-direction: row;
    flex: auto;

    &-default-background {
      background: var(--color-page-bg);
    }

    .n-layout-header.n-layout-header--absolute-positioned {
      z-index: 11;
      position: relative;
    }
  }
</style>
