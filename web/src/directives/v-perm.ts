import type { Directive } from 'vue'
import { usePermissionStore } from '@/stores/permission'

/**
 * 按钮级权限显隐：v-perm="'AUTH_DATA_PERM_DELETE'" 或 v-perm="['A','B']"（任一命中）。
 * 空字符串/空数组表示不限制。仅控制 UI 展示；真正的越权防护必须由后端接口校验。
 */
export const vPerm: Directive<HTMLElement, string | string[]> = {
  mounted(el, binding) {
    const store = usePermissionStore()
    const codes = Array.isArray(binding.value) ? binding.value : [binding.value]
    if (codes.length === 0 || codes.every((c) => !c)) return
    if (!codes.some((code) => store.has(code))) el.remove()
  }
}
