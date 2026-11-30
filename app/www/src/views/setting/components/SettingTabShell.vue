<template>
  <div
    class="w-full min-h-0 flex flex-col flex-1"
    :class="isMobile ? 'setting-tab-shell--mobile' : 'h-full'"
  >
    <div v-if="isMobile" class="mobile-tab-bar">
      <button type="button" class="back-btn" :aria-label="t('common.back')" @click="goGroupList">
        <n-icon :size="22" aria-hidden="true">
          <ChevronBackOutline />
        </n-icon>
      </button>
      <h2 class="mobile-group-title">{{ sectionTitle }}</h2>
    </div>
    <h2 v-else class="setting-page-title">{{ sectionTitle }}</h2>
    <div
      class="tab bg-white flex items-end"
      :class="isMobile ? 'tab--mobile' : 'pl-[40px] pr-[20px] h-[48px]'"
    >
      <n-tabs type="line" animated v-model:value="tabActive" :key="String(locale)">
        <n-tab
          :name="item.name"
          :tab="translateRouteTitle(item.meta.title)"
          v-for="item in tabs"
          :key="`${String(locale)}-${String(item.name)}`"
          @click="handleClickTabItem(item)"
        />
      </n-tabs>
    </div>
    <div
      class="flex-1"
      :class="isMobile ? 'setting-shell-pane min-h-0 min-w-0 flex flex-col overflow-hidden' : 'min-h-0 overflow-x-hidden overflow-y-auto'"
    >
      <RouterView />
    </div>
  </div>
</template>

<script lang="ts" setup>
  import { settingRoutes } from '@/routes';
  import { computed, ref, watch } from 'vue';
  import { useRoute, useRouter } from 'vue-router';
  import { useI18n } from 'vue-i18n';
  import { ChevronBackOutline } from '@vicons/ionicons5';
  import { translateRouteTitle } from '@/manager/i18n';
  import { useBreakpoint } from '@/composables/useBreakpoint';

  const { locale, t } = useI18n({ useScope: 'global' });
  const { isMobile } = useBreakpoint();
  const route = useRoute();
  const router = useRouter();
  const tabActive = ref<string>(route.name as string);

  const parentRoute = computed(() => {
    const parentMenu = route.meta.parentMenu;
    return settingRoutes.find((v) => v.name === parentMenu);
  });

  const sectionTitle = computed(() => {
    void locale.value;
    return translateRouteTitle(parentRoute.value?.meta?.title);
  });

  const tabs = computed(() => parentRoute.value?.children || []);

  watch(
    () => route.name,
    (name) => {
      if (name) tabActive.value = name as string;
    }
  );

  const handleClickTabItem = (item: any) => {
    router.push({ name: item.name });
  };

  function goGroupList() {
    void router.push('/setting/base');
  }
</script>

<style lang="less" scoped>
  /* 设置页标题：上 20px、左 40px、18px 加粗、行高 26px */
  .setting-page-title {
    margin: 0;
    padding: 20px 20px 0 40px;
    font-size: 18px;
    font-weight: 700;
    line-height: 26px;
    background: #fff;
  }

  .setting-tab-shell--mobile {
    /* Tailwind `.flex` is !important; grid keeps the title and tabs out of the scroller. */
    display: grid !important;
    grid-template-rows: auto auto minmax(0, 1fr);
    flex: 1 1 auto;
    width: 100%;
    max-width: 100%;
    height: 100% !important;
    max-height: 100%;
    min-width: 0;
    min-height: 0;
    overflow: hidden;
  }

  .mobile-tab-bar {
    display: flex;
    align-items: center;
    gap: 4px;
    min-height: 48px;
    padding: 0 16px 0 4px;
    background: #fff;
  }

  .back-btn {
    display: inline-flex;
    align-items: center;
    justify-content: center;
    width: 44px;
    height: 44px;
    min-width: 44px;
    min-height: 44px;
    margin: 0;
    padding: 0;
    border: 0;
    background: transparent;
    color: var(--color-text-heading);
    cursor: pointer;
  }

  .mobile-group-title {
    margin: 0;
    min-width: 0;
    font-size: 16px;
    font-weight: 700;
    line-height: 1.3;
  }

  .tab--mobile {
    align-items: stretch;
    box-sizing: border-box;
    width: 100%;
    min-width: 0;
    height: auto;
    min-height: 44px;
    padding: 0 16px;
    overflow-x: auto;

    :deep(.n-tabs) {
      width: 100%;
      min-width: 0;
    }

    :deep(.n-tabs-nav),
    :deep(.n-tabs-nav-scroll-content),
    :deep(.n-tabs-tab) {
      min-height: 44px;
    }

    :deep(.n-tabs-tab) {
      display: inline-flex;
      align-items: center;
      height: 44px;
      min-width: 44px;
      font-size: 14px;
    }

    :deep(.n-tabs-tab-pad) {
      width: 12px;
    }
  }
</style>
