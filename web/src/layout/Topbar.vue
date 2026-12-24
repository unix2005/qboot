<script setup lang="ts">
import { computed } from 'vue'
import { useRoute } from 'vue-router'
import GlassToolbar from '@/components/glass/GlassToolbar.vue'
import { useAppStore } from '@/stores/app'
import { useAuthStore } from '@/stores/auth'
import { usePermissionStore } from '@/stores/permission'

const route = useRoute()
const app = useAppStore()
const auth = useAuthStore()
const perm = usePermissionStore()
const title = computed(() => (route.meta.title as string | undefined) || 'qboot')
</script>

<template>
  <GlassToolbar>
    <n-button quaternary size="small" @click="app.sidebarCollapsed = !app.sidebarCollapsed">
      {{ app.sidebarCollapsed ? '展开' : '收起' }}
    </n-button>
    <strong class="title">{{ title }}</strong>
    <span class="spacer" />
    <n-tag size="small" :bordered="false"> {{ perm.permissions.length }} 项权限 </n-tag>
    <n-button quaternary size="small" @click="app.toggleTheme()">
      {{ app.theme === 'dark' ? '浅色' : '深色' }}
    </n-button>
    <span class="user">{{ auth.userCode || '未登录' }}</span>
  </GlassToolbar>
</template>

<style scoped>
.title {
  font-size: 15px;
  letter-spacing: 0.01em;
}
.spacer {
  flex: 1;
}
.user {
  font-size: 13px;
  opacity: 0.9;
}
</style>
