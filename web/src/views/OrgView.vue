<script setup lang="ts">
import GlassToolbar from '@/components/glass/GlassToolbar.vue'
</script>

<template>
  <div class="page">
    <GlassToolbar>
      <strong>机构管理</strong>
      <span class="spacer" />
      <n-button v-perm="'ORG_SEARCH'" size="small">搜索</n-button>
      <n-button v-perm="'ORG_ADD'" size="small" type="primary">新增机构</n-button>
      <n-button v-perm="'ORG_UPDATE'" size="small">修改</n-button>
      <n-button v-perm="'ORG_DELETE'" size="small" type="error" ghost>软删除</n-button>
    </GlassToolbar>
    <div class="content-surface panel">
      机构 CRUD 页面骨架；后端接口见 <code>/api/org/search</code>、<code>/api/org</code>。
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
  padding: 20px 24px;
}
</style>
