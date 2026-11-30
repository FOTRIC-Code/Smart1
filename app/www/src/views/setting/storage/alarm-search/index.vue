<template>
  <div
    class="alarm-search-page"
    :class="isMobile ? 'setting-page setting-page--mobile' : 'p-[20px]'"
  >
    <div :class="isMobile ? 'setting-content-pane' : 'min-w-0'">
      <div class="filter-bar" :class="{ 'filter-bar--mobile': isMobile }">
        <div class="filter-item">
          <span class="filter-label">{{ $t('storage.alarmType') }}</span>
          <n-select v-model:value="filters.alarm_type" :options="typeOptions" class="filter-control" />
        </div>
        <div class="filter-item">
          <span class="filter-label">{{ $t('storage.channel') }}</span>
          <n-select v-model:value="filters.channel_id" :options="channelOptions" class="filter-control" />
        </div>
        <div class="filter-item filter-item--time">
          <span class="filter-label">{{ $t('storage.timeRange') }}</span>
          <n-date-picker
            v-model:value="filters.range"
            type="datetimerange"
            clearable
            class="filter-time"
          />
        </div>
        <n-button type="primary" :loading="loading" @click="handleSearch">
          {{ $t('storage.search') }}
        </n-button>
      </div>

      <n-data-table
        class="mt-[16px]"
        :columns="columns"
        :data="rows"
        :loading="loading"
        :row-key="rowKey"
        :bordered="true"
        :single-line="false"
        :scroll-x="1700"
        :theme-overrides="tableTheme"
      >
        <template #empty>{{ t('storage.emptyAlarm') }}</template>
      </n-data-table>

      <div class="result-bar" :class="{ 'result-bar--mobile': isMobile }">
        <span class="result-total">{{ $t('storage.totalCount', { n: total }) }}</span>
        <n-pagination
          :page="pageNo + 1"
          :page-size="pageSize"
          :item-count="total"
          :page-sizes="pageSizes"
          show-size-picker
          @update:page="handlePageChange"
          @update:page-size="handlePageSizeChange"
        />
      </div>
    </div>
  </div>
</template>

<script lang="ts" setup>
import {
  getStorageAlarmDatas,
  type AlarmDataItem,
  type AlarmDataQuery,
} from '@/api';
import { useBreakpoint } from '@/composables/useBreakpoint';
import { STORAGE_ALARM_PAGE_SIZE } from '@/data/enums';
import {
  alarmDetailParts,
  defaultSearchRangeMs,
  formatTimestampUs,
  msRangeToUs,
} from '@/utils/storageDisplay';
import type { DataTableColumns } from 'naive-ui';
import { useMessage } from 'naive-ui';
import { computed, onMounted, reactive, ref } from 'vue';
import { useI18n } from 'vue-i18n';

const CHANNEL_THERMAL = 101;
const pageSizes = [20, 50, 100, 200];

const { t, locale } = useI18n();
const { isMobile } = useBreakpoint();
const message = useMessage();

const tableTheme = {
  thColor: '#f5f7fa',
  thTextColor: '#333',
  tdColorHover: 'rgba(15, 118, 110, 0.06)',
  borderColor: '#e5e7eb',
};

const loading = ref(false);
const rows = ref<AlarmDataItem[]>([]);
const total = ref(0);
const pageNo = ref(0);
const pageSize = ref(STORAGE_ALARM_PAGE_SIZE);
const filters = reactive({
  alarm_type: 0,
  channel_id: 0,
  range: defaultSearchRangeMs() as [number, number] | null,
});

const typeOptions = computed(() => [
  { label: t('storage.all'), value: 0 },
  { label: t('storage.typeIntrusion'), value: 2 },
  { label: t('storage.typeHighTemp'), value: 3 },
  { label: t('storage.typeTempDetect'), value: 4 },
]);

const channelOptions = computed(() => [
  { label: t('storage.all'), value: 0 },
  { label: String(CHANNEL_THERMAL), value: CHANNEL_THERMAL },
]);

const typeLabel: Record<number, string> = {
  2: 'storage.typeIntrusion',
  3: 'storage.typeHighTemp',
  4: 'storage.typeTempDetect',
};

