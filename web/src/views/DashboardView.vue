<script setup lang="ts">
import GlassCard from '@/components/glass/GlassCard.vue'
import { usePermissionStore } from '@/stores/permission'
import { usePermission } from '@/composables/usePermission'

const perm = usePermissionStore()
const { can } = usePermission()

const stats = [
  { label: '角色', value: () => perm.roles.length, to: '/permission' },
  { label: '权限点', value: () => perm.permissions.length, to: '/permission' },
  { label: '功能 ID', value: () => perm.funcIds.size, to: '/permission' },
  { label: '数据权限', value: () => perm.dataPermissions.length, to: '/permission' }
]
</script>

<template>
  <div class="dashboard">
    <GlassCard class="hero">
      <div>
        <h1>企业运营工作台</h1>
        <p>Liquid Glass Tier 1 功能浮层 + 高德地图底座 · 已接入 qboot 网关与权限码</p>
      </div>
      <n-button type="primary" @click="$router.push('/map')">进入地图</n-button>
    </GlassCard>

    <div class="stats">
      <GlassCard
        v-for="item in stats"
        :key="item.label"
        class="stat"
        @click="$router.push(item.to)"
      >
        <span class="stat-label">{{ item.label }}</span>
        <strong class="stat-value">{{ item.value() }}</strong>
      </GlassCard>
    </div>

    <div class="content-surface panel">
      <h2>按钮权限矩阵示例</h2>
      <p>系统管理员已入库 61 条权限码；以下按钮按 <code>perm_code</code> 条件渲染。</p>
      <div class="buttons">
        <n-button v-perm="'AUTH_ROLE_SEARCH'" size="small">查询角色</n-button>
        <n-button v-perm="'AUTH_ROLE_ADD'" size="small" type="primary">新增角色</n-button>
        <n-button v-perm="'AUTH_ROLE_UPDATE'" size="small">修改角色</n-button>
        <n-button v-perm="'AUTH_ROLE_DELETE'" size="small" type="error">软删除角色</n-button>
        <n-button v-perm="'AUTH_ROLE_PURGE'" size="small" type="error" ghost
          >物理删除（预留）</n-button
        >
      </div>
      <p class="hint">当前角色是否拥有新增按钮：{{ can('ADD', 'AUTH_ROLE') ? '是' : '否' }}</p>
    </div>
  </div>
</template>

<style scoped>
.dashboard {
  display: flex;
  flex-direction: column;
  gap: 16px;
}
.hero {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 16px;
  padding: 24px 28px;
}
.hero h1 {
  margin: 0 0 6px;
  font-size: 24px;
}
.hero p {
  margin: 0;
  opacity: 0.85;
}
.stats {
  display: grid;
  grid-template-columns: repeat(auto-fit, minmax(160px, 1fr));
  gap: 12px;
}
.stat {
  display: flex;
  flex-direction: column;
  gap: 6px;
  padding: 16px 18px;
  cursor: pointer;
}
.stat-label {
  font-size: 13px;
  opacity: 0.8;
}
.stat-value {
  font-size: 28px;
  line-height: 1;
}
.panel {
  padding: 20px 24px;
}
.panel h2 {
  margin: 0 0 8px;
  font-size: 16px;
}
.panel p {
  margin: 0 0 14px;
  opacity: 0.82;
}
.buttons {
  display: flex;
  flex-wrap: wrap;
  gap: 8px;
}
.hint {
  margin-top: 14px !important;
  font-size: 12px;
}
code {
  padding: 2px 6px;
  border-radius: 6px;
  background: rgba(255, 255, 255, 0.1);
}
</style>
