<template>
  <div class="live-page h-full flex flex-col min-h-0">
    <button type="button" class="live-exit" :aria-label="t('common.back')" @click="goHome">
      <n-icon :size="22" aria-hidden="true">
        <ChevronBackOutline />
      </n-icon>
    </button>
    <div class="video-area flex-1 flex flex-col min-h-0 px-[16px]">
      <div class="video-slot flex-1 min-h-0 flex items-center justify-center" data-video-fill>
        <WebRTCVideo
          class="live-video"
          upscale
          :streamId="String(activeStreamId)"
          :actions="['shutter']"
        />
      </div>
      <div v-if="channels.length > 1" class="stream-bar">
        <button
          v-for="ch in channels"
          :key="ch.id"
          type="button"
          class="stream-chip"
          :class="{ active: activeStreamId === ch.id }"
          @click="activeStreamId = ch.id"
        >
          {{ ch.id }}
        </button>
      </div>
    </div>
  </div>
</template>

<script lang="ts" setup>
  import { onMounted, ref } from 'vue';
  import { useRouter } from 'vue-router';
  import { useI18n } from 'vue-i18n';
  import { ChevronBackOutline } from '@vicons/ionicons5';
  import { getStreamingChannels, type StreamChannel } from '@/api';
  import WebRTCVideo from '@/components/WebRTCVideo/index.vue';

  const { t } = useI18n();
  const router = useRouter();
  const activeStreamId = ref(101);
  const channels = ref<StreamChannel[]>([]);

  function goHome() {
    void router.push('/home');
  }

  onMounted(async () => {
    try {
      const list = await getStreamingChannels();
      channels.value = Array.isArray(list) ? list : [];
      if (channels.value.length) {
        activeStreamId.value = channels.value[0].id || 101;
      }
    } catch {
      channels.value = [{ id: 101 } as StreamChannel];
    }
  });
</script>

<style scoped>
  .live-page {
    position: relative;
    background: #f3f1ec;
  }

  .live-exit {
    display: none;
  }
  .live-video :deep(.webrtc-video-root) {
    overflow: hidden;
    border-radius: 8px;
  }
  .stream-bar {
    display: flex;
    flex-shrink: 0;
    gap: 8px;
    padding: 12px 0 16px;
  }
  .stream-chip {
    border: 1px solid #d6d3d1;
    background: #fff;
    border-radius: 6px;
    padding: 4px 12px;
    font-size: 13px;
    color: #57534e;
    cursor: pointer;
  }
  .stream-chip.active {
    border-color: #0f766e;
    color: #0f766e;
    font-weight: 600;
  }
</style>
<style scoped lang="less">
  html.is-mobile .video-area {
    padding-left: 0 !important;
    padding-right: 0 !important;
  }

  html.is-mobile .live-video :deep(.webrtc-video-root) {
    border-radius: 0;
  }

  html.is-mobile .stream-bar {
    flex-wrap: nowrap;
    overflow-x: auto;
    padding-right: 16px;
    padding-left: 16px;
    -webkit-overflow-scrolling: touch;
  }

  html.is-mobile .stream-chip {
    box-sizing: border-box;
    flex: 0 0 auto;
    min-width: 44px;
    min-height: 44px;
    padding: 0 12px;
    font-size: 14px;
  }

  html.is-mobile-landscape .live-exit {
    position: absolute;
    top: 8px;
    left: 8px;
    z-index: 5;
    display: inline-flex;
    align-items: center;
    justify-content: center;
    width: 44px;
    height: 44px;
    padding: 0;
    color: #fff;
    cursor: pointer;
    background: rgba(15, 23, 42, 0.45);
    border: 0;
    border-radius: 8px;
  }

  html.is-mobile-landscape .stream-bar {
    position: absolute;
    bottom: 8px;
    left: 50%;
    z-index: 5;
    width: auto;
    max-width: calc(100% - 24px);
    padding: 0;
    pointer-events: none;
    background: transparent;
    transform: translateX(-50%);
  }

  html.is-mobile-landscape .stream-chip {
    color: #fff;
    pointer-events: auto;
    background: rgba(15, 23, 42, 0.45);
    border-color: transparent;
  }

  html.is-mobile-landscape .stream-chip.active {
    color: #fff;
    background: rgba(15, 118, 110, 0.72);
    border-color: transparent;
  }
</style>
