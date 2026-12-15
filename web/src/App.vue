<script setup lang="ts">
import { computed, onUnmounted, ref } from 'vue'

interface User { id:string; email:string; enabled:boolean; admin:boolean; devices:number; created_at:string }
interface Device { id:string; owner_id:string; name:string; os:string; version:string; enabled:boolean; online:boolean; last_seen:string|null }
interface Connection { id:string; source_id:string; target_id:string; state:string; created_at:string; ended_at:string|null }
interface Entry { id:number; event:string; user_id:string|null; subject:string; created_at:string }
interface Snapshot {
  totals:{ Users:number; Devices:number; Pending:number; Approved:number }
  users:User[]; devices:Device[]; connections:Connection[]; audit:Entry[]
}
const sections = ['概览', '用户', '设备', '连接审批', '审计日志'] as const
const tab = ref<(typeof sections)[number]>('概览')
const account = ref('')
const email = ref('')
const password = ref('')
const error = ref('')
const busy = ref(false)
const filter = ref('')
const snapshot = ref<Snapshot>()
const lastUpdate = ref<Date>()
const status = ref(false)
let access = ''
let refresh = ''
let renewal: Promise<void> | undefined
let timer: ReturnType<typeof setInterval> | undefined

const time = (value:string|null) => value ? new Date(value).toLocaleString() : '—'
const states:Record<string,string> = { pending:'待同意', approved:'已授权', denied:'已拒绝', ended:'已终止', expired:'已过期' }
const select = (value:(typeof sections)[number]) => { tab.value=value; filter.value='' }
const matches = (...values:unknown[]) => values.some(v => String(v??'').toLowerCase().includes(filter.value.trim().toLowerCase()))
const users = computed(() => (snapshot.value?.users??[]).filter(x => matches(x.email, x.id)))
const devices = computed(() => (snapshot.value?.devices??[]).filter(x => matches(x.name, x.id, x.os, x.owner_id)))
const connections = computed(() => (snapshot.value?.connections??[]).filter(x => matches(x.id, x.source_id, x.target_id, states[x.state])))
const logs = computed(() => (snapshot.value?.audit??[]).filter(x => matches(x.event, x.subject, x.user_id)))
const cards = computed(() => [
  ['用户总数', snapshot.value?.totals.Users],
  ['设备总数', snapshot.value?.totals.Devices],
  ['待同意请求', snapshot.value?.totals.Pending],
  ['有效连接授权', snapshot.value?.totals.Approved],
])
const deviceName = (id:string) => snapshot.value?.devices.find(x=>x.id===id)?.name ?? id

async function jsonRequest(path:string, method='GET', body?:unknown, authenticated=true) {
  const send = () => fetch('/api'+path, {
    method,
    headers: { ...(body!==undefined?{'Content-Type':'application/json'}:{}), ...(authenticated?{'Authorization':'Bearer '+access}:{}) },
    body:body===undefined?undefined:JSON.stringify(body),
    cache:'no-store',
  })
  let response=await send()
  if (response.status===401 && authenticated && refresh) {
    renewal ??= (async () => {
      const tokens=await jsonRequest('/auth/refresh','POST',{refresh_token:refresh},false)
      access=tokens.access_token
      refresh=tokens.refresh_token
    })().finally(()=>{renewal=undefined})
    try { await renewal } catch { clear(); throw Error('会话已过期，请重新登录。') }
    response=await send()
  }
  if (!response.ok) {
    const value=await response.json().catch(()=>({}))
    const errors:Record<string,string>={
      invalid_credentials:'邮箱或密码错误。', admin_required:'该账号没有管理员权限。',
      try_again_later:'请求频率过高，请稍后再试。', dependency_unavailable:'服务依赖暂不可用。',
    }
    throw Error(errors[value.error]??('请求失败（HTTP '+response.status+'）'))
  }
  return response.status===204?undefined:response.json()
}

function clear() {
  if (timer) clearInterval(timer)
  timer=undefined
  access=''
  refresh=''
  account.value=''
  snapshot.value=undefined
  lastUpdate.value=undefined
  status.value=false
  select('概览')
}

