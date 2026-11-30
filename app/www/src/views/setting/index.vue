<template>
  <div class="setting-page flex" :class="isMobile ? 'setting-page--mobile' : 'h-full'">
    <SettingGroupList v-if="isMobile && isSettingsRoot" />
    <template v-else>
    <div
      v-if="!isMobile"
      class="setting-menu bg-white flex flex-col separator-line-right"
      :style="{ width: `${sidebarWidth}px` }"
    >
      <div
        v-for="item in settingRoutes"
        :key="item.name"
        class="h-[48px] menu-list separator-line-bottom flex items-center px-[16px] cursor-pointer gap-[8px]"
        :class="{ 'active-menu': item.name === activeMenuName }"
        @click="handleClickMenu(item)"
      >
        <n-icon :size="16">
          <component :is="getMenuIcon(item.meta?.icon as string)" />
        </n-icon>
        <span class="text-[14px]">{{ menuTitle(item.meta?.title) }}</span>
      </div>
    </div>
    <div class="flex-1 min-h-0 overflow-hidden" :class="{ 'min-w-0 w-full h-full flex flex-col': isMobile }">
      <RouterView />
    </div>
    </template>
  </div>
</template>

<script lang="ts" setup>
  import { computed, watch } from 'vue';
  import { DESKTOP_SETTINGS_ENTRY, settingRoutes } from '@/routes';
  import { useRoute, useRouter } from 'vue-router';
  import { useI18n } from 'vue-i18n';
  import { translateRouteTitle } from '@/manager/i18n';
  import { themeTokens } from '@/theme/designSetting';
  import { useBreakpoint } from '@/composables/useBreakpoint';
  import SettingGroupList from './components/SettingGroupList.vue';
  import { settingMenuIcon } from './settingNav';

  const sidebarWidth = themeTokens.layout.sidebarWidth;
  const { locale } = useI18n({ useScope: 'global' });
  const { isMobile } = useBreakpoint();
  const route = useRoute();
  const router = useRouter();

  const isSettingsRoot = computed(() => route.name === 'setting_index' || route.path === '/setting/base');

  watch(isMobile, (mobile) => {
    if (mobile || route.path !== '/setting/base') return;
    void router.replace(DESKTOP_SETTINGS_ENTRY);
  });

  const activeMenuName = computed(() => {
    return route.meta.parentMenu || route.name;
  });

  const menuTitle = (title: unknown) => {
    void locale.value;
    return translateRouteTitle(title);
  };

  const getMenuIcon = (iconName: string) => settingMenuIcon(iconName);

  const handleClickMenu = (item: any) => {
    router.push({ name: item.name });
  };
</script>

<style lang="less" scoped>
  .menu-list {
    color: var(--color-text-muted);
    transition: all 0.2s;

    &:hover {
      color: var(--color-primary);
      background: rgba(15, 118, 110, 0.06);
    }

    &.active-menu {
      color: var(--color-primary);
      background: rgba(15, 118, 110, 0.1);
      font-weight: 600;
    }
  }

  .setting-page--mobile {
    min-width: 0;
    width: 100%;
    max-width: 100%;
  }
</style>
