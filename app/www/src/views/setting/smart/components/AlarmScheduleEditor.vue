<template>
  <div class="alarm-schedule-editor mt-[16px]" :class="{ 'is-dragging': !!drag }">
    <div class="text-[14px] font-semibold mb-[12px]">{{ $t('smart.schedule') }}</div>

    <div class="flex flex-col gap-[8px]" :class="{ 'has-time-float': !!selectedPeriod || !!drag }">
      <div v-for="day in schedule.days" :key="day.weekday" class="schedule-day flex items-center gap-[12px]">
        <div class="schedule-weekday w-[60px] shrink-0 text-[13px] text-gray-600">{{ getWeekdayName(day.weekday) }}</div>
        <div
          class="schedule-track flex-1 relative border border-gray-200 bg-gray-100"
          :style="{ cursor: trackCursor(day) }"
          tabindex="0"
          :data-weekday="day.weekday"
          :aria-label="`${getWeekdayName(day.weekday)} ${$t('smart.schedule')}`"
          @pointerdown.prevent="onTrackPointerDown(day, $event)"
          @pointermove="onTrackPointerMove(day, $event)"
          @pointerup="onTrackPointerUp"
          @pointercancel="onTrackPointerUp"
        >
          <div
            v-for="(period, idx) in day.periods"
            :key="`${day.weekday}-${idx}-${period.start_time}-${period.end_time}`"
            class="schedule-bar absolute top-0 h-full"
            :class="{ 'is-selected': isSelected(day.weekday, idx) }"
            :style="getPeriodStyle(period)"
          >
            <span v-if="isSelected(day.weekday, idx)" class="schedule-time-float">
              {{ formatRangeLabel(period.start_time, period.end_time) }}
              <button
                type="button"
                class="schedule-delete"
                :title="$t('common.delete')"
                :aria-label="$t('common.delete')"
                @pointerdown.stop
                @click.stop="removeSelectedPeriod"
              >
                <n-icon :size="12"><CloseOutline /></n-icon>
              </button>
            </span>
            <span v-if="isSelected(day.weekday, idx)" class="schedule-bar-time">
              {{ formatRangeLabel(period.start_time, period.end_time) }}
            </span>
          </div>
          <div
            v-if="drag?.kind === 'create' && drag.weekday === day.weekday"
            class="schedule-bar is-draft absolute top-0 h-full"
            :style="getRangeStyle(drag.start, drag.end)"
          >
            <span class="schedule-time-float">{{ formatRangeLabel(drag.start, drag.end) }}</span>
          </div>
        </div>
        <n-button class="schedule-copy" size="tiny" quaternary circle :title="$t('smart.scheduleCopy')" @click="openCopyModal(day)">
          <template #icon>
            <n-icon><CopyOutline /></n-icon>
          </template>
        </n-button>
      </div>
    </div>

    <div class="schedule-scale flex ml-[72px] mt-[4px] text-[10px] text-gray-400 justify-between pr-[40px]">
      <span>0</span><span>4</span><span>8</span><span>12</span><span>16</span><span>20</span><span>24</span>
    </div>
    <div class="schedule-hint ml-[72px] pr-[40px] mt-[4px] text-[12px] text-gray-400">{{ $t('smart.scheduleHint') }}</div>

    <div v-if="selectedPeriod" class="mt-[16px] p-[12px] bg-gray-50 rounded border border-gray-200">
      <div class="flex items-center justify-between mb-[8px]">
        <div class="text-[14px] font-semibold tabular-nums">
          {{ selectedWeekday != null ? getWeekdayName(selectedWeekday) : '' }}
          {{ formatRangeLabel(selectedPeriod.start_time, selectedPeriod.end_time) }}
        </div>
        <n-button size="small" quaternary type="error" @click="removeSelectedPeriod">
          <template #icon>
            <n-icon><TrashOutline /></n-icon>
          </template>
          {{ $t('common.delete') }}
        </n-button>
      </div>
      <div class="flex items-center gap-[8px] flex-wrap">
        <n-time-picker
          :formatted-value="selectedPeriod.start_time"
          value-format="HH:mm:ss"
          size="small"
          class="w-[120px]"
          :placeholder="$t('smart.scheduleStartTime')"
          @update:formatted-value="(value) => onSelectedTime('start', value)"
        />
        <span class="text-gray-400">-</span>
        <n-time-picker
          :formatted-value="selectedPeriod.end_time"
          value-format="HH:mm:ss"
          size="small"
          class="w-[120px]"
          :placeholder="$t('smart.scheduleEndTime')"
          @update:formatted-value="(value) => onSelectedTime('end', value)"
        />
      </div>
    </div>

    <n-modal
      v-model:show="showCopyModal"
      preset="dialog"
      :title="$t('smart.scheduleCopyTitle')"
      :positive-text="$t('common.confirm')"
      @positive-click="confirmCopy"
    >
      <div class="flex flex-col gap-[12px]">
        <n-checkbox-group v-model:value="copyTargets">
          <div class="grid grid-cols-3 gap-[8px]">
            <n-checkbox v-for="w in weekdays" :key="w" :value="w" :disabled="w === sourceDay?.weekday">
              {{ getWeekdayName(w) }}
            </n-checkbox>
          </div>
        </n-checkbox-group>
        <div class="flex gap-[8px]">
          <n-button size="tiny" @click="copyTargets = [...weekdays]">{{ $t('smart.scheduleAllWeek') }}</n-button>
          <n-button size="tiny" @click="copyTargets = [...weekdayWorkdays]">{{ $t('smart.scheduleWorkDay') }}</n-button>
          <n-button size="tiny" @click="copyTargets = [...weekdayWeekend]">{{ $t('smart.scheduleWeekend') }}</n-button>
        </div>
      </div>
    </n-modal>
  </div>