function formatPath(path: string) {
  return path || t('storage.none');
}

function formatDetail(row: AlarmDataItem) {
  const parts = alarmDetailParts(row.alarm_info, row.alarm_type).map((part) => {
    if (part.key === 'message') return part.value;
    return t(`storage.${part.key}`, { n: part.value });
  });
  return parts.join(' · ') || t('storage.none');
}

const columns = computed<DataTableColumns<AlarmDataItem>>(() => {
  void locale.value;
  return [
    {
      title: t('storage.alarmId'),
      key: 'alarm_id',
      width: 90,
      align: 'center',
    },
    {
      title: t('storage.time'),
      key: 'timestamp_us',
      width: 180,
      render: (row) => formatTimestampUs(row.timestamp_us) || t('storage.none'),
    },
    {
      title: t('storage.alarmType'),
      key: 'alarm_type',
      width: 130,
      render: (row) => t(typeLabel[row.alarm_type] || 'storage.none'),
    },
    {
      title: t('storage.channel'),
      key: 'channel_id',
      width: 90,
      align: 'center',
    },
    {
      title: t('storage.detail'),
      key: 'alarm_info',
      minWidth: 220,
      ellipsis: { tooltip: true },
      render: (row) => formatDetail(row),
    },
    {
      title: t('storage.snapshot'),
      key: 'snapshot_path',
      minWidth: 280,
      ellipsis: { tooltip: true },
      render: (row) => formatPath(row.snapshot_path),
    },
    {
      title: t('storage.record'),
      key: 'record_path',
      minWidth: 280,
      ellipsis: { tooltip: true },
      render: (row) => formatPath(row.record_path),
    },
    {
      title: t('storage.data'),
      key: 'data_path',
      minWidth: 280,
      ellipsis: { tooltip: true },
      render: (row) => formatPath(row.data_path),
    },
  ];
});

function rowKey(row: AlarmDataItem) {
  return row.alarm_id;
}

function buildQuery(page: number, size: number): AlarmDataQuery {
  const { start_us, stop_us } = msRangeToUs(filters.range);
  return {
    alarm_type: filters.alarm_type,
    channel_id: filters.channel_id,
    start_timestamp_us: start_us,
    stop_timestamp_us: stop_us,
    page_no: page,
    page_size: size,
  };
}

async function fetchPage(page: number) {
  loading.value = true;
  try {
    const result = await getStorageAlarmDatas(buildQuery(page, pageSize.value));
    rows.value = result?.datas ?? [];
    total.value = result?.total ?? 0;
    pageNo.value = result?.page_no ?? page;
  } catch {
    rows.value = [];
    total.value = 0;
    message.error(t('common.fetchFailed'));
  } finally {
    loading.value = false;
  }
}

function handleSearch() {
  pageNo.value = 0;
  void fetchPage(0);
}

function handlePageChange(page: number) {
  void fetchPage(page - 1);
}

function handlePageSizeChange(size: number) {
  pageSize.value = size;
  pageNo.value = 0;
  void fetchPage(0);
}

onMounted(() => {
  void fetchPage(0);
});
</script>

<style lang="less" scoped>
.filter-bar {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: 12px 16px;
}

.filter-item {
  display: flex;
  align-items: center;
  gap: 8px;
}

.filter-label {
  color: #333;
  white-space: nowrap;
}

.filter-control {
  width: 160px;
}

.filter-time {
  width: 360px;
}

.result-bar {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 12px;
  margin-top: 16px;
}

.result-total {
  color: #666;
  font-size: 13px;
}

.filter-bar--mobile {
  flex-direction: column;
  align-items: stretch;

  .filter-item {
    flex-direction: column;
    align-items: stretch;
  }

  .filter-control,
  .filter-time,
  :deep(.n-button) {
    width: 100%;
    max-width: 100%;
  }
}

.result-bar--mobile {
  flex-direction: column;
  align-items: stretch;

  :deep(.n-pagination) {
    justify-content: flex-end;
    flex-wrap: wrap;
  }
}

html.is-mobile .alarm-search-page {
  box-sizing: border-box;
  width: 100%;
  max-width: 100%;
  min-width: 0;
}
</style>
