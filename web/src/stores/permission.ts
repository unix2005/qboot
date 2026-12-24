import { defineStore } from 'pinia'
import { ref } from 'vue'
import { fetchUserPermission } from '@/services/api/auth'
import type { DataPermission, Permission, Role } from '@/types/api'

export const usePermissionStore = defineStore('permission', () => {
  const roles = ref<Role[]>([])
  const permissions = ref<Permission[]>([])
  const funcIds = ref<Set<number>>(new Set())
  const dataPermissions = ref<DataPermission[]>([])
  const loaded = ref(false)

  function has(code: string): boolean {
    return permissions.value.some((p) => p.perm_code === code)
  }

  function hasFunc(funcId: number): boolean {
    return funcIds.value.has(funcId)
  }

  async function load(userCode: string): Promise<void> {
    const data = await fetchUserPermission(userCode)
    roles.value = data.roles
    permissions.value = data.permissions
    funcIds.value = new Set(data.funcs.map((f) => f.func_id))
    dataPermissions.value = data.dataPermissions
    loaded.value = true
  }

  function clear(): void {
    roles.value = []
    permissions.value = []
    funcIds.value = new Set()
    dataPermissions.value = []
    loaded.value = false
  }

  return { roles, permissions, funcIds, dataPermissions, loaded, has, hasFunc, load, clear }
})
