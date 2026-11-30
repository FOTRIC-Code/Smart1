<template>
  <SettingForm
    v-if="isMobile"
    desktop-shell-class=""
    mobile-shell-class="setting-preview-layout"
    :desktop-form-class="variant === 'image' ? 'image-display-form w-[390px]' : 'thermal-basic-form'"
    label-placement="left"
    :label-width="variant === 'image' ? '112' : '160'"
    v-bind="attrs"
  >
    <template #prepend>
      <div class="setting-preview-column">
        <div class="setting-preview-frame" data-video-fill :data-preview="variant">
          <slot name="preview" />
        </div>
        <div v-if="slots.toolbar" class="setting-preview-toolbar">
          <slot name="toolbar" />
        </div>
      </div>
    </template>
    <slot />
    <template #actions>
      <slot name="actions" />
    </template>
  </SettingForm>

  <div
    v-else-if="variant === 'image'"
    class="h-full overflow-hidden bg-white px-[24px] pt-[16px]"
    data-preview="image"
  >
    <div>
      <div class="flex items-start gap-[56px]">
        <div class="image-preview-card border border-[#E5E7EB] bg-white">
          <slot name="preview" />
          <slot v-if="slots.toolbar" name="toolbar" />
        </div>
        <n-form
          ref="formRef"
          v-bind="attrs"
          class="image-display-form w-[390px]"
          label-placement="left"
          label-width="112"
        >
          <slot />
        </n-form>
      </div>
      <slot name="actions" />
    </div>
  </div>

  <div
    v-else
    class="thermal-basic-page h-full overflow-hidden bg-white px-[20px] pt-[16px] flex flex-col"
    data-preview="thermal"
  >
    <div class="thermal-basic-content">
      <div class="thermal-preview-card">
        <slot name="preview" />
        <slot v-if="slots.toolbar" name="toolbar" />
      </div>
      <n-form
        ref="formRef"
        v-bind="attrs"
        class="thermal-basic-form"
        label-placement="left"
        label-width="160"
      >
        <slot />
      </n-form>
    </div>
    <slot name="actions" />
  </div>
</template>

<script lang="ts" setup>
  import { ref, useAttrs, useSlots } from 'vue';
  import type { FormInst } from 'naive-ui';
  import { SettingForm } from '@/components/SettingForm';
  import { useBreakpoint } from '@/composables/useBreakpoint';

  defineOptions({
    name: 'SettingPreviewLayout',
    inheritAttrs: false,
  });

  /**
   * Desktop keeps each page's current boxes (variant picks which).
   * Mobile stacks the preview, then the form inside SettingForm.
   * Video actions belong to WebRTCVideo. The toolbar slot is for page tools beside that video.
   * Slots: preview, toolbar, default (form fields), actions.
   */
  defineProps<{
    variant: 'thermal' | 'image';
  }>();

  const attrs = useAttrs();
  const slots = useSlots();
  const { isMobile } = useBreakpoint();
  const formRef = ref<FormInst | null>(null);

  defineExpose({
    validate: (...args: Parameters<FormInst['validate']>) => formRef.value?.validate(...args),
    restoreValidation: () => formRef.value?.restoreValidation(),
  });
</script>

<style lang="less" scoped>
  .thermal-preview-card {
    flex: 0 0 auto;
    width: max-content;
    border: 1px solid #e5e7eb;
    background: #fff;
  }

  .thermal-basic-content {
    display: flex;
    flex: 1 1 0%;
    align-items: flex-start;
    gap: 20px;
    min-height: 0;
    overflow: auto;
  }

  .thermal-basic-form {
    width: 470px;
    flex: 0 0 470px;
  }

  .thermal-basic-form :deep(.n-form-item) {
    min-height: 32px;
    margin-bottom: 12px;
  }

  .thermal-basic-form :deep(.n-form-item-label) {
    min-height: 32px;
    white-space: normal;
  }

  .image-preview-card {
    width: max-content;
  }

  .image-display-form :deep(.n-form-item) {
    margin-bottom: 8px;
  }
</style>

