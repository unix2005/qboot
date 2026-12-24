<script setup lang="ts">
import { useQuery } from '@tanstack/vue-query'
import GlassToolbar from '@/components/glass/GlassToolbar.vue'
import { fetchPermissions, fetchRoles } from '@/services/api/auth'

const rolesQuery = useQuery({ queryKey: ['roles'], queryFn: () => fetchRoles({ size: 50 }) })
const permsQuery = useQuery({ queryKey: ['perms'], queryFn: () => fetchPermissions({ size: 50 }) })
</script>

<template>
  <div class="page">
    <GlassToolbar>
      <strong>权限管理</strong>
      <span class="spacer" />
      <n-button v-perm="'AUTH_ROLE_SEARCH'" size="small" @click="rolesQuery.refetch()"
        >刷新</n-button
      >
      <n-button v-perm="'AUTH_ROLE_ADD'" size="small" type="primary">新增角色</n-button>
      <n-button v-perm="'AUTH_ROLE_DELETE'" size="small" type="error" ghost>删除</n-button>
    </GlassToolbar>

    <div class="content-surface panel">
      <n-spin :show="rolesQuery.isLoading.value || permsQuery.isLoading.value">
        <h3>角色（{{ rolesQuery.data.value?.length || 0 }}）</h3>
        <n-data-table
          :columns="[
            { title: '角色编码', key: 'role_code' },
            { title: '角色名称', key: 'role_name' },
            { title: '说明', key: 'role_desc' }
          ]"
          :data="rolesQuery.data.value || []"
          :row-key="(row: { role_id: string }) => row.role_id"
          size="small"
          :pagination="false"
        />
        <h3 class="mt">权限点（{{ permsQuery.data.value?.length || 0 }}）</h3>
        <n-data-table
          :columns="[
            { title: '权限编码', key: 'perm_code' },
            { title: '名称', key: 'perm_name' },
            { title: '类型', key: 'perm_type' },
            { title: '路径', key: 'menu_path' }
          ]"
          :data="permsQuery.data.value || []"
          :row-key="(row: { perm_id: string }) => row.perm_id"
          size="small"
          :pagination="{ pageSize: 10 }"
        />
      </n-spin>
    </div>
  </div>
</template>

<style scoped>
.page {
  display: flex;
  flex-direction: column;
  gap: 14px;
}
.spacer {
  flex: 1;
}
.panel {
  padding: 18px 20px;
}
h3 {
  margin: 0 0 10px;
  font-size: 15px;
}
.mt {
  margin-top: 20px;
}
</style>