async function load() {
  const [data, health] = await Promise.allSettled([
    jsonRequest('/admin/snapshot'),
    jsonRequest('/health','GET',undefined,false)
  ])
  if (!account.value) return
  status.value=health.status==='fulfilled'
  if (data.status==='rejected') throw data.reason
  snapshot.value=data.value
  lastUpdate.value=new Date()
}

async function run(task:()=>Promise<void>) {
  if (busy.value) return
  busy.value=true
  error.value=''
  try { await task() }
  catch (reason) { error.value=reason instanceof Error?reason.message:'请求失败，请重试。' }
  finally { busy.value=false }
}

const login = () => run(async () => {
  const value=await jsonRequest('/auth/login','POST',{email:email.value,password:password.value},false)
  password.value=''
  access=value.access_token
  refresh=value.refresh_token
  if (!value.admin) {
    try { await jsonRequest('/auth/logout','POST') } finally { clear() }
    throw Error('该账号没有管理员权限。')
  }
  account.value=value.email
  timer=setInterval(()=>void run(load),20000)
  await load()
})

const logout = () => run(async () => {
  try { await jsonRequest('/auth/logout','POST') } finally { clear() }
})
function action(label:string,path:string,method:string,body?:unknown) {
  if (!window.confirm(label)) return
  void run(async()=>{await jsonRequest(path,method,body);await load()})
}
onUnmounted(clear)
</script>

