<script setup lang="ts">
import GlassNav from '@/components/glass/GlassNav.vue'
import { useAppStore } from '@/stores/app'

const app = useAppStore()
const menus = [
  { path: '/', label: '工作台', perm: '' },
  { path: '/permission', label: '权限管理', perm: 'SYS_AUTH_MENU' },
  { path: '/dict', label: '字典管理', perm: 'SYS_DICT_MENU' },
  { path: '/org', label: '机构管理', perm: 'SYS_ORG_MENU' },
  { path: '/org-tree', label: '组织机构树', perm: 'SYS_ORG_TREE_MENU' },
  { path: '/map', label: '地图监控', perm: '' }
]
</script>

<template>
  <GlassNav>
    <div class="brand" :class="{ collapsed: app.sidebarCollapsed }">
      <span class="brand-dot" aria-hidden="true" />
      <span v-if="!app.sidebarCollapsed">qboot</span>
    </div>
    <router-link
      v-for="item in menus"
      :key="item.path"
      v-perm="item.perm"
      :to="item.path"
      class="nav-item"
      :class="{ collapsed: app.sidebarCollapsed }"
      :title="item.label"
    >
      <span>{{ item.label.slice(0, 1) }}</span>
      <span v-if="!app.sidebarCollapsed" class="nav-label">{{ item.label }}</span>
    </router-link>
  </GlassNav>
</template>

<style scoped>
.brand {
  display: flex;
  align-items: center;
  gap: 10px;
  padding: 8px 12px 16px;
  font-size: 18px;
  font-weight: 700;
  letter-spacing: 0.02em;
}
.brand-dot {
  width: 12px;
  height: 12px;
  border-radius: 50%;
  background: linear-gradient(135deg, #0a84ff, #bf5af2);
  box-shadow: 0 0 12px rgba(10, 132, 255, 0.8);
}
.nav-item {
  display: flex;
  align-items: center;
  gap: 12px;
  padding: 10px 12px;
  border-radius: 14px;
  font-size: 14px;
  white-space: nowrap;
  transition:
    transform 220ms var(--lg-ease-spring),
    background 180ms ease;
}
.nav-item:hover {
  background: rgba(255, 255, 255, 0.12);
  transform: translateX(2px);
}
.nav-item.router-link-active {
  background: rgba(255, 255, 255, 0.18);
  box-shadow: inset 0 1px 0 rgba(255, 255, 255, 0.4);
}
.nav-item.collapsed {
  justify-content: center;
}
</style>
