<template>
  <div
    ref="rootRef"
    class="alarm-region-mark"
    :class="{ 'is-drawing': drawing }"
    :style="drawing ? { cursor: polygonCursor } : undefined"
    tabindex="0"
    @click="onStageClick"
    @dblclick.prevent.stop="onStageDblClick"
    @pointermove="onStageMove"
    @keydown.delete.prevent="removeSelected"
    @keydown.backspace.prevent="removeSelected"
    @keydown.esc.prevent="cancelDrawing"
  >
    <svg class="alarm-region-svg">
      <g v-for="region in displayRegions" :key="region.id">
        <polygon
          v-if="region.closed"
          class="hit-area"
          :stroke-width="hitWidth"
          stroke="transparent"
          fill="rgba(255,255,255,0.08)"
          :points="region.attr"
          :style="{ cursor: drawing ? polygonCursor : 'move' }"
          @pointerdown.stop="onBodyDown($event, region.id)"
          @click.stop="onRegionClick(region.id)"
        />
        <polyline
          v-else
          class="hit-area"
          :stroke-width="hitWidth"
          stroke="transparent"
          fill="none"
          :points="region.attr"
          :style="{ cursor: drawing ? polygonCursor : 'move' }"
          @pointerdown.stop="onBodyDown($event, region.id)"
          @click.stop="onRegionClick(region.id)"
        />
        <polygon
          v-if="region.closed"
          class="poly-outer"
          stroke-width="3"
          stroke="#000"
          fill="none"
          :points="region.attr"
          pointer-events="none"
        />
        <polygon
          v-if="region.closed"
          class="poly-inner"
          stroke-width="1"
          stroke="#fff"
          fill="none"
          :points="region.attr"
          pointer-events="none"
        />
        <polyline
          v-else
          class="poly-outer"
          stroke-width="3"
          stroke="#000"
          fill="none"
          :points="region.attr"
          pointer-events="none"
        />
        <polyline
          v-else
          class="poly-inner"
          stroke-width="1"
          stroke="#fff"
          fill="none"
          :points="region.attr"
          pointer-events="none"
        />
        <circle
          v-for="(point, index) in region.points"
          v-show="selectedId === region.id || !region.closed"
          :key="`${region.id}-${index}`"
          :cx="point.x"
          :cy="point.y"
          :r="vertexRadius"
          fill="#fff"
          stroke="#fff"
          :style="{ cursor: drawing ? polygonCursor : 'move' }"
          @pointerdown.stop="onVertexDown($event, region.id, index)"
        />
        <text
          v-if="region.points.length"
          class="region-label"
          :x="region.points[0].x + 8"
          :y="region.points[0].y - 8"
          pointer-events="none"
        >{{ 'R' + region.id }}</text>
      </g>

      <polygon
        v-if="drawing && draftPreview.length"
        stroke-width="3"
        stroke="#000"
        fill="none"
        :points="draftAttr"
        pointer-events="none"
      />
      <polygon
        v-if="drawing && draftPreview.length"
        stroke-width="1"
        stroke="#fff"
        fill="none"
        :points="draftAttr"
        pointer-events="none"
      />
      <circle
        v-for="(point, index) in draft"
        :key="`draft-${index}`"
        :cx="point.x"
        :cy="point.y"
        :r="index === 0 && draft.length >= ALARM_REGION_MIN_POINTS ? vertexRadius + 2 : vertexRadius"
        :fill="index === 0 && draft.length >= ALARM_REGION_MIN_POINTS ? '#2080f0' : '#fff'"
        stroke="#fff"
        pointer-events="none"
      />
    </svg>
  </div>
</template>

