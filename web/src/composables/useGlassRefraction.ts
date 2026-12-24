import { onBeforeUnmount, onMounted, unref, type Ref } from 'vue'
import { enableRefraction, type RefractionOptions } from './make_displacement_map'

/**
 * Tier 2 可选折射增强：仅 Chromium 且 enabled 为 true 时生效，
 * 其他引擎或关闭时自动保持 Tier 1 CSS 玻璃。
 * 仅对少量浮层元素开启，避免影响大列表与地图性能。
 */
export function useGlassRefraction(
  el: Ref<HTMLElement | null>,
  opts?: RefractionOptions & { enabled?: boolean | Ref<boolean> }
) {
  let dispose: (() => void) | null = null

  onMounted(() => {
    if (el.value && unref(opts?.enabled ?? true)) {
      dispose = enableRefraction(el.value, opts)
    }
  })

  onBeforeUnmount(() => {
    dispose?.()
    dispose = null
  })
}
