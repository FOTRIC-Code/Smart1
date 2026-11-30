<template>
  <div
    class="hdd-page"
    :class="isMobile ? 'setting-page setting-page--mobile' : 'p-[20px]'"
  >
    <div :class="isMobile ? 'setting-content-pane' : 'min-w-0'">
      <n-data-table
        :columns="columns"
        :data="volumes"
        :loading="loading"
        :row-key="rowKey"
        :row-class-name="rowClassName"
        :row-props="rowProps"
        :bordered="true"
        :single-line="false"
        :scroll-x="960"
        :theme-overrides="tableTheme"
      >
        <template #empty>{{ t('storage.emptyVolume') }}</template>
      </n-data-table>
    </div>

    <SettingActions desktop-class="action-bar separator-line-top mt-[16px]">
      <n-button :disabled="formatDisabled" :loading="formatting" @click="openFormat">
        {{ $t('storage.format') }}
      </n-button>
      <n-button :disabled="!volumes.length" @click="openProperty">
        {{ $t('storage.hddProperty') }}
      </n-button>
    </SettingActions>

    <n-modal
      v-model:show="formatConfirmVisible"
      :mask-closable="false"
      preset="card"
      class="hdd-modal"
      :title="$t('storage.confirmFormat')"
      :style="modalStyle"
    >
      <div class="hdd-modal-body">{{ $t('storage.confirmFormatContent') }}</div>
      <template #footer>
        <div class="hdd-modal-footer">
          <n-button @click="formatConfirmVisible = false">{{ $t('common.cancel') }}</n-button>
          <n-button type="primary" :loading="formatting" @click="confirmFormat">
            {{ $t('common.confirm') }}
          </n-button>
        </div>
      </template>
    </n-modal>

    <n-modal
      :show="formatProgressVisible"
      :mask-closable="false"
      :closable="false"
      preset="card"
      class="hdd-modal"
      :title="$t('storage.formatting')"
      :style="modalStyle"
    >
      <div class="hdd-modal-body">
        <n-progress type="line" :percentage="formatProgress" :status="progressStatus" />
      </div>
    </n-modal>

    <n-modal
      v-model:show="propertyVisible"
      :mask-closable="false"
      preset="card"
      class="hdd-modal"
      :title="$t('storage.propertyTitle')"
      :style="modalStyle"
    >
      <n-form
        ref="propertyFormRef"
        :model="propertyForm"
        :rules="propertyRules"
        label-placement="left"
        label-width="auto"
        :show-require-mark="false"
      >
        <n-form-item :label="$t('storage.name')" path="name">
          <n-input
            :value="propertyForm.name"
            :maxlength="STORAGE_NAME_MAX"
            @update:value="(value) => (propertyForm.name = sanitizeFolderName(value))"
          />
        </n-form-item>
        <n-form-item :label="$t('storage.attr')" path="attr">
          <n-select v-model:value="propertyForm.attr" :options="attrOptions" />
        </n-form-item>
        <n-form-item :label="$t('storage.recycling')" path="recycling">
          <n-switch v-model:value="propertyForm.recycling" />
        </n-form-item>
      </n-form>
      <template #footer>
        <div class="hdd-modal-footer">
          <n-button @click="propertyVisible = false">{{ $t('common.cancel') }}</n-button>
          <n-button type="primary" :loading="savingProperty" @click="saveProperty">
            {{ $t('common.save') }}
          </n-button>
        </div>
      </template>
    </n-modal>
  </div>
</template>

<script lang="ts" setup>
import {
  getStorageFormat,
  getStorageInfo,
  setStorageInfo,
  startStorageFormat,
  type StorageVolume,
} from '@/api';
import { SettingActions } from '@/components/SettingForm';
import { useBreakpoint } from '@/composables/useBreakpoint';
import {
  STORAGE_NAME_MAX,
  STORAGE_VOLUME_ID,
  StorageAttr,
  StorageFormatStatus,
} from '@/data/enums';
import { sanitizeFolderName } from '@/utils/filename';
import {
  formatCapacityMb,
  normalizeStorageAttr,
  storageAttrI18nKey,
  storageStatusI18nKey,
} from '@/utils/storageDisplay';
import type { DataTableColumns, FormInst, FormRules } from 'naive-ui';
import { useMessage } from 'naive-ui';
import { computed, onBeforeUnmount, onMounted, reactive, ref } from 'vue';
import { useI18n } from 'vue-i18n';