<script lang="ts" setup>
  import { computed, ref, watch } from 'vue';
  import { NET_MAX_MARKER_POINTS, type AlarmRegion, type AlarmRegionPoint } from '@/alarm-contract';
  import { useBreakpoint } from '@/composables/useBreakpoint';
  import polygonCursorUrl from '@/resource/images/polygon.svg?url';
  import {
    ALARM_REGION_MIN_POINTS,
    alarmRegionCloseRadius,
    alarmRegionDragThreshold,
    alarmRegionHitWidth,
    alarmRegionPointsAttr,
    alarmRegionVertexRadius,
    canAddAlarmRegion,
    clampAlarmRegionPoint,
    clampAlarmRegionPoints,
    cloneAlarmRegionPoints,
    isNearAlarmRegionPoint,
    nextAlarmRegionId,
    scaleAlarmRegionPoints,
    unscaleAlarmRegionPoints,
  } from './alarm-region';

  const props = defineProps<{
    modelValue: AlarmRegion[];
    drawing: boolean;
    selectedId: number | null;
    scale: number;
    videoWidth: number;
    videoHeight: number;
  }>();

  const emit = defineEmits<{
    (event: 'update:modelValue', value: AlarmRegion[]): void;
    (event: 'update:drawing', value: boolean): void;
    (event: 'update:selectedId', value: number | null): void;
    (event: 'update:draftCount', value: number): void;
  }>();

  const rootRef = ref<HTMLElement | null>(null);
  const mouse = ref<AlarmRegionPoint>({ x: 0, y: 0 });
  const draft = ref<AlarmRegionPoint[]>([]);
  const polygonCursor = `url("${polygonCursorUrl}") 12 12, auto`;
  const { isMobile } = useBreakpoint();
  const vertexRadius = computed(() => alarmRegionVertexRadius(isMobile.value));
  const hitWidth = computed(() => alarmRegionHitWidth(isMobile.value));
  const closeRadius = computed(() => alarmRegionCloseRadius(isMobile.value));

  let dragActive = false;
  let skipClick = false;

  const scale = computed(() => (props.scale > 0 ? props.scale : 1));

  const displayRegions = computed(() =>
    props.modelValue.map((region) => {
      const points = scaleAlarmRegionPoints(region.points, scale.value);
      return {
        id: region.id,
        closed: region.points.length >= ALARM_REGION_MIN_POINTS,
        points,
        attr: alarmRegionPointsAttr(points),
      };
    }),
  );

  const draftPreview = computed(() => {
    if (!props.drawing) return [] as AlarmRegionPoint[];
    if (draft.value.length >= NET_MAX_MARKER_POINTS) return draft.value;
    return [...draft.value, mouse.value];
  });

  const draftAttr = computed(() => alarmRegionPointsAttr(draftPreview.value));

  watch(
    () => props.drawing,
    (drawing) => {
      if (!drawing) draft.value = [];
    },
  );

  watch(
    draft,
    (points) => {
      emit('update:draftCount', points.length);
    },
    { deep: true, immediate: true },
  );

  function localPoint(event: PointerEvent | MouseEvent): AlarmRegionPoint {
    const el = rootRef.value;
    if (!el) return { x: 0, y: 0 };
    const rect = el.getBoundingClientRect();
    return { x: event.clientX - rect.left, y: event.clientY - rect.top };
  }

  function patchRegion(id: number, points: AlarmRegionPoint[]) {
    emit(
      'update:modelValue',
      props.modelValue.map((region) => (region.id === id ? { ...region, points } : region)),
    );
  }

  function startPointerDrag(
    event: PointerEvent,
    onMove: (dx: number, dy: number) => void,
  ) {
    if (event.button !== 0 && event.pointerType === 'mouse') return;
    event.preventDefault();
    dragActive = true;
    skipClick = false;
    const startX = event.clientX;
    const startY = event.clientY;

    const handleMove = (moveEvent: PointerEvent) => {
      const dx = moveEvent.clientX - startX;
      const dy = moveEvent.clientY - startY;
      const threshold = alarmRegionDragThreshold(isMobile.value);
      if (Math.abs(dx) <= threshold && Math.abs(dy) <= threshold) return;
      skipClick = true;
      onMove(dx, dy);
    };
    const handleUp = () => {
      dragActive = false;
      window.removeEventListener('pointermove', handleMove);
      window.removeEventListener('pointerup', handleUp);
      window.removeEventListener('pointercancel', handleUp);
    };
    window.addEventListener('pointermove', handleMove);
    window.addEventListener('pointerup', handleUp);
    window.addEventListener('pointercancel', handleUp);
  }

  function onStageMove(event: PointerEvent) {
    if (!props.drawing || dragActive) return;
    mouse.value = localPoint(event);
  }

  function completeDraft() {
    if (draft.value.length < ALARM_REGION_MIN_POINTS) return;
    if (!canAddAlarmRegion(props.modelValue)) {
      draft.value = [];
      emit('update:drawing', false);
      return;
    }
    const points = clampAlarmRegionPoints(
      unscaleAlarmRegionPoints(draft.value, scale.value),
      props.videoWidth,
      props.videoHeight,
    );
    const id = nextAlarmRegionId(props.modelValue);
    emit('update:modelValue', [...props.modelValue, { id, points }]);
    emit('update:selectedId', id);
    draft.value = [];
    emit('update:drawing', false);
  }

  function onStageClick(event: MouseEvent) {
    if (skipClick) {
      skipClick = false;
      return;
    }
    if (!props.drawing) {
      emit('update:selectedId', null);
      return;
    }
    if (event.detail > 1) return;
    mouse.value = localPoint(event);
    if (
      draft.value.length >= ALARM_REGION_MIN_POINTS
      && isNearAlarmRegionPoint(mouse.value, draft.value[0], closeRadius.value)
    ) {
      completeDraft();
      return;
    }
    draft.value = [...draft.value, { ...mouse.value }];
    if (draft.value.length >= NET_MAX_MARKER_POINTS) completeDraft();
  }

  function onStageDblClick() {
    if (!props.drawing) return;
    completeDraft();
  }

  function onRegionClick(id: number) {
    if (props.drawing || skipClick) return;
    emit('update:selectedId', id);
  }

  function onBodyDown(event: PointerEvent, id: number) {
    if (props.drawing) return;
    const region = props.modelValue.find((item) => item.id === id);
    if (!region) return;
    emit('update:selectedId', id);
    const snapshot = cloneAlarmRegionPoints(region.points);
    startPointerDrag(event, (dx, dy) => {
      const next = snapshot.map((point) =>
        clampAlarmRegionPoint(
          {
            x: point.x + dx / scale.value,
            y: point.y + dy / scale.value,
          },
          props.videoWidth,
          props.videoHeight,
        ),
      );
      patchRegion(id, next);
    });
  }

  function onVertexDown(event: PointerEvent, id: number, index: number) {
    if (props.drawing) return;
    const region = props.modelValue.find((item) => item.id === id);
    if (!region || !region.points[index]) return;
    emit('update:selectedId', id);
    const snapshot = cloneAlarmRegionPoints(region.points);
    startPointerDrag(event, (dx, dy) => {
      const next = cloneAlarmRegionPoints(snapshot);
      next[index] = clampAlarmRegionPoint(
        {
          x: snapshot[index].x + dx / scale.value,
          y: snapshot[index].y + dy / scale.value,
        },
        props.videoWidth,
        props.videoHeight,
      );
      patchRegion(id, next);
    });
  }

  function removeSelected() {
    if (props.drawing || props.selectedId == null) return;
    emit(
      'update:modelValue',
      props.modelValue.filter((region) => region.id !== props.selectedId),
    );
    emit('update:selectedId', null);
  }

  function cancelDrawing() {
    if (!props.drawing) return;
    draft.value = [];
    emit('update:drawing', false);
  }

  defineExpose({
    completeDraft,
    cancelDrawing,
  });
</script>

<style lang="less" scoped>
  .alarm-region-mark {
    position: absolute;
    inset: 0;
    z-index: 2;
    user-select: none;
    touch-action: none;
    outline: none;
    -webkit-tap-highlight-color: transparent;
  }

  .alarm-region-svg {
    position: absolute;
    inset: 0;
    width: 100%;
    height: 100%;
    overflow: visible;
  }

  .is-drawing .hit-area {
    pointer-events: none;
  }

  .poly-outer,
  .poly-inner {
    outline: none;
  }

  .region-label {
    fill: #fff;
    font-size: 12px;
    paint-order: stroke;
    stroke: #000;
    stroke-width: 3px;
  }
</style>

<style lang="less">
  html.is-mobile .alarm-region-mark .region-label {
    font-size: 14px;
  }
</style>
