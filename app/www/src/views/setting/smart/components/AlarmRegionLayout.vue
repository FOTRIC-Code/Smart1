<template>
  <SettingPreviewLayout v-bind="attrs" variant="thermal">
    <template #preview>
      <WebRTCVideo :streamId="101">
        <template #overlay="{ scale, videoWidth, videoHeight }">
          <AlarmRegionMark
            ref="markRef"
            :model-value="modelValue"
            :drawing="drawing"
            :selected-id="selectedId"
            :scale="scale"
            :video-width="videoWidth"
            :video-height="videoHeight"
            @update:model-value="onRegionsChange"
            @update:drawing="drawing = $event"
            @update:selected-id="selectedId = $event"
            @update:draft-count="draftCount = $event"
          />
        </template>
      </WebRTCVideo>
    </template>
    <template #toolbar>
      <div class="region-toolbar">
        <button
          class="toolbar-btn"
          :class="{ 'is-active': drawing }"
          :disabled="!drawing && !canAdd"
          :title="canAdd || drawing ? $t('smart.regionHint') : $t('smart.regionLimit')"
          :aria-label="$t('smart.region')"
          type="button"
          @click="toggleDrawing"
        >
          <img src="@/resource/images/polygon.svg" class="w-[18px] h-[18px]" />
        </button>
        <button
          class="toolbar-btn"
          :disabled="!drawing || draftCount < minPoints"
          :title="$t('smart.regionFinish')"
          :aria-label="$t('smart.regionFinish')"
          type="button"
          @click="finishDrawing"
        >
          <n-icon :size="16">
            <CheckmarkOutline />
          </n-icon>
        </button>
        <button
          class="toolbar-btn"
          :disabled="selectedId == null || drawing"
          :title="$t('smart.regionDelete')"
          :aria-label="$t('smart.regionDelete')"
          type="button"
          @click="removeSelected"
        >
          <n-icon :size="16">
            <TrashOutline />
          </n-icon>
        </button>
      </div>
    </template>
    <slot />
    <template #actions>
      <slot name="actions" />
    </template>
  </SettingPreviewLayout>
</template>

<script lang="ts" setup>
  import { computed, ref, useAttrs, watch } from 'vue';
  import { useMessage } from 'naive-ui';
  import { useI18n } from 'vue-i18n';
  import { CheckmarkOutline, TrashOutline } from '@vicons/ionicons5';
  import { WebRTCVideo } from '@/components/WebRTCVideo';
  import { SettingPreviewLayout } from '@/components/SettingPreviewLayout';
  import type { AlarmRegion } from '@/alarm-contract';
  import { ALARM_REGION_MIN_POINTS, canAddAlarmRegion } from './alarm-region';
  import AlarmRegionMark from './AlarmRegionMark.vue';

  defineOptions({
    name: 'AlarmRegionLayout',
    inheritAttrs: false,
  });

  const props = defineProps<{
    modelValue: AlarmRegion[];
  }>();

  const emit = defineEmits<{
    (event: 'update:modelValue', value: AlarmRegion[]): void;
  }>();

  const attrs = useAttrs();
  const messageApi = useMessage();
  const { t } = useI18n();
  const markRef = ref<{ completeDraft: () => void } | null>(null);
  const drawing = ref(false);
  const selectedId = ref<number | null>(null);
  const draftCount = ref(0);
  const minPoints = ALARM_REGION_MIN_POINTS;
  const canAdd = computed(() => canAddAlarmRegion(props.modelValue));

  watch(
    () => props.modelValue,
    (regions) => {
      if (selectedId.value != null && !regions.some((region) => region.id === selectedId.value)) {
        selectedId.value = null;
      }
    },
  );

  function onRegionsChange(value: AlarmRegion[]) {
    emit('update:modelValue', value);
  }

  function toggleDrawing() {
    if (drawing.value) {
      drawing.value = false;
      return;
    }
    if (!canAddAlarmRegion(props.modelValue)) {
      messageApi.warning(t('smart.regionLimit'));
      return;
    }
    selectedId.value = null;
    drawing.value = true;
  }

  function finishDrawing() {
    markRef.value?.completeDraft();
  }

  function removeSelected() {
    if (selectedId.value == null) return;
    emit(
      'update:modelValue',
      props.modelValue.filter((region) => region.id !== selectedId.value),
    );
    selectedId.value = null;
  }
</script>

<style scoped>
  .region-toolbar {
    display: flex;
    align-items: center;
    height: 32px;
    padding: 0 10px;
    gap: 6px;
  }

  .toolbar-btn {
    display: flex;
    align-items: center;
    justify-content: center;
    width: 30px;
    height: 30px;
    padding: 0;
    color: #4b5563;
    cursor: pointer;
    background: #fff;
    border: 1px solid #dcdfe6;
    border-radius: 4px;
  }

  .toolbar-btn:hover:not(:disabled),
  .toolbar-btn.is-active {
    color: #2080f0;
    border-color: #2080f0;
  }

  .toolbar-btn:disabled {
    cursor: not-allowed;
    opacity: 0.6;
  }
</style>

<style lang="less">
  html.is-mobile .region-toolbar {
    height: auto;
    min-height: 44px;
    gap: 8px;
  }
</style>
