<template>
  <div class="setting-group-list">
    <h1 class="group-heading">{{ pageTitle }}</h1>
    <div class="group-scroll">
      <button
        v-for="item in settingRoutes"
        :key="String(item.name)"
        type="button"
        class="group-item"
        @click="openGroup(item)"
      >
        <n-icon :size="20" aria-hidden="true">
          <component :is="settingMenuIcon(item.meta?.icon as string | undefined)" />
        </n-icon>
        <span class="group-label">{{ menuTitle(item.meta?.title) }}</span>
        <n-icon class="group-chevron" :size="18" aria-hidden="true">
          <ChevronForwardOutline />
        </n-icon>
      </button>
    </div>
  </div>
</template>

<script lang="ts" setup>
  import { computed } from 'vue';
  import type { RouteRecordRaw } from 'vue-router';
  import { useRouter } from 'vue-router';
  import { useI18n } from 'vue-i18n';
  import { ChevronForwardOutline } from '@vicons/ionicons5';
  import { settingRoutes } from '@/routes';
  import { translateRouteTitle } from '@/manager/i18n';
  import { settingMenuIcon } from '../settingNav';

  const router = useRouter();
  const { locale } = useI18n({ useScope: 'global' });

  const pageTitle = computed(() => {
    void locale.value;
    return translateRouteTitle('route.settings');
  });

  const menuTitle = (title: unknown) => {
    void locale.value;
    return translateRouteTitle(title);
  };

  function openGroup(item: RouteRecordRaw) {
    if (item.name) void router.push({ name: item.name });
  }
</script>

<style lang="less" scoped>
  .setting-group-list {
    display: flex;
    flex-direction: column;
    width: 100%;
    height: auto;
    flex: 1 1 0%;
    min-height: 0;
    min-width: 0;
    background: #fff;
  }

  .group-heading {
    margin: 0;
    padding: 16px 16px 8px;
    font-size: 18px;
    font-weight: 700;
    line-height: 26px;
    color: var(--color-text-heading);
  }

  .group-scroll {
    flex: 1;
    min-height: 0;
    overflow: auto;
  }

  .group-item {
    display: flex;
    align-items: center;
    gap: 12px;
    width: 100%;
    min-height: 48px;
    margin: 0;
    padding: 0 16px;
    border: 0;
    border-bottom: 1px solid #e5e7eb;
    background: #fff;
    color: var(--color-text-heading);
    font: inherit;
    font-size: 16px;
    text-align: left;
    cursor: pointer;

    &:active {
      background: rgba(15, 118, 110, 0.08);
    }
  }

  .group-label {
    flex: 1;
    min-width: 0;
  }

  .group-chevron {
    color: var(--color-text-secondary);
  }
</style>
