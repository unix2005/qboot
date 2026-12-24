import { request } from '@/services/http'
import type { OrgNode, PageResult } from '@/types/api'

export function fetchOrgTree(): Promise<OrgNode[]> {
  return request<OrgNode[]>({ method: 'GET', url: '/orgTree/' })
}

export function fetchOrgTreeFlat(offset = 0, size = 200): Promise<PageResult<OrgNode>> {
  return request<PageResult<OrgNode>>({
    method: 'GET',
    url: '/orgTree/flat',
    params: { offset, size }
  })
}
