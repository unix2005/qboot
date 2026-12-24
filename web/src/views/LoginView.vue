<script setup lang="ts">
import { ref } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import GlassCard from '@/components/glass/GlassCard.vue'
import { useAuthStore } from '@/stores/auth'
import { usePermissionStore } from '@/stores/permission'

const auth = useAuthStore()
const perm = usePermissionStore()
const route = useRoute()
const router = useRouter()
const userCode = ref(auth.userCode || 'qiaoshui')

async function submit() {
  perm.clear()
  auth.setUser(userCode.value.trim())
  await perm.load(userCode.value.trim())
  const redirect = typeof route.query.redirect === 'string' ? route.query.redirect : '/'
  await router.replace(redirect)
}
</script>

<template>
  <div class="login-page">
    <GlassCard class="login-card">
      <h1>qboot 企业管理平台</h1>
      <p class="sub">输入用户编码以加载对应权限（生产环境由后端 HttpOnly Cookie 会话接管）</p>
      <n-form @submit.prevent="submit">
        <n-form-item label="用户编码">
          <n-input v-model:value="userCode" placeholder="qiaoshui" />
        </n-form-item>
        <n-button attr-type="submit" type="primary" block>进入</n-button>
      </n-form>
    </GlassCard>
  </div>
</template>

<style scoped>
.login-page {
  min-height: 100vh;
  display: grid;
  place-items: center;
  padding: 20px;
}
.login-card {
  width: min(420px, 100%);
  padding: 30px;
}
h1 {
  margin: 0 0 8px;
  font-size: 22px;
}
.sub {
  margin: 0 0 22px;
  font-size: 13px;
  opacity: 0.85;
}
</style>
