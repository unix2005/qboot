<script setup lang="ts">
import { useQuery } from '@tanstack/vue-query'
import GlassToolbar from '@/components/glass/GlassToolbar.vue'
import { fetchOrgTreeFlat } from '@/services/api/orgTree'

const flatQuery = useQuery({ queryKey: ['org-tree-flat'], queryFn: () => fetchOrgTreeFlat(0, 20) })
</script>

<template>
  <div class="page">
    <GlassToolbar>
      <strong>组织机构树</strong>
      <span class="spacer" />
      <n-tag size="small" :bordered="false">
        共 {{ flatQuery.data.value?.total || 0 }} 个有效机构
      </n-tag>
      <n-button v-perm="'ORG_TREE_SEARCH'" size="small" @click="flatQuery.refetch()">刷新</n-button>
    </GlassToolbar>
    <div class="content-surface panel">
      <n-data-table
        :columns="[
          { title: '机构 ID', key: 'orgId' },
          { title: '简称', key: 'orgShortName' },
          { title: '父机构 ID', key: 'parentOrgId' }
        ]"
        :data="flatQuery.data.value?.items || []"
        :loading="flatQuery.isLoading.value"
        size="small"
        :pagination="false"
      />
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
</style>
