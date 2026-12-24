import { request } from '@/services/http'

export interface DictItem {
  id_no: number
  dict_type: string
  dict_code: string
  dict_label: string
  dict_sort?: number
  is_status?: number
}

export function fetchDictTypes(): Promise<string[]> {
  return request<string[]>({ method: 'GET', url: '/dict/types' })
}

export function searchDict(params: {
  dictType?: string
  offset?: number
  size?: number
}): Promise<DictItem[]> {
  return request<DictItem[]>({ method: 'GET', url: '/dict/search', params })
}