<template>
  <main v-if="!account" class="login-shell">
    <div class="login-panel">
      <div class="brand"><span class="mark">R</span>RemoteX</div>
      <h1>管理后台</h1>
      <el-form label-position="top" @submit.prevent="login">
        <el-form-item label="管理员邮箱"><el-input v-model="email" type="email" autocomplete="username" required /></el-form-item>
        <el-form-item label="密码"><el-input v-model="password" type="password" autocomplete="current-password" required show-password /></el-form-item>
        <p v-if="error" role="alert" class="error">{{ error }}</p>
        <el-button class="sign-in" type="primary" native-type="submit" :loading="busy">登录</el-button>
      </el-form>
    </div>
  </main>
  <div v-else class="layout">
    <aside>
      <div class="brand"><span class="mark">R</span>RemoteX</div>
      <nav aria-label="后台导航">
        <button v-for="item in sections" :key="item" :class="{active:tab===item}" :aria-current="tab===item?'page':undefined" @click="select(item)">{{item}}</button>
      </nav>
      <div class="identity"><span>{{account}}</span><button @click="logout">退出登录</button></div>
    </aside>
    <main class="workspace">
      <header>
        <div><div class="caption">管理后台</div><h1>{{tab}}</h1></div>
        <div class="tools"><span v-if="lastUpdate" class="caption">更新于 {{lastUpdate.toLocaleTimeString()}}</span><el-button @click="run(load)" :loading="busy">刷新</el-button></div>
      </header>
      <p v-if="error" role="alert" class="error">{{error}}</p>
      <template v-if="snapshot">
        <div v-if="tab==='概览'" class="cards">
          <article v-for="[title,count] in cards" :key="title"><p>{{title}}</p><strong>{{count}}</strong></article>
        </div>
        <div v-if="tab==='概览'" class="health"><span :class="['dot',{ok:status}]"></span>{{status?'API、PostgreSQL 与 Redis 正常':'健康检查失败'}}<span class="caption">当前列表在线设备 {{snapshot.devices.filter(d=>d.online).length}} / {{snapshot.devices.length}}</span></div>
        <section class="table-panel">
          <div class="table-head">
            <h2>{{tab==='概览'?'最近连接请求':tab}}</h2>
            <el-input v-if="tab!=='概览'" v-model="filter" clearable placeholder="筛选当前列表" aria-label="筛选当前列表" />
          </div>
          <el-table v-if="tab==='用户'" :data="users" empty-text="没有用户">
            <el-table-column prop="email" label="邮箱" min-width="230" />
            <el-table-column label="角色" width="115"><template #default="{row}">{{row.admin?'管理员':'用户'}}</template></el-table-column>
            <el-table-column prop="devices" label="设备数" width="90" />
            <el-table-column label="状态" width="110"><template #default="{row}"><el-tag :type="row.enabled?'success':'info'">{{row.enabled?'启用':'禁用'}}</el-tag></template></el-table-column>
            <el-table-column label="操作" width="105"><template #default="{row}"><el-button v-if="!row.admin" link type="primary" @click="action('确认更改 '+row.email+' 的账号状态？','/admin/users/'+row.id,'PATCH',{enabled:!row.enabled})">{{row.enabled?'禁用':'启用'}}</el-button></template></el-table-column>
          </el-table>
          <el-table v-else-if="tab==='设备'" :data="devices" empty-text="没有设备">
            <el-table-column label="设备" min-width="300"><template #default="{row}"><strong>{{row.name}}</strong><small>{{row.id}}</small></template></el-table-column>
            <el-table-column prop="os" label="系统" min-width="140" />
            <el-table-column prop="version" label="版本" width="90" />
            <el-table-column label="状态" width="100"><template #default="{row}"><el-tag :type="row.online?'success':'info'">{{row.enabled?(row.online?'在线':'离线'):'已注销'}}</el-tag></template></el-table-column>
            <el-table-column label="最后在线" min-width="180"><template #default="{row}">{{time(row.last_seen)}}</template></el-table-column>
            <el-table-column label="操作" width="100"><template #default="{row}"><el-button v-if="row.enabled" link type="danger" @click="action('确认注销 '+row.name+'？该设备凭证和共享授权将被撤销。','/devices/'+row.id,'DELETE')">注销</el-button></template></el-table-column>
          </el-table>
          <el-table v-else-if="tab==='审计日志'" :data="logs" empty-text="没有日志">
            <el-table-column prop="event" label="事件" min-width="200" />
            <el-table-column prop="user_id" label="用户 ID" min-width="250" />
            <el-table-column prop="subject" label="对象" min-width="250" />
            <el-table-column label="时间" min-width="175"><template #default="{row}">{{time(row.created_at)}}</template></el-table-column>
          </el-table>
          <el-table v-else :data="tab==='概览'?connections.slice(0,8):connections" empty-text="没有连接请求">
            <el-table-column label="来源设备" min-width="190"><template #default="{row}">{{deviceName(row.source_id)}}</template></el-table-column>
            <el-table-column label="目标设备" min-width="190"><template #default="{row}">{{deviceName(row.target_id)}}</template></el-table-column>
            <el-table-column label="审批状态" width="110"><template #default="{row}"><el-tag :type="row.state==='approved'?'success':row.state==='pending'?'warning':'info'">{{states[row.state]}}</el-tag></template></el-table-column>
            <el-table-column label="最后路径 · 主机 → 控制端" min-width="185"><template #default="{row}">
              <span v-if="row.stats">{{[row.stats.local_type,row.stats.remote_type].includes('relay')?'TURN':'P2P'}} · {{row.stats.local_type}} → {{row.stats.remote_type}}</span>
              <span v-else>未上报</span>
            </template></el-table-column>
            <el-table-column label="RTT · 主机发送速率 · 丢包" min-width="230"><template #default="{row}">
              <span v-if="row.stats" :title="time(row.stats.measured_at)">{{(row.stats.rtt_us/1000).toFixed(1)}} ms · {{row.stats.kbps}} kbps · {{row.stats.packets?(100*row.stats.lost/row.stats.packets).toFixed(2)+'%':'—'}}</span>
              <span v-else>—</span>
            </template></el-table-column>
            <el-table-column label="请求时间" min-width="170"><template #default="{row}">{{time(row.created_at)}}</template></el-table-column>
            <el-table-column v-if="tab!=='概览'" label="结束时间" min-width="170"><template #default="{row}">{{time(row.ended_at)}}</template></el-table-column>
            <el-table-column v-if="tab!=='概览'" label="操作" width="100"><template #default="{row}"><el-button v-if="['pending','approved'].includes(row.state)" link type="danger" @click="action('确认终止连接授权？','/admin/connections/'+row.id,'DELETE')">终止</el-button></template></el-table-column>
          </el-table>
        </section>
      </template>
    </main>
  </div>
</template>