const { t, locale } = useI18n();
const { isMobile } = useBreakpoint();
const message = useMessage();

const modalStyle = { width: '420px' };
const tableTheme = {
  thColor: '#f5f7fa',
  thTextColor: '#333',
  tdColorHover: 'rgba(15, 118, 110, 0.06)',
  borderColor: '#e5e7eb',
};

const loading = ref(false);
const formatting = ref(false);
const savingProperty = ref(false);
const volumes = ref<StorageVolume[]>([]);
const selectedId = ref<number | null>(null);
const formatConfirmVisible = ref(false);
const formatProgressVisible = ref(false);
const formatProgress = ref(0);
const formatStatus = ref(StorageFormatStatus.Finished);
const propertyVisible = ref(false);
const propertyFormRef = ref<FormInst | null>(null);
const propertyForm = reactive({
  id: STORAGE_VOLUME_ID,
  name: '',
  attr: StorageAttr.ReadWrite,
  recycling: true,
});

let pollTimer: ReturnType<typeof setInterval> | null = null;

const selectedVolume = computed(
  () => volumes.value.find((item) => item.id === selectedId.value) ?? null
);

const formatDisabled = computed(() => {
  if (!volumes.value.length || formatting.value) return true;
  const volume = selectedVolume.value;
  if (!volume) return true;
  return normalizeStorageAttr(volume.attr) === StorageAttr.ReadOnly;
});

const attrOptions = computed(() => [
  { label: t('storage.attrRw'), value: StorageAttr.ReadWrite },
  { label: t('storage.attrReadonly'), value: StorageAttr.ReadOnly },
]);

const columns = computed<DataTableColumns<StorageVolume>>(() => {
  void locale.value;
  return [
    { title: t('storage.diskNo'), key: 'id', width: 90, align: 'center' },
    { title: t('storage.name'), key: 'name', minWidth: 120, ellipsis: { tooltip: true } },
    {
      title: t('storage.type'),
      key: 'type',
      width: 120,
      render: () => t('storage.sdType'),
    },
    {
      title: t('storage.status'),
      key: 'status',
      width: 110,
      render: (row) => t(storageStatusI18nKey(row.status)),
    },
    {
      title: t('storage.attr'),
      key: 'attr',
      width: 100,
      render: (row) => t(storageAttrI18nKey(row.attr)),
    },
    {
      title: t('storage.capacity'),
      key: 'capacity_mb',
      width: 130,
      render: (row) => formatCapacityMb(row.capacity_mb),
    },
    {
      title: t('storage.freeSpace'),
      key: 'free_mb',
      width: 130,
      render: (row) => formatCapacityMb(row.free_mb),
    },
    {
      title: t('storage.recycling'),
      key: 'recycling',
      width: 110,
      align: 'center',
      render: (row) => (row.recycling ? t('storage.yes') : t('storage.no')),
    },
  ];
});

const propertyRules = computed<FormRules>(() => ({
  name: [
    {
      required: true,
      trigger: ['input', 'blur'],
      validator: () => {
        if (!propertyForm.name.trim()) return new Error(t('storage.nameRequired'));
        return true;
      },
    },
  ],
}));

const progressStatus = computed(() => {
  if (formatStatus.value === StorageFormatStatus.Error) return 'error' as const;
  if (formatStatus.value === StorageFormatStatus.Finished) return 'success' as const;
  return undefined;
});

function rowKey(row: StorageVolume) {
  return row.id;
}

function rowClassName(row: StorageVolume) {
  return row.id === selectedId.value ? 'hdd-row--active' : '';
}

function rowProps(row: StorageVolume) {
  return {
    style: 'cursor: pointer',
    onClick: () => {
      selectedId.value = row.id;
    },
  };
}

