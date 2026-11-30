<template>
  <div ref="shellEl" :class="shellClass">
    <div :class="isMobile ? 'setting-content-pane' : 'contents'">
      <slot name="prepend" />
      <n-form
        ref="formRef"
        v-bind="attrs"
        :class="formClass"
        :label-placement="resolvedPlacement"
        :label-width="resolvedLabelWidth"
      >
        <slot />
      </n-form>
    </div>
    <slot name="actions" />
  </div>
</template>

<script lang="ts" setup>
  import { computed, nextTick, onBeforeUnmount, onMounted, ref, useAttrs, watch } from 'vue';
  import type { FormInst, LabelPlacement } from 'naive-ui';
  import { useBreakpoint } from '@/composables/useBreakpoint';

  defineOptions({
    name: 'SettingForm',
    inheritAttrs: false,
  });

  const props = withDefaults(
    defineProps<{
      /** Desktop page classes, unchanged from the page this shell replaced. */
      desktopShellClass: string;
      /** Desktop classes on n-form (width and page hooks). Omitted on the phone shell. */
      desktopFormClass?: string;
      /** Desktop label side. The phone shell always uses top. */
      labelPlacement?: LabelPlacement;
      /** Desktop label column. Ignored on the phone shell. */
      labelWidth?: string | number;
      /** Extra classes on the phone shell, after the shared setting-page classes. */
      mobileShellClass?: string;
    }>(),
    {
      desktopFormClass: '',
      labelPlacement: 'left',
      mobileShellClass: '',
    }
  );

  const attrs = useAttrs();
  const { isMobile } = useBreakpoint();
  const formRef = ref<FormInst | null>(null);
  const shellEl = ref<HTMLElement | null>(null);

  const shellClass = computed(() =>
    isMobile.value
      ? ['setting-page', 'setting-page--mobile', props.mobileShellClass].filter(Boolean).join(' ')
      : props.desktopShellClass
  );

  const formClass = computed(() =>
    isMobile.value ? 'setting-form setting-form--mobile' : props.desktopFormClass
  );

  const resolvedPlacement = computed(() => (isMobile.value ? 'top' : props.labelPlacement));

  const resolvedLabelWidth = computed(() => (isMobile.value ? undefined : props.labelWidth));

  function scrollFirstErrorIntoView() {
    const shell = shellEl.value;
    if (!shell || !isMobile.value) return;
    const feedback = shell.querySelector<HTMLElement>('.n-form-item-feedback--error');
    feedback?.scrollIntoView({ block: 'end', inline: 'nearest' });
  }

  let errorObserver: MutationObserver | null = null;

  function watchValidationErrors() {
    errorObserver?.disconnect();
    errorObserver = null;
    const shell = shellEl.value;
    if (!shell || !isMobile.value) return;
    errorObserver = new MutationObserver(() => {
      scrollFirstErrorIntoView();
    });
    errorObserver.observe(shell, {
      subtree: true,
      childList: true,
      attributes: true,
      attributeFilter: ['class'],
    });
  }

  onMounted(() => {
    watchValidationErrors();
  });

  watch(isMobile, () => {
    void nextTick(watchValidationErrors);
  });

  onBeforeUnmount(() => {
    errorObserver?.disconnect();
  });

  function validate(...args: Parameters<FormInst['validate']>) {
    const pending = formRef.value?.validate(...args);
    if (!isMobile.value || !pending) return pending;
    return pending.then(
      (value) => value,
      (error: unknown) => {
        void nextTick(scrollFirstErrorIntoView);
        return Promise.reject(error);
      }
    );
  }

  function restoreValidation() {
    formRef.value?.restoreValidation();
  }

  defineExpose({ validate, restoreValidation });
</script>
