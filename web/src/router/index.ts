import { createRouter, createWebHistory, type RouteRecordRaw } from 'vue-router'
import { useAuthStore } from '@/stores/auth'
import { usePermissionStore } from '@/stores/permission'

const routes: RouteRecordRaw[] = [
  {
    path: '/login',
    name: 'login',
    component: () => import('@/views/LoginView.vue'),
    meta: { title: '登录', requiresAuth: false }
  },
  {
    path: '/',
    component: () => import('@/layout/AppShell.vue'),
    meta: { requiresAuth: true },
    children: [
      {
        path: '',
        name: 'dashboard',
        component: () => import('@/views/DashboardView.vue'),
        meta: { title: '工作台' }
      },
      {
        path: 'permission',
        name: 'permission',
        component: () => import('@/views/PermissionView.vue'),
        meta: { title: '权限管理', perm: 'SYS_AUTH_MENU' }
      },
      {
        path: 'dict',
        name: 'dict',
        component: () => import('@/views/DictView.vue'),
        meta: { title: '字典管理', perm: 'SYS_DICT_MENU' }
      },
      {
        path: 'org',
        name: 'org',
        component: () => import('@/views/OrgView.vue'),
        meta: { title: '机构管理', perm: 'SYS_ORG_MENU' }
      },
      {
        path: 'org-tree',
        name: 'org-tree',
        component: () => import('@/views/OrgTreeView.vue'),
        meta: { title: '组织机构树', perm: 'SYS_ORG_TREE_MENU' }
      },
      {
        path: 'map',
        name: 'map',
        component: () => import('@/views/MapView.vue'),
        meta: { title: '地图监控' }
      }
    ]
  },
  {
    path: '/:pathMatch(.*)*',
    name: 'not-found',
    component: () => import('@/views/NotFoundView.vue'),
    meta: { title: '页面不存在', requiresAuth: false }
  }
]

export const router = createRouter({
  history: createWebHistory(),
  routes,
  scrollBehavior: () => ({ top: 0 })
})

router.beforeEach(async (to) => {
  const auth = useAuthStore()
  const perm = usePermissionStore()

  if (to.meta.requiresAuth && !auth.userCode) {
    return { name: 'login', query: { redirect: to.fullPath } }
  }

  if (auth.userCode && !perm.loaded) {
    try {
      await perm.load(auth.userCode)
    } catch {
      auth.clear()
      perm.clear()
      return { name: 'login', query: { redirect: to.fullPath } }
    }
  }

  const required = to.meta.perm as string | undefined
  if (required && !perm.has(required)) return { name: 'not-found' }

  return true
})

router.afterEach((to) => {
  const title = to.meta.title as string | undefined
  document.title = title ? `${title} · qboot` : 'qboot 企业管理平台'
})
