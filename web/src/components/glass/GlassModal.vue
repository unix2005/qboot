<script setup lang="ts">
withDefaults(defineProps<{ show: boolean; title?: string; width?: number }>(), {
  title: '',
  width: 480
})
const emit = defineEmits<{ 'update:show': [value: boolean] }>()
</script>

<template>
  <n-modal
    :show="show"
    :width="width"
    preset="card"
    :bordered="false"
    :mask-closable="true"
    :style="{ background: 'transparent', padding: 0, boxShadow: 'none' }"
    @update:show="(v: boolean) => emit('update:show', v)"
  >
    <section class="glass glass--card">
      <h3 v-if="title" class="modal-title">{{ title }}</h3>
      <slot />
    </section>
  </n-modal>
</template>

<style scoped>
.modal-title {
  margin: 0 0 14px;
  font-size: 16px;
  font-weight: 600;
}
</style>
