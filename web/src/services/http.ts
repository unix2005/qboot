import axios, { AxiosError, type AxiosInstance } from 'axios'
import type { ApiResult } from '@/types/api'

type UnauthorizedHandler = () => void
let onUnauthorized: UnauthorizedHandler | null = null

export function setUnauthorizedHandler(handler: UnauthorizedHandler | null): void {
  onUnauthorized = handler
}

function readCookie(name: string): string | null {
  const prefix = `${name}=`
  for (const part of document.cookie.split('; ')) {
    if (part.startsWith(prefix)) return decodeURIComponent(part.slice(prefix.length))
  }
  return null
}

export const http: AxiosInstance = axios.create({
  baseURL: import.meta.env.VITE_API_BASE || '/api',
  withCredentials: true,
  timeout: 15000,
  headers: { 'Content-Type': 'application/json' }
})

http.interceptors.request.use((config) => {
  // 会话凭证走 HttpOnly Cookie；CSRF 采用双重提交 Cookie 模式
  const csrf = readCookie('XSRF-TOKEN')
  if (csrf) config.headers['X-XSRF-TOKEN'] = csrf
  return config
})

http.interceptors.response.use(
  (response) => response,
  (error: AxiosError<ApiResult<unknown>>) => {
    const status = error.response?.status
    if (status === 401) onUnauthorized?.()
    return Promise.reject(error)
  }
)

export async function request<T>(config: Parameters<AxiosInstance['request']>[0]): Promise<T> {
  const response = await http.request<ApiResult<T> | T>(config)
  const payload = response.data
  if (payload && typeof payload === 'object' && 'code' in payload) {
    const result = payload as ApiResult<T>
    if (result.code !== 0) throw new Error(result.message || `请求失败：${result.code}`)
    return result.data
  }
  return payload as T
}