</template>

<script lang="ts" setup>
  import { computed, ref, watch } from 'vue';
  import { useI18n } from 'vue-i18n';
  import { NIcon } from 'naive-ui';
  import { CloseOutline, CopyOutline, TrashOutline } from '@vicons/ionicons5';
  import {
    ALARM_DAY_SECONDS,
    ALARM_SCHEDULE_MAX_PERIODS,
    ALARM_SCHEDULE_MIN_PERIOD_SECONDS,
    alarmCreateLimits,
    alarmNeighborLimits,
    alarmPeriodRange,
    alarmTimeToSeconds,
    clampAlarmPeriod,
    hitAlarmPeriod,
    moveAlarmPeriod,
    secondsToAlarmTime,
    snapAlarmSeconds,
    Weekday,
    weekdayWorkdays,
    weekdayWeekend,
    weekdays,
    type AlarmDaySchedule,
    type AlarmPeriod,
    type AlarmSchedule,
    type AlarmTrackHit,
  } from '@/alarm-contract';

  type DragState = {
    weekday: Weekday;
    kind: AlarmTrackHit['kind'];
    index: number;
    originSeconds: number;
    grabOffset: number;
    start: number;
    end: number;
    minStart: number;
    maxEnd: number;
    moved: boolean;
  };

  function cloneSchedule(value: AlarmSchedule | undefined): AlarmSchedule {
    return JSON.parse(JSON.stringify(value ?? { days: [] }));
  }

  function sameSchedule(a: AlarmSchedule | undefined, b: AlarmSchedule | undefined): boolean {
    return JSON.stringify(a ?? { days: [] }) === JSON.stringify(b ?? { days: [] });
  }

  const props = defineProps<{
    modelValue: AlarmSchedule;
  }>();

  const emit = defineEmits<{
    (e: 'update:modelValue', value: AlarmSchedule): void;
  }>();

  const { t } = useI18n();
  const schedule = ref<AlarmSchedule>(cloneSchedule(props.modelValue));
  const selectedWeekday = ref<Weekday | null>(null);
  const selectedIndex = ref(-1);
  const hover = ref<{ weekday: Weekday; hit: AlarmTrackHit } | null>(null);
  const drag = ref<DragState | null>(null);
  const showCopyModal = ref(false);
  const sourceDay = ref<AlarmDaySchedule | null>(null);
  const copyTargets = ref<number[]>([]);

  watch(
    () => props.modelValue,
    (val) => {
      if (sameSchedule(val, schedule.value)) return;
      schedule.value = cloneSchedule(val);
      selectedWeekday.value = null;
      selectedIndex.value = -1;
    },
  );

  watch(
    schedule,
    (val) => {
      if (sameSchedule(val, props.modelValue)) return;
      emit('update:modelValue', cloneSchedule(val));
    },
    { deep: true },
  );

  const selectedDay = computed(() =>
    schedule.value.days.find((day) => day.weekday === selectedWeekday.value) || null,
  );

  const selectedPeriod = computed(() => {
    if (!selectedDay.value || selectedIndex.value < 0) return null;
    return selectedDay.value.periods[selectedIndex.value] || null;
  });

  function pad2(value: number) {
    return String(value).padStart(2, '0');
  }

  function formatClock(timeOrSeconds: string | number) {
    const sec =
      typeof timeOrSeconds === 'number' ? timeOrSeconds : alarmTimeToSeconds(timeOrSeconds);
    const clamped = Math.max(0, Math.min(ALARM_DAY_SECONDS, Math.round(sec)));
    if (clamped >= ALARM_DAY_SECONDS) return '24:00';
    return `${pad2(Math.floor(clamped / 3600))}:${pad2(Math.floor((clamped % 3600) / 60))}`;
  }

  function formatRangeLabel(start: string | number, end: string | number) {
    return `${formatClock(start)} – ${formatClock(end)}`;
  }

  function getWeekdayName(w: Weekday) {
    const names: Record<Weekday, string> = {
      [Weekday.Monday]: t('common.weekday.mon'),
      [Weekday.Tuesday]: t('common.weekday.tue'),
      [Weekday.Wednesday]: t('common.weekday.wed'),
      [Weekday.Thursday]: t('common.weekday.thu'),
      [Weekday.Friday]: t('common.weekday.fri'),
      [Weekday.Saturday]: t('common.weekday.sat'),
      [Weekday.Sunday]: t('common.weekday.sun'),
    };
    return names[w] || '';
  }

  function isSelected(weekday: Weekday, index: number) {
    return selectedWeekday.value === weekday && selectedIndex.value === index;
  }

  function getRangeStyle(start: number, end: number) {
    const from = Math.min(start, end);
    const to = Math.max(start, end);
    return {
      left: `${(from / ALARM_DAY_SECONDS) * 100}%`,
      width: `${(Math.max(to - from, 0) / ALARM_DAY_SECONDS) * 100}%`,
    };
  }

  function getPeriodStyle(period: AlarmPeriod) {
    const { start, end } = alarmPeriodRange(period);
    return getRangeStyle(start, end);
  }

  function clientXToSeconds(clientX: number, track: HTMLElement) {
    const rect = track.getBoundingClientRect();
    if (rect.width <= 0) return 0;
    const pct = Math.min(1, Math.max(0, (clientX - rect.left) / rect.width));
    return pct * ALARM_DAY_SECONDS;
  }

  function handleSecondsFor(track: HTMLElement) {
    const rect = track.getBoundingClientRect();
    if (rect.width <= 0) return ALARM_SCHEDULE_MIN_PERIOD_SECONDS;
    return Math.max(ALARM_SCHEDULE_MIN_PERIOD_SECONDS / 2, (10 / rect.width) * ALARM_DAY_SECONDS);
  }

  function findDay(weekday: Weekday) {
    return schedule.value.days.find((day) => day.weekday === weekday) || null;
  }

  function writePeriod(day: AlarmDaySchedule, index: number, start: number, end: number) {
    const next = clampAlarmPeriod(start, end, 0, ALARM_DAY_SECONDS);
    day.periods[index].start_time = secondsToAlarmTime(Math.min(next.start, next.end));
    day.periods[index].end_time = secondsToAlarmTime(Math.max(next.start, next.end));
  }

  function trackCursor(day: AlarmDaySchedule) {
    if (drag.value) {
      if (drag.value.kind === 'move') return 'grabbing';
      if (drag.value.kind === 'create') return 'ew-resize';
      return 'ew-resize';
    }
    if (hover.value?.weekday !== day.weekday) return 'crosshair';
    if (hover.value.hit.kind === 'move') return 'grab';
    if (hover.value.hit.kind === 'create') return 'crosshair';
    return 'ew-resize';
  }

  function onTrackPointerMove(day: AlarmDaySchedule, event: PointerEvent) {
    const track = event.currentTarget as HTMLElement;
    if (drag.value) {
      updateDrag(event.clientX, track);
      return;
    }
    const seconds = clientXToSeconds(event.clientX, track);
    hover.value = {
      weekday: day.weekday,
      hit: hitAlarmPeriod(day.periods, seconds, handleSecondsFor(track)),
    };
  }

  function onTrackPointerDown(day: AlarmDaySchedule, event: PointerEvent) {
    if (event.button !== undefined && event.button !== 0) return;
    const track = event.currentTarget as HTMLElement;
    const seconds = clientXToSeconds(event.clientX, track);
    const hit = hitAlarmPeriod(day.periods, seconds, handleSecondsFor(track));
    hover.value = { weekday: day.weekday, hit };

    if (hit.kind === 'create') {
      if (day.periods.length >= ALARM_SCHEDULE_MAX_PERIODS) return;
      const limits = alarmCreateLimits(day.periods, seconds);
      if (!limits || limits.maxEnd - limits.minStart < ALARM_SCHEDULE_MIN_PERIOD_SECONDS) return;
      const origin = snapAlarmSeconds(seconds);
      drag.value = {
        weekday: day.weekday,
        kind: 'create',
        index: -1,
        originSeconds: origin,
        grabOffset: 0,
        start: origin,
        end: origin,
        minStart: limits.minStart,
        maxEnd: limits.maxEnd,
        moved: false,
      };
      selectedWeekday.value = null;
      selectedIndex.value = -1;
    } else {
      const range = alarmPeriodRange(day.periods[hit.index]);
      const limits = alarmNeighborLimits(day.periods, hit.index);
      selectedWeekday.value = day.weekday;
      selectedIndex.value = hit.index;
      drag.value = {
        weekday: day.weekday,
        kind: hit.kind,
        index: hit.index,
        originSeconds: seconds,
        grabOffset: seconds - range.start,
        start: range.start,
        end: range.end,
        minStart: limits.minStart,
        maxEnd: limits.maxEnd,
        moved: false,
      };
    }

    track.setPointerCapture(event.pointerId);
  }

  function updateDrag(clientX: number, track: HTMLElement) {
    const current = drag.value;
    if (!current) return;
    const day = findDay(current.weekday);
    if (!day) return;
    const seconds = clientXToSeconds(clientX, track);
    if (Math.abs(seconds - current.originSeconds) >= 30) current.moved = true;
    const snapped = snapAlarmSeconds(seconds);

    if (current.kind === 'create') {
      current.start = Math.max(current.minStart, Math.min(current.originSeconds, snapped));
      current.end = Math.min(current.maxEnd, Math.max(current.originSeconds, snapped));
      return;
    }

    let next = { start: current.start, end: current.end };
    if (current.kind === 'move') {
      next = moveAlarmPeriod(
        current.start,
        current.end,
        snapAlarmSeconds(seconds - current.grabOffset),
        current.minStart,
        current.maxEnd,
      );
    } else if (current.kind === 'resize-start') {
      next = clampAlarmPeriod(snapped, current.end, current.minStart, current.maxEnd);
    } else {
      next = clampAlarmPeriod(current.start, snapped, current.minStart, current.maxEnd);
    }
    writePeriod(day, current.index, next.start, next.end);
  }

  function onTrackPointerUp(event: PointerEvent) {
    const current = drag.value;
    const track = event.currentTarget as HTMLElement;
    if (track.hasPointerCapture(event.pointerId)) {
      track.releasePointerCapture(event.pointerId);
    }
    if (!current) return;

    const day = findDay(current.weekday);
    if (current.kind === 'create' && day && current.moved && current.end - current.start >= ALARM_SCHEDULE_MIN_PERIOD_SECONDS) {
      day.periods.push({
        start_time: secondsToAlarmTime(Math.min(current.start, current.end)),
        end_time: secondsToAlarmTime(Math.max(current.start, current.end)),
      });
      selectedWeekday.value = day.weekday;
      selectedIndex.value = day.periods.length - 1;
    }

    drag.value = null;
  }

  function onSelectedTime(edge: 'start' | 'end', value: string | null) {
    if (!selectedDay.value || !selectedPeriod.value || !value) return;
    const range = alarmPeriodRange(selectedPeriod.value);
    const limits = alarmNeighborLimits(selectedDay.value.periods, selectedIndex.value);
    const next = clampAlarmPeriod(
      edge === 'start' ? alarmTimeToSeconds(value) : range.start,
      edge === 'end' ? alarmTimeToSeconds(value) : range.end,
      limits.minStart,
      limits.maxEnd,
    );
    writePeriod(selectedDay.value, selectedIndex.value, next.start, next.end);
  }

  function removeSelectedPeriod() {
    if (!selectedDay.value || selectedIndex.value < 0) return;
    selectedDay.value.periods.splice(selectedIndex.value, 1);
    selectedWeekday.value = null;
    selectedIndex.value = -1;
  }

  function openCopyModal(day: AlarmDaySchedule) {
    sourceDay.value = day;
    copyTargets.value = [];
    showCopyModal.value = true;
  }

  function confirmCopy() {
    if (!sourceDay.value) return;
    const periodsJson = JSON.stringify(sourceDay.value.periods);
    schedule.value.days.forEach((day) => {
      if (copyTargets.value.includes(day.weekday)) {
        day.periods = JSON.parse(periodsJson);
      }
    });
    showCopyModal.value = false;
  }
