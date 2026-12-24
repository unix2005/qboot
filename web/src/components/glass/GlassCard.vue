<script setup lang="ts">
import { ref, toRef } from 'vue'
import { useGlassRefraction } from '@/composables/useGlassRefraction'

const props = withDefaults(
  defineProps<{
    capsule?: boolean
    clear?: boolean
    tinted?: boolean
    /** 仅对少量浮层开启 Chromium 折射；默认关闭以保持 Tier 1 全浏览器一致 */
    refract?: boolean
  }>(),
  { capsule: false, clear: false, tinted: false, refract: false }
)

const el = ref<HTMLElement | null>(null)
useGlassRefraction(el, { enabled: toRef(props, 'refract'), radius: 24, bezel: 20, strength: 36 })
</script>

<script lang="ts">
export default { inheritAttrs: false }
</script>

<template>
  <section
    ref="el"
    class="glass glass--interactive glass--card"
    :class="{
      'glass--capsule': capsule,
      'glass--clear': clear,
      'glass--tinted': tinted
    }"
    v-bind="$attrs"
  >
    <slot />
  </section>
</template>
