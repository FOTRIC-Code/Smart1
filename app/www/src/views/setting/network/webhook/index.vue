<template>
  <SettingForm
    ref="formRef"
    desktop-shell-class="p-[20px] h-full flex flex-col"
    desktop-form-class="w-[560px]"
    label-placement="left"
    label-width="auto"
    :model="formValue"
    :show-require-mark="false"
  >
    <n-form-item
      v-for="(_url, index) in formValue.urls"
      :key="index"
      :label="$t('setting.webhookUrlIndex', { n: index + 1 })"
      :path="`urls[${index}]`"
      :rule="[{ validator: validatorUrl, trigger: ['input', 'blur'] }]"
    >
      <n-input
        v-model:value="formValue.urls[index]"
        placeholder="https://example.com/webhook"
      />
    </n-form-item>
    <template #actions>
      <SettingActions desktop-class="action-bar separator-line-top">
        <n-button type="primary" :loading="saveLoading" @click="handleSubmit">{{ $t('common.save') }}</n-button>
        <n-button @click="handleCancel">{{ $t('common.cancel') }}</n-button>
      </SettingActions>
    </template>
  </SettingForm>
</template>

<script lang="ts" setup>
  import { onMounted, ref } from 'vue';
  import { type FormItemRule } from 'naive-ui';
  import { useI18n } from 'vue-i18n';
  import { getSystemWebhook, setSystemWebhook, type WebhookItem } from '@/api';
  import { SettingActions, SettingForm } from '@/components/SettingForm';

  const SLOT_COUNT = 3;
  const URL_MAX_LENGTH = 255;

  const { t } = useI18n();

  const saveLoading = ref(false);
  const formRef = ref();
  const formValue = ref({ urls: emptySlots() });

  let originalUrls = emptySlots();

  function emptySlots(): string[] {
    return Array.from({ length: SLOT_COUNT }, () => '');
  }

  function slotsFromList(list: WebhookItem[]): string[] {
    const slots = emptySlots();
    list.slice(0, SLOT_COUNT).forEach((item, index) => {
      slots[index] = item.url ?? '';
    });
    return slots;
  }

  function isWebhookUrl(raw: string): boolean {
    const url = raw.trim();
    if (
      (!url.startsWith('http://') && !url.startsWith('https://')) ||
      url.length > URL_MAX_LENGTH
    )
      return false;
    try {
      const parsed = new URL(url);
      return (
        (parsed.protocol === 'http:' || parsed.protocol === 'https:') &&
        parsed.hostname.length > 0
      );
    } catch {
      return false;
    }
  }

  const validatorUrl = (_rule: FormItemRule, value: string) => {
    const url = (value ?? '').trim();
    if (!url) return true;
    if (!isWebhookUrl(url)) return new Error(t('setting.webhookUrlInvalid'));
    const same = formValue.value.urls.filter((item) => item.trim() === url);
    if (same.length > 1) return new Error(t('setting.webhookUrlDuplicate'));
    return true;
  };

  const handleSubmit = async () => {
    try {
      await formRef.value?.validate();
    } catch {
      return;
    }

    const payload = formValue.value.urls
      .map((url) => url.trim())
      .filter((url) => url.length > 0)
      .map((url) => ({ url }));

    saveLoading.value = true;
    try {
      await setSystemWebhook(payload);
      window['$message'].success(t('common.success'));
      await fetchWebhook();
    } catch (e) {
      console.error(e);
      window['$message'].error(t('common.saveFailed'));
    }
    saveLoading.value = false;
  };

  const handleCancel = () => {
    formValue.value.urls = [...originalUrls];
    formRef.value?.restoreValidation();
  };

  async function fetchWebhook() {
    try {
      const res = await getSystemWebhook();
      const list = Array.isArray(res)
        ? res.map((item) => ({ url: item?.url ?? '' }))
        : [];
      const slots = slotsFromList(list);
      formValue.value.urls = slots;
      originalUrls = [...slots];
    } catch (e) {
      console.error(e);
    }
  }

  onMounted(() => {
    fetchWebhook();
  });
</script>
