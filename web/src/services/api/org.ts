import { request } from '@/services/http'

export function searchOrg(params: {
  orgName?: string
  offset?: number
  size?: number
}): Promise<unknown> {
  return request<unknown>({ method: 'GET', url: '/org/search', params })
}
