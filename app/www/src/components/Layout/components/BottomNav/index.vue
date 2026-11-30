<template>
  <nav class="bottom-nav" :aria-label="t('common.mainNav')">
    <button
      v-for="tab in tabs"
      :key="tab.id"
      type="button"
      class="bottom-nav-item"
      :class="{ 'is-active': isTabActive(tab) }"
      :aria-current="isTabActive(tab) ? 'page' : undefined"
      @click="onTab(tab)"
    >
      <n-icon :size="22" aria-hidden="true">
        <component :is="tab.icon" />
      </n-icon>
      <span class="bottom-nav-label">{{ t(tab.titleKey) }}</span>
    </button>
  </nav>
</template>

<script lang="ts" setup>
  import type { Component } from 'vue';
  import { useRoute, useRouter } from 'vue-router';
  import { useI18n } from 'vue-i18n';
  import { HomeOutline, SettingsOutline, VideocamOutline } from '@vicons/ionicons5';

  interface ShellTab {
    id: 'home' | 'live' | 'settings';
    titleKey: string;
    icon: Component;
    to: string;
    activeMenu: string;
    prefix: string;
  }

  const tabs: ShellTab[] = [
    {
      id: 'home',
      titleKey: 'route.home',
      icon: HomeOutline,
      to: '/home/index',
      activeMenu: 'home_index',
      prefix: '/home',
    },
    {
      id: 'live',
      titleKey: 'route.live',
      icon: VideocamOutline,
      to: '/live/index',
      activeMenu: 'live_index',
      prefix: '/live',
    },
    {
      id: 'settings',
      titleKey: 'route.settings',
      icon: SettingsOutline,
      to: '/setting/base',
      activeMenu: 'setting_index',
      prefix: '/setting',
    },
  ];

  const route = useRoute();
  const router = useRouter();
  const { t } = useI18n();

  function matchesPrefix(path: string, prefix: string) {
    return path === prefix || path.startsWith(`${prefix}/`);
  }

  function isTabActive(tab: ShellTab) {
    const activeMenu = route.meta.activeMenu;
    if (typeof activeMenu === 'string' && activeMenu === tab.activeMenu) return true;
    return matchesPrefix(route.path, tab.prefix);
  }

  function onTab(tab: ShellTab) {
    if (tab.id === 'settings') {
      if (route.path !== '/setting/base') void router.push('/setting/base');
      return;
    }
    if (route.path !== tab.to) void router.push(tab.to);
  }
</script>

<style lang="less" scoped>
  .bottom-nav {
    flex: 0 0 auto;
    display: flex;
    align-items: stretch;
    box-sizing: border-box;
    height: calc(var(--bottom-nav-height, 56px) + var(--safe-bottom, 0px));
    padding-bottom: var(--safe-bottom, 0px);
    background: #fff;
    border-top: 1px solid #e5e7eb;
    z-index: 12;
  }

  .bottom-nav-item {
    position: relative;
    flex: 1 1 0;
    display: flex;
    flex-direction: column;
    align-items: center;
    justify-content: center;
    gap: 2px;
    min-width: 0;
    min-height: 44px;
    margin: 0;
    padding: 4px 2px 6px;
    border: 0;
    background: transparent;
    color: var(--color-text-muted);
    font: inherit;
    cursor: pointer;

    &.is-active {
      color: var(--color-primary);
      font-weight: 600;

      &::before {
        content: '';
        position: absolute;
        top: 0;
        left: 18px;
        right: 18px;
        height: 2px;
        background: var(--color-primary);
      }
    }
  }

  .bottom-nav-label {
    display: block;
    width: 100%;
    max-width: 100%;
    overflow: hidden;
    font-size: 12px;
    line-height: 1.15;
    text-align: center;
    white-space: nowrap;
    text-overflow: ellipsis;
  }
</style>