<style lang="less">
  html.is-mobile .setting-preview-layout .setting-preview-column {
    display: flex;
    flex-direction: column;
    width: 100%;
    min-width: 0;
  }

  html.is-mobile .setting-preview-layout .setting-preview-frame {
    display: flex;
    align-items: center;
    justify-content: center;
    box-sizing: border-box;
    width: 100%;
    max-width: 100%;
    min-width: 0;
    height: auto;
    max-height: min(32dvh, 240px);
    aspect-ratio: 4 / 3;
    overflow: visible;
    background: transparent;
  }

  html.is-mobile .setting-preview-layout .setting-preview-toolbar {
    display: flex;
    align-items: center;
    justify-content: center;
    box-sizing: border-box;
    width: 100%;
    min-height: 44px;
    padding-top: 0;
  }

  html.is-mobile .setting-preview-layout .setting-preview-toolbar > div {
    display: flex !important;
    align-items: center;
    justify-content: center;
    width: auto !important;
    height: auto !important;
    min-height: 44px;
  }

  /* Landscape: preview column uses the content height; form and actions stay on the right. */
  html.is-mobile-landscape .setting-preview-layout.setting-page--mobile {
    display: grid !important;
    grid-template-columns: minmax(0, 42%) minmax(0, 1fr);
    grid-template-rows: minmax(0, 1fr) auto;
    height: 100%;
    min-height: 0;
    overflow: hidden;
  }

  html.is-mobile-landscape .setting-preview-layout .setting-content-pane {
    display: contents;
  }

  html.is-mobile-landscape .setting-preview-layout .setting-preview-column {
    grid-column: 1;
    grid-row: 1 / -1;
    height: 100%;
    min-height: 0;
  }

  html.is-mobile-landscape .setting-preview-layout .setting-preview-frame {
    flex: 1 1 auto;
    height: auto;
    max-height: none;
    min-height: 0;
    aspect-ratio: auto;
  }

  html.is-mobile-landscape .setting-preview-layout .setting-form--mobile {
    grid-column: 2;
    grid-row: 1;
    height: 100%;
    min-height: 0;
    min-width: 0;
    overflow: auto;
    padding: 8px 12px 8px 8px;
  }

  html.is-mobile-landscape .setting-preview-layout .setting-actions {
    grid-column: 2;
    grid-row: 2;
  }

  html.is-mobile .setting-preview-layout .toolbar-btn {
    width: 44px;
    height: 44px;
    min-width: 44px;
    min-height: 44px;
  }

  /* Tailwind width utilities are !important; beat them only inside the phone shell. */
  html.is-mobile .setting-preview-layout .setting-form--mobile .n-input-number,
  html.is-mobile .setting-preview-layout .setting-form--mobile .n-select,
  html.is-mobile .setting-preview-layout .setting-form--mobile .n-slider {
    width: 100% !important;
    max-width: 100% !important;
  }

  html.is-mobile .setting-preview-layout .setting-field-pair {
    flex-wrap: wrap;
    align-items: stretch !important;
    width: 100%;
    max-width: 100%;
  }

  html.is-mobile .setting-preview-layout .setting-field-pair > .n-input-number {
    flex: 1 1 120px !important;
    width: auto !important;
    min-width: 0 !important;
    max-width: 100% !important;
  }

  html.is-mobile .setting-preview-layout .setting-field-pair > .setting-field-pair__sep {
    flex: 0 0 auto !important;
    width: auto !important;
    min-width: 0 !important;
    max-width: none !important;
    align-self: center;
  }

  html.is-mobile .setting-preview-layout .detail-enhance-fields {
    flex-direction: column !important;
    align-items: stretch !important;
    width: 100% !important;
    max-width: 100%;
    gap: 12px;
  }

  html.is-mobile .setting-preview-layout .detail-enhance-fields .n-slider,
  html.is-mobile .setting-preview-layout .detail-enhance-fields .n-input-number {
    width: 100% !important;
    max-width: 100% !important;
  }

  html.is-mobile .setting-preview-layout .setting-form--mobile .n-form-item-blank,
  html.is-mobile .setting-preview-layout .field-with-hint {
    width: 100%;
    max-width: 100%;
  }

  html.is-mobile .setting-preview-layout .field-with-hint .n-input-number,
  html.is-mobile .setting-preview-layout .field-with-hint .n-input {
    width: 100% !important;
    max-width: 100% !important;
  }

  html.is-mobile .setting-preview-layout .field-with-hint span {
    font-size: 14px;
    line-height: 20px;
  }
</style>