async function loadVolumes() {
  loading.value = true;
  try {
    const list = (await getStorageInfo()) ?? [];
    volumes.value = (Array.isArray(list) ? list : []).map((item) => ({
      ...item,
      attr: normalizeStorageAttr(item.attr),
    }));
    if (!volumes.value.some((item) => item.id === selectedId.value)) {
      selectedId.value = volumes.value[0]?.id ?? null;
    }
  } catch {
    volumes.value = [];
    message.error(t('common.fetchFailed'));
  } finally {
    loading.value = false;
  }
}

function requireSelection(): StorageVolume | null {
  const volume = selectedVolume.value;
  if (!volume) {
    message.warning(t('storage.selectVolume'));
    return null;
  }
  return volume;
}

function openFormat() {
  const volume = requireSelection();
  if (!volume) return;
  if (normalizeStorageAttr(volume.attr) === StorageAttr.ReadOnly) {
    message.warning(t('storage.readonlyFormat'));
    return;
  }
  formatConfirmVisible.value = true;
}

async function confirmFormat() {
  const volume = selectedVolume.value;
  if (!volume) return;
  formatting.value = true;
  formatProgress.value = 0;
  formatStatus.value = StorageFormatStatus.InProgress;
  try {
    await startStorageFormat(volume.id);
    formatConfirmVisible.value = false;
    formatProgressVisible.value = true;
    startPolling();
  } catch {
    formatting.value = false;
    message.error(t('common.operationFailed'));
  }
}

function startPolling() {
  stopPolling();
  void pollFormat();
  pollTimer = setInterval(() => {
    void pollFormat();
  }, 500);
}

function stopPolling() {
  if (pollTimer) {
    clearInterval(pollTimer);
    pollTimer = null;
  }
}

async function pollFormat() {
  try {
    const state = await getStorageFormat();
    formatProgress.value = Math.max(0, Math.min(100, state?.progress ?? 0));
    formatStatus.value = state?.status ?? StorageFormatStatus.InProgress;
    if (formatStatus.value === StorageFormatStatus.InProgress) return;
    stopPolling();
    formatting.value = false;
    formatProgressVisible.value = false;
    if (formatStatus.value === StorageFormatStatus.Finished) {
      message.success(t('storage.formatSuccess'));
    } else if (formatStatus.value === StorageFormatStatus.Interrupted) {
      message.warning(t('storage.formatInterrupted'));
    } else {
      message.error(t('storage.formatFailed'));
    }
    await loadVolumes();
  } catch {
    stopPolling();
    formatting.value = false;
    formatProgressVisible.value = false;
    message.error(t('storage.formatFailed'));
  }
}

function openProperty() {
  const volume = requireSelection();
  if (!volume) return;
  propertyForm.id = volume.id;
  propertyForm.name = sanitizeFolderName(volume.name || '');
  propertyForm.attr = normalizeStorageAttr(volume.attr);
  propertyForm.recycling = Boolean(volume.recycling);
  propertyVisible.value = true;
}

async function saveProperty() {
  try {
    await propertyFormRef.value?.validate();
  } catch {
    return;
  }
  const name = sanitizeFolderName(propertyForm.name).trim();
  if (!name) {
    message.warning(t('storage.nameRequired'));
    return;
  }
  savingProperty.value = true;
  try {
    await setStorageInfo(propertyForm.id, {
      name,
      attr: normalizeStorageAttr(propertyForm.attr),
      recycling: propertyForm.recycling,
    });
    propertyVisible.value = false;
    message.success(t('common.success'));
    await loadVolumes();
  } catch {
    message.error(t('common.saveFailed'));
  } finally {
    savingProperty.value = false;
  }
}

onMounted(() => {
  void loadVolumes();
});

onBeforeUnmount(() => {
  stopPolling();
});
</script>

<style lang="less" scoped>
.hdd-modal-body {
  font-size: 14px;
  line-height: 22px;
  color: #333;
  min-height: 44px;
}

.hdd-modal-footer {
  display: flex;
  justify-content: flex-end;
  gap: 8px;
}

:deep(.hdd-row--active td) {
  background: rgba(15, 118, 110, 0.1) !important;
}

html.is-mobile .hdd-page {
  box-sizing: border-box;
  width: 100%;
  max-width: 100%;
  min-width: 0;
}

html.is-mobile .hdd-page :deep(.n-data-table) {
  min-width: 0;
}
</style>
