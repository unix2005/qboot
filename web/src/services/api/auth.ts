import { request } from '@/services/http'
import type { Permission, Role, UserPermission } from '@/types/api'

export function fetchUserPermission(userCode: string): Promise<UserPermission> {
  return request<UserPermission>({
    method: 'GET',
    url: '/auth/user-permission',
    params: { userCode }
  })
}

export function fetchRoles(params: { offset?: number; size?: number } = {}): Promise<Role[]> {
  return request<Role[]>({ method: 'GET', url: '/auth/roles', params })
}

export function fetchPermissions(
  params: { offset?: number; size?: number } = {}
): Promise<Permission[]> {
  return request<Permission[]>({ method: 'GET', url: '/auth/perms', params })
}
