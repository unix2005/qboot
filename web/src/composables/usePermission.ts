import { usePermissionStore } from '@/stores/permission'

export type ButtonAction = 'SEARCH' | 'ADD' | 'UPDATE' | 'DELETE' | 'PURGE'

export function usePermission() {
  const store = usePermissionStore()

  function has(code: string): boolean {
    return store.has(code)
  }

  function hasAny(codes: string[]): boolean {
    return codes.some((code) => store.has(code))
  }

  function can(action: ButtonAction, resource: string): boolean {
    return store.has(`${resource}_${action}`)
  }

  return { has, hasAny, can, permissions: () => store.permissions }
}
