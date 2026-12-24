<script setup lang="ts">
import { onBeforeUnmount, onMounted, ref, shallowRef } from 'vue'
import AMapLoader from '@amap/amap-jsapi-loader'

interface AmapMap {
  destroy(): void
  addControl(control: unknown): void
}

const props = withDefaults(
  defineProps<{
    center?: [number, number]
    zoom?: number
    height?: string
  }>(),
  { center: () => [116.397428, 39.90923], zoom: 11, height: '520px' }
)

const container = ref<HTMLElement | null>(null)
const map = shallowRef<AmapMap | null>(null)
const error = ref('')

onMounted(async () => {
  const key = import.meta.env.VITE_AMAP_KEY
  if (!key) {
    error.value =
      '未配置 VITE_AMAP_KEY：请在 .env.local 填写高德 Web 端 Key 并在控制台配置域名白名单'
    return
  }

  ;(window as Window & { _AMapSecurityConfig?: { securityJsCode: string } })._AMapSecurityConfig = {
    securityJsCode: import.meta.env.VITE_AMAP_SECURITY_CODE || ''
  }

  try {
    const AMap = await AMapLoader.load({
      key,
      version: '2.0',
      plugins: ['AMap.Scale', 'AMap.ToolBar', 'AMap.InfoWindow']
    })
    if (!container.value) return
    const instance = new AMap.Map(container.value, {
      zoom: props.zoom,
      center: props.center,
      viewMode: '2D'
    }) as AmapMap
    instance.addControl(new AMap.Scale())
    instance.addControl(new AMap.ToolBar())
    map.value = instance
  } catch (err) {
    error.value = err instanceof Error ? err.message : '高德地图加载失败'
  }
})

onBeforeUnmount(() => {
  map.value?.destroy()
  map.value = null
})
</script>

<template>
  <div class="amap-wrap">
    <div ref="container" class="amap-container" :style="{ height }" aria-label="高德地图" />
    <div v-if="error" class="glass glass--card amap-error" role="alert">{{ error }}</div>
  </div>
</template>

<style scoped>
.amap-wrap {
  position: relative;
  width: 100%;
}
.amap-container {
  width: 100%;
  border-radius: 18px;
  overflow: hidden;
  border: 1px solid rgba(255, 255, 255, 0.16);
}
.amap-error {
  position: absolute;
  inset: 16px;
  display: grid;
  place-items: center;
  padding: 24px;
  text-align: center;
}
</style>
