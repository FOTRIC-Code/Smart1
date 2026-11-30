<template>
  <AlarmRegionLayout
    v-model="form.region"
    :model="form"
    :show-feedback="false"
    :show-require-mark="false"
  >
      <n-form-item :label="$t('smart.enabled')">
        <n-switch v-model:value="form.enabled" />
      </n-form-item>
      <n-form-item :label="$t('smart.noRepeat')">
        <n-input-number
          v-model:value="form.no_repeat_minutes"
          :min="0"
          :max="120"
          class="w-full"
          :input-props="{ inputmode: 'numeric' }"
        />
      </n-form-item>
      <n-form-item :label="$t('smart.alarmTemp')">
        <n-input-number
          v-model:value="form.alarm_temp"
          :min="0"
          :max="120"
          :step="0.1"
          class="w-full"
          :input-props="{ inputmode: 'decimal' }"
        />
      </n-form-item>
      <alarm-linkage-fields
        v-model:ftp-enabled="triggerForm.trigger_ftp_enabled"
        v-model:webhook-enabled="triggerForm.trigger_webhook_enabled"
        v-model:record-enabled="triggerForm.trigger_record_enabled"
      />
      <n-form-item :label="$t('smart.recordDuration')">
        <n-radio-group v-model:value="form.record_duration_sec" :disabled="!triggerForm.trigger_record_enabled">
          <n-radio :value="30">{{ $t('smart.sec30') }}</n-radio>
          <n-radio :value="60">{{ $t('smart.sec60') }}</n-radio>
        </n-radio-group>
      </n-form-item>
      <alarm-schedule-editor v-model="schedule" />
    <template #actions>
      <SettingActions desktop-class="action-bar separator-line-top mt-[24px]">
        <n-button type="primary" :loading="saving" :disabled="loading" @click="save">{{ $t('common.save') }}</n-button>
        <n-button :disabled="loading || saving" @click="load">{{ $t('common.cancel') }}</n-button>
      </SettingActions>
    </template>
  </AlarmRegionLayout>
</template>

<script lang="ts" setup>
  import { onMounted, reactive, ref } from 'vue';
  import { useMessage } from 'naive-ui';
  import { useI18n } from 'vue-i18n';
  import {
    getAlarmSchedule,
    getAlarmTrigger,
    getHighTempAlarm,
    setAlarmSchedule,
    setAlarmTrigger,
    setHighTempAlarm,
    type AlarmSchedule,
    type AlarmTrigger,
    type HighTempAlarm,
  } from '@/api';
  import { normalizeAlarmRecordDuration, normalizeAlarmRegions, normalizeAlarmSchedule, validateAlarmSchedule } from '@/alarm-contract';
  import { SettingActions } from '@/components/SettingForm';
  import { hasUsableAlarmRegion } from '@/views/setting/smart/components/alarm-region';
  import AlarmLinkageFields from '@/views/setting/smart/components/AlarmLinkageFields.vue';
  import AlarmRegionLayout from '@/views/setting/smart/components/AlarmRegionLayout.vue';
  import AlarmScheduleEditor from '@/views/setting/smart/components/AlarmScheduleEditor.vue';

  const messageApi = useMessage();
  const { t } = useI18n();
  const saving = ref(false);
  const loading = ref(true);
  const form = reactive<HighTempAlarm>({
    enabled: false,
    no_repeat_minutes: 3,
    alarm_temp: 38.5,
    record_duration_sec: 30,
    region: [],
  });
  const triggerForm = reactive<AlarmTrigger>({
    trigger_ftp_enabled: false,
    trigger_webhook_enabled: false,
    trigger_record_enabled: true,
  });
  const schedule = ref<AlarmSchedule>(normalizeAlarmSchedule(null));

  async function load() {
    loading.value = true;
    try {
      const [data, trigger, sched] = await Promise.all([
        getHighTempAlarm(),
        getAlarmTrigger(3),
        getAlarmSchedule(3),
      ]);
      Object.assign(form, {
        enabled: !!data?.enabled,
        no_repeat_minutes: data?.no_repeat_minutes ?? 3,
        alarm_temp: data?.alarm_temp ?? 38.5,
        record_duration_sec: normalizeAlarmRecordDuration(data?.record_duration_sec),
        region: normalizeAlarmRegions(data?.region),
      });
      Object.assign(triggerForm, {
        trigger_ftp_enabled: !!trigger?.trigger_ftp_enabled,
        trigger_webhook_enabled: !!trigger?.trigger_webhook_enabled,
        trigger_record_enabled: trigger?.trigger_record_enabled !== false,
      });
      schedule.value = normalizeAlarmSchedule(sched);
    } catch (e: any) {
      messageApi.error(e?.message || t('common.fetchFailed'));
    } finally {
      loading.value = false;
    }
  }

  async function save() {
    saving.value = true;
    try {
      if (
        !Number.isInteger(form.no_repeat_minutes)
        || form.no_repeat_minutes < 0
        || !Number.isFinite(form.alarm_temp)
      ) {
        throw new Error(t('common.saveFailed'));
      }
      if (form.enabled && !hasUsableAlarmRegion(form.region)) {
        throw new Error(t('smart.regionRequired'));
      }
      if (validateAlarmSchedule(schedule.value)) {
        throw new Error(t('common.saveFailed'));
      }
      await Promise.all([
        setHighTempAlarm({ ...form }),
        setAlarmTrigger(3, { type: 3, ...triggerForm }),
        setAlarmSchedule(3, schedule.value),
      ]);
      messageApi.success(t('common.success'));
    } catch (e: any) {
      messageApi.error(e?.message || t('common.saveFailed'));
    } finally {
      saving.value = false;
    }
  }

  onMounted(load);
</script>
