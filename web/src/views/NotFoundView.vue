<script setup lang="ts">
import GlassCard from '@/components/glass/GlassCard.vue'
</script>

<template>
  <div class="not-found">
    <GlassCard class="card">
      <h1>404</h1>
      <p>页面不存在或当前账号无权访问</p>
      <n-button type="primary" @click="$router.replace('/')">返回工作台</n-button>
    </GlassCard>
  </div>
</template>

<style scoped>
.not-found {
  min-height: 100vh;
  display: grid;
  place-items: center;
}
.card {
  padding: 32px 40px;
  text-align: center;
}
h1 {
  margin: 0 0 8px;
  font-size: 40px;
}
p {
  margin: 0 0 20px;
  opacity: 0.85;
}
</style>
