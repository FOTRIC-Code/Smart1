<template>
  <RouterView>
    <template #default="{ Component, route }">
      <template v-if="mode === 'production'">
        <transition :name="getTransitionName" mode="out-in" appear>
          <component :is="Component" :key="route.fullPath" />
        </transition>
      </template>
      <component v-else :is="Component" :key="route.fullPath" />
    </template>
  </RouterView>
</template>

<script>
  import { defineComponent, computed, unref } from 'vue';
  import { useProjectSetting } from '@/data/stores/projectSetting';

  export default defineComponent({
    name: 'MainView',
    setup() {
      const { isPageAnimate, pageAnimateType } = useProjectSetting();

      const getTransitionName = computed(() => {
        return unref(isPageAnimate) ? unref(pageAnimateType) : '';
      });

      const mode = import.meta.env.MODE;
      return {
        getTransitionName,
        mode,
      };
    },
  });
</script>