</script>

<style scoped>
  .has-time-float {
    padding-top: 22px;
  }

  .schedule-track {
    height: 28px;
    border-radius: 4px;
    overflow: visible;
    touch-action: none;
    user-select: none;
  }

  .schedule-bar {
    pointer-events: none;
    background: color-mix(in srgb, var(--color-primary) 42%, transparent);
    box-shadow: inset 1px 0 0 color-mix(in srgb, var(--color-primary) 70%, transparent),
      inset -1px 0 0 color-mix(in srgb, var(--color-primary) 70%, transparent);
  }

  .schedule-bar.is-draft {
    background: color-mix(in srgb, var(--color-primary) 28%, transparent);
  }

  .schedule-bar.is-selected {
    background: color-mix(in srgb, var(--color-primary) 68%, transparent);
    z-index: 1;
  }

  .schedule-bar.is-selected::before,
  .schedule-bar.is-selected::after {
    content: '';
    position: absolute;
    top: 3px;
    bottom: 3px;
    width: 4px;
    border-radius: 2px;
    background: #fff;
  }

  .schedule-bar.is-selected::before {
    left: 2px;
  }

  .schedule-bar.is-selected::after {
    right: 2px;
  }

  .schedule-bar-time {
    position: absolute;
    inset: 0 8px;
    display: flex;
    align-items: center;
    justify-content: center;
    overflow: hidden;
    color: #fff;
    font-size: 11px;
    font-weight: 600;
    line-height: 1;
    white-space: nowrap;
    pointer-events: none;
  }

  .schedule-time-float {
    position: absolute;
    left: 50%;
    bottom: calc(100% + 4px);
    transform: translateX(-50%);
    display: inline-flex;
    align-items: center;
    gap: 4px;
    padding: 1px 4px 1px 6px;
    border: 1px solid color-mix(in srgb, var(--color-primary) 35%, #d1d5db);
    border-radius: 4px;
    background: #fff;
    color: var(--color-primary);
    font-size: 12px;
    font-weight: 600;
    line-height: 18px;
    white-space: nowrap;
    pointer-events: none;
    z-index: 2;
  }

  .schedule-delete {
    display: inline-flex;
    align-items: center;
    justify-content: center;
    width: 18px;
    height: 18px;
    margin: 0;
    padding: 0;
    border: 0;
    border-radius: 50%;
    background: transparent;
    color: var(--color-primary);
    cursor: pointer;
    pointer-events: auto;
  }

  .schedule-delete:hover {
    background: color-mix(in srgb, var(--color-primary) 12%, transparent);
  }

  .is-dragging {
    cursor: ew-resize;
  }

  html.is-mobile .schedule-track {
    height: 36px;
  }

  html.is-mobile .schedule-delete {
    width: 22px;
    height: 22px;
  }

  html.is-mobile .schedule-day {
    gap: 8px;
  }

  html.is-mobile .schedule-weekday {
    width: 40px;
    font-size: 12px;
  }

  html.is-mobile .schedule-copy {
    width: 44px;
    height: 44px;
    min-width: 44px;
  }

  html.is-mobile .schedule-scale,
  html.is-mobile .schedule-hint {
    margin-left: 48px;
    padding-right: 52px;
  }

  html.is-mobile .alarm-schedule-editor :deep(.n-time-picker) {
    width: 100%;
    max-width: 100%;
  }
</style>
