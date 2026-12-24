<script setup lang="ts">
withDefaults(defineProps<{ clear?: boolean }>(), { clear: false })
</script>

<template>
  <div
    class="glass glass--capsule glass--interactive"
    :class="{ 'glass--clear': clear }"
    role="toolbar"
  >
    <slot />
  </div>
</template>

<style scoped>
div {
  display: inline-flex;
  align-items: center;
  gap: 10px;
  padding: 6px 14px;
  min-height: var(--lg-btn-md);
}
</style>
