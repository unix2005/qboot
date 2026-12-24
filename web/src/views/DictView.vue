<script setup lang="ts">
import { ref } from 'vue'
import { useQuery } from '@tanstack/vue-query'
import GlassToolbar from '@/components/glass/GlassToolbar.vue'
import { fetchDictTypes, searchDict } from '@/services/api/dict'

const dictType = ref<string | null>(null)
const typesQuery = useQuery({ queryKey: ['dict-types'], queryFn: fetchDictTypes })
const dictQuery = useQuery({
  queryKey: ['dict-search', dictType],
  queryFn: () => searchDict({ dictType: dictType.value || undefined, size: 50 })
})
</script>

<template>
  <div class="page">
    <GlassToolbar>
      <strong>字典管理</strong>
      <span class="spacer" />
      <n-select
        v-model:value="dictType"
        size="small"
        clearable
        placeholder="全部类型"
        style="width: 180px"
        :options="(typesQuery.data.value || []).map((t) => ({ label: t, value: t }))"
      />
      <n-button v-perm="'DICT_SEARCH'" size="small" @click="dictQuery.refetch()">搜索</n-button>
      <n-button v-perm="'DICT_ADD'" size="small" type="primary">新增</n-button>
      <n-button v-perm="'DICT_DELETE'" size="small" type="error" ghost>删除</n-button>
    </GlassToolbar>

    <div class="content-surface panel">
      <n-data-table
        :columns="[
          { title: 'ID', key: 'id_no' },
          { title: '类型', key: 'dict_type' },
          { title: '编码', key: 'dict_code' },
          { title: '名称', key: 'dict_label' }
        ]"
        :data="dictQuery.data.value || []"
        :row-key="(row: { id_no: number }) => row.id_no"
        :loading="dictQuery.isLoading.value"
        size="small"
        :pagination="{ pageSize: 15 }"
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
