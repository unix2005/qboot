<script setup lang="ts">
import AmapView from '@/components/amap/AmapView.vue'
import GlassToolbar from '@/components/glass/GlassToolbar.vue'
</script>

<template>
  <div class="page">
    <GlassToolbar clear>
      <strong>地图监控</strong>
      <span class="spacer" />
      <n-button size="small" quaternary>图层</n-button>
      <n-button size="small" quaternary>定位</n-button>
    </GlassToolbar>
    <AmapView :height="'calc(100vh - 170px)'" />
  </div>
</template>

<style scoped>
.page {
  display: flex;
  flex-direction: column;
  gap: 14px;
}
.spacer {
  flex: 1;
}
</style>
