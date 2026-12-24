import { defineStore } from 'pinia'
import { ref } from 'vue'
import { setUnauthorizedHandler } from '@/services/http'

export const useAuthStore = defineStore('auth', () => {
  // 会话凭证由后端 HttpOnly Cookie 承载，这里只存展示用 userCode，不存 Token
  const userCode = ref<string | null>(import.meta.env.DEV ? 'qiaoshui' : null)
  setUnauthorizedHandler(() => {
    userCode.value = null
  })

  function setUser(code: string): void {
    userCode.value = code
  }

  function clear(): void {
    userCode.value = null
  }

  return { userCode, setUser, clear }
})
