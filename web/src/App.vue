<script setup lang="ts">
import { computed, onUnmounted, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Grid, User, Monitor, Switch, Tickets, Setting, Plus, Refresh, Search, CopyDocument, SwitchButton, ArrowRight, Connection } from '@element-plus/icons-vue'

interface User { id:string; email:string; enabled:boolean; admin:boolean; devices:number; created_at:string; sessions:number; last_login:string|null }
interface Device { id:string; code:string; owner_id:string; name:string; os:string; version:string; owner_name:string; registered:boolean; active:boolean; owner_enabled:boolean; enabled:boolean; online:boolean; last_seen:string|null }
interface Connection { id:string; source_id:string; target_id:string; state:string; created_at:string; ended_at:string|null }
interface Entry { id:number; event:string; user_id:string|null; subject:string; created_at:string }
interface Grant {target_id:string;source_id:string;trusted:boolean;created_at:string}
interface LoginSession {id:string; current_session:boolean; created_at:string; refresh_until:string}
interface Snapshot {
  grants:Grant[]
  totals:{ Users:number; Devices:number; Pending:number; Approved:number }
  users:User[]; devices:Device[]; connections:Connection[]; audit:Entry[]
}
const sections = ['概览', '用户管理', '设备管理', '授权管理', '连接管理', '审计日志', '账号管理'] as const
const tab = ref<(typeof sections)[number]>('概览')
const icons=[Grid,User,Monitor,Connection,Switch,Tickets,Setting]
const myId=ref('')
const personal=ref<LoginSession[]>([])
const page=ref(1)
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
const formatCode = (code:string) => code?.replace(/(\d{3})(\d{3})(\d{3})/, '$1 $2 $3')
const devices = computed(() => (snapshot.value?.devices??[]).filter(x => matches(x.name, x.id, x.code, formatCode(x.code), x.os, x.owner_id,x.owner_name,x.version)))
const connections = computed(() => (snapshot.value?.connections??[]).filter(x => matches(x.id, x.source_id, x.target_id, states[x.state])))
const logs = computed(() => (snapshot.value?.audit??[]).filter(x => matches(x.event, x.subject, x.user_id)))
const cards = computed(() => [
  {name:'用户总数',n:snapshot.value?.totals.Users,i:1},
  {name:'设备总数',n:snapshot.value?.totals.Devices,i:2},
  {name:'在线设备',n:snapshot.value?.devices.filter(d=>d.online).length,i:2},
  {name:'已授权会话',n:snapshot.value?.totals.Approved,i:4}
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
  if (response.status===401 && path!=="/auth/password" && authenticated && refresh) {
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
      account_exists:'该登录账号已存在',device_grant_required:'请先在目标设备上信任当前控制端',invalid_device:'设备名称或 ID 无效',protected_admin:'管理员请在账号管理中自行修改密码',invalid_user:'无法对当前账号进行此操作',invalid_password:'新密码需要 12 至 128 字节',invalid_email_or_password:'请输入邮箱或 3 至 64 位账号，密码需要 12 至 128 字节',invalid_credentials:'账号或密码错误。', admin_required:'该账号没有管理员权限。',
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
  myId.value=""
  personal.value=[]
  dialog.value=""
  resetForm()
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
  if(tab.value==="账号管理") personal.value=await jsonRequest("/auth/sessions")
  lastUpdate.value=new Date()
}

async function run(task:()=>Promise<void>) {
  if (busy.value) return
  busy.value=true
  error.value=''
  try { await task() }
  catch (reason) { error.value=reason instanceof Error?reason.message:'请求失败，请重试。';if(account.value)ElMessage.error(error.value) }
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
  myId.value=value.user_id
  timer=setInterval(()=>{if(!dialog.value)void run(load)},15000)
  await load()
})

const logout = () => run(async () => {
  try { await jsonRequest('/auth/logout','POST') } finally { clear() }
})
const grants=computed(()=>snapshot.value?.grants.filter(g=>matches(g.target_id,g.source_id,deviceName(g.target_id),deviceName(g.source_id)))??[])
const dialog=ref('')
const form=ref({id:'',name:'',role:'user',password:'',old:'',confirm:''})
function resetForm(){form.value={id:'',name:'',role:'user',password:'',old:'',confirm:''}}
function show(title:string,row?:User|Device){
  resetForm()
  if(row){
    form.value.id=row.id
    form.value.name='email' in row?row.email:row.name
    if('admin' in row)form.value.role=row.admin?'admin':'user'
  }
  dialog.value=title
}
const grantable=(id:string)=>snapshot.value?.grants.some(g=>g.target_id===id&&snapshot.value?.devices.some(s=>s.id===g.source_id&&s.owner_id===myId.value&&s.enabled))
function handoff(id:string){
  void run(async()=>{
    const {ticket}=await jsonRequest('/devices/'+id+'/launch','POST')
    location.href='remotex://connect/'+ticket
    ElMessage.info('正在唤起本机 RemoteX，请使用已获授权的同账号客户端')
  })
}
function save(){
  void run(async()=>{
    const f=form.value
    const target='/admin/users/'+f.id
    if(['修改密码','重置密码','新增用户'].includes(dialog.value)&&f.password!==f.confirm)throw Error('两次输入的密码不一致')
    switch(dialog.value){
      case '新增用户':await jsonRequest('/admin/users','POST',{email:f.name,password:f.password,role:f.role});break
      case '重置密码':await jsonRequest(target+'/password','POST',{password:f.password});break
      case '修改角色':await jsonRequest(target+'/role','POST',{role:f.role});break
      case '重命名设备':await jsonRequest('/admin/devices/'+f.id,'PATCH',{name:f.name});break
      case '修改密码':
        await jsonRequest('/auth/password','POST',{current:f.old,new:f.password})
        clear()
        ElMessage.success('密码已更新，请重新登录')
        return
      default:return
    }
    dialog.value=''
    ElMessage.success('已保存')
    await load()
  })
}
async function action(label:string,path:string,method='DELETE',body?:unknown){
  try{await ElMessageBox.confirm(label,'确认操作',{type:'warning',confirmButtonText:'确认',cancelButtonText:'取消'})}catch{return}
  await run(async()=>{await jsonRequest(path,method,body);ElMessage.success('操作成功');await load()})
}
async function copy(value:string,label='设备 ID'){
  try{await navigator.clipboard.writeText(value);ElMessage.success('已复制'+label)}catch{ElMessage.error('请手动选择并复制'+label)}
}
function rows<T>(list:T[]){return list.slice((page.value-1)*10,page.value*10)}
const count=computed(()=>[0,users.value.length,devices.value.length,grants.value.length,connections.value.length,logs.value.length,personal.value.length][sections.indexOf(tab.value)])
watch([filter,tab],()=>{page.value=1})
watch(count,n=>{if((page.value-1)*10>=n)page.value=Math.max(1,Math.ceil(n/10))})
watch(tab,t=>{if(t==='账号管理'&&account.value)void run(load)})
onUnmounted(clear)
</script>
<template>
  <main v-if="!account" class="login-shell">
    <div class="login-panel">
      <div class="brand"><span class="mark"><el-icon><Monitor/></el-icon></span>RemoteX</div>
      <h1>登录管理后台</h1>
      <el-form label-position="top" @submit.prevent="login" size="large">
        <el-form-item label="账号或邮箱"><el-input v-model.trim="email" :prefix-icon="User" placeholder="请输入管理员账号" autocomplete="username" required /></el-form-item>
        <el-form-item label="密码"><el-input v-model="password" placeholder="请输入密码" type="password" autocomplete="current-password" required show-password /></el-form-item>
        <p v-if="error" role="alert" class="error">{{error}}</p>
        <el-button class="sign-in" type="primary" native-type="submit" :loading="busy">登录</el-button>
      </el-form>
    </div>
  </main>
  <div v-else class="layout">
    <aside>
      <div class="brand"><span class="mark"><el-icon><Monitor/></el-icon></span>RemoteX</div>
      <nav aria-label="后台导航">
        <button v-for="(item,i) in sections" :key="item" :class="{active:tab===item}" :aria-current="tab===item?'page':undefined" @click="select(item)"><el-icon><component :is="icons[i]"/></el-icon>{{item}}</button>
      </nav>
      <div class="identity"><span>{{account}}</span><button @click="logout"><el-icon><SwitchButton/></el-icon>退出登录</button></div>
    </aside>
    <main class="workspace">
      <header>
        <div><div class="caption">RemoteX / 管理后台</div><h1>{{tab}}</h1></div>
        <div class="tools"><span v-if="lastUpdate" class="caption">更新于 {{lastUpdate.toLocaleTimeString()}}</span><el-button :icon="Refresh" @click="run(load)" :loading="busy">刷新</el-button></div>
      </header>
      <p v-if="error" role="alert" class="error">{{error}}</p>
      <template v-if="snapshot">
        <div v-if="tab==='概览'" class="cards">
          <article v-for="c in cards" :key="c.name" @click="select(sections[c.i])"><el-icon><component :is="icons[c.i]"/></el-icon><p>{{c.name}}</p><strong>{{c.n}}</strong></article>
        </div>
        <div v-if="tab==='概览'" class="health"><span :class="['dot',{ok:status}]"></span>{{status?'API、PostgreSQL 与 Redis 正常':'健康检查失败'}}<span class="caption">待审批 {{snapshot.totals.Pending}} · 已授权设备对 {{snapshot.grants.length}}</span></div>
        <div v-if="tab==='账号管理'" class="health profile"><el-icon><User/></el-icon><div><b>{{account}}</b><small>管理员 · {{myId}}</small></div><el-button @click="show('修改密码')">修改密码</el-button></div>
        <section class="table-panel">
          <div class="table-head">
            <h2>{{tab==='概览'?'最近连接':tab==='账号管理'?'登录会话':tab+' · '+count}}</h2>
            <div class="tools">
              <el-input v-if="!['概览','账号管理'].includes(tab)" v-model="filter" :prefix-icon="Search" clearable :placeholder="tab==='设备管理'?'名称、设备码、账号或 ID':'搜索名称、账号或 ID'" aria-label="筛选当前列表" />
              <el-button v-if="tab==='用户管理'" type="primary" :icon="Plus" @click="show('新增用户')">新增用户</el-button>
              <el-button v-if="tab==='概览'" link type="primary" @click="select('连接管理')">查看全部<el-icon><ArrowRight/></el-icon></el-button>
            </div>
          </div>
          <el-table v-if="tab==='用户管理'" :data="rows(users)" empty-text="没有匹配用户">
            <el-table-column label="登录账号 / 用户 ID" min-width="235"><template #default="{row}"><b>{{row.email}}</b><small>{{row.id}}</small></template></el-table-column>
            <el-table-column label="角色" width="85"><template #default="{row}">{{row.admin?'管理员':'用户'}}</template></el-table-column>
            <el-table-column prop="devices" label="设备" width="66"/>
            <el-table-column label="状态" width="84"><template #default="{row}"><el-tag :type="row.enabled?'success':'info'">{{row.enabled?'启用':'禁用'}}</el-tag></template></el-table-column>
            <el-table-column label="有效登录 / 最近登录" min-width="165"><template #default="{row}">{{row.sessions}} 个会话<small>{{time(row.last_login)}}</small></template></el-table-column>
            <el-table-column label="操作" width="255" fixed="right"><template #default="{row}">
              <el-button v-if="row.id===myId" link type="primary" @click="select('账号管理')">我的账号</el-button>
              <template v-else>
                <el-button link type="primary" @click="show('修改角色',row)">角色</el-button>
                <el-button v-if="!row.admin" link type="primary" @click="show('重置密码',row)">重置密码</el-button>
                <el-button link type="primary" @click="action('注销 '+row.email+' 的所有登录并断开连接？','/admin/users/'+row.id+'/logout','POST',{})">下线</el-button>
                <el-button link :type="row.enabled?'danger':'success'" @click="action('确认'+(row.enabled?'禁用':'启用')+' '+row.email+'？','/admin/users/'+row.id,'PATCH',{enabled:!row.enabled})">{{row.enabled?'禁用':'启用'}}</el-button>
              </template>
            </template></el-table-column>
          </el-table>
          <el-table v-else-if="tab==='账号管理'" :data="rows(personal)" empty-text="暂无登录记录">
            <el-table-column label="会话 ID" prop="id" min-width="280"/>
            <el-table-column label="登录时间" min-width="165"><template #default="{row}">{{time(row.created_at)}}</template></el-table-column>
            <el-table-column label="有效期至" min-width="165"><template #default="{row}">{{time(row.refresh_until)}}</template></el-table-column>
            <el-table-column label="操作" width="105"><template #default="{row}"><el-tag v-if="row.current_session">当前会话</el-tag><el-button v-else link type="danger" @click="action('注销此登录会话？','/auth/sessions/'+row.id)">注销</el-button></template></el-table-column>
          </el-table>
          <template v-else-if="tab==='设备管理'">
            <p class="help">首次连接时，在已登录的客户端输入对方设备码。对方选择「允许并信任」后，可从这里直接连接。</p>
            <el-table :data="rows(devices)" empty-text="没有匹配设备">
              <el-table-column label="设备名称 / 设备 ID" min-width="316"><template #default="{row}">
                <b>{{row.name}}</b>
                <el-button v-if="row.code" link type="primary" aria-label="复制设备码" @click="copy(row.code,'设备码')">{{formatCode(row.code)}} <el-icon><CopyDocument/></el-icon></el-button>
                <div class="uuid">{{row.id}} <el-button link type="primary" :icon="CopyDocument" aria-label="复制设备 ID" @click="copy(row.id)"/></div>
              </template></el-table-column>
              <el-table-column label="所属账号" prop="owner_name" min-width="138" show-overflow-tooltip/>
              <el-table-column label="系统 / 版本" min-width="118"><template #default="{row}">{{row.os}}<small>v{{row.version}}</small></template></el-table-column>
              <el-table-column label="状态 / 最后在线" min-width="164"><template #default="{row}"><el-tag :type="row.online?'success':'info'">{{!row.registered?'已注销':!row.owner_enabled?'账号禁用':!row.active?'已暂停':row.online?'在线':'离线'}}</el-tag><small>{{time(row.last_seen)}}</small></template></el-table-column>
              <el-table-column label="操作" width="246" fixed="right"><template #default="{row}">
                <el-button size="small" type="primary" :disabled="!row.online||!grantable(row.id)" :title="!row.online?'设备不在线':!grantable(row.id)?'目标未授权给当前账号下的设备':'用本机客户端连接'" @click="handoff(row.id)">连接</el-button>
                <template v-if="row.registered">
                  <el-button link type="primary" @click="show('重命名设备',row)">改名</el-button>
                  <el-button link type="primary" @click="action('确认'+(row.active?'暂停':'恢复')+' '+row.name+'？','/admin/devices/'+row.id,'PATCH',{enabled:!row.active})">{{row.active?'暂停':'恢复'}}</el-button>
                  <el-button link type="danger" @click="action('注销 '+row.name+' 并撤销其所有凭证与授权？','/devices/'+row.id)">注销</el-button>
                </template>
              </template></el-table-column>
            </el-table>
          </template>

          <el-table v-else-if="tab==='授权管理'" :data="rows(grants)" empty-text="暂无授权，请在被控设备上设置">
            <el-table-column label="控制端" min-width="255"><template #default="{row}">{{deviceName(row.source_id)}}<small>{{row.source_id}}</small></template></el-table-column>
            <el-table-column label="被控端" min-width="255"><template #default="{row}">{{deviceName(row.target_id)}}<small>{{row.target_id}}</small></template></el-table-column>
            <el-table-column label="方式" width="110"><template #default="{row}"><el-tag :type="row.trusted?'success':'info'">{{row.trusted?'可信设备':'逐次同意'}}</el-tag></template></el-table-column>
            <el-table-column label="授权时间" min-width="170"><template #default="{row}">{{time(row.created_at)}}</template></el-table-column>
            <el-table-column label="操作" width="100"><template #default="{row}"><el-button link type="danger" @click="action('撤销此授权并终止当前连接？','/devices/'+row.target_id+'/grants/'+row.source_id)">撤销</el-button></template></el-table-column>
          </el-table>
          <el-table v-else-if="tab==='审计日志'" :data="rows(logs)" empty-text="没有日志">
            <el-table-column prop="event" label="事件" min-width="200" />
            <el-table-column prop="user_id" label="用户 ID" min-width="250" />
            <el-table-column prop="subject" label="对象" min-width="250" />
            <el-table-column label="时间" min-width="175"><template #default="{row}">{{time(row.created_at)}}</template></el-table-column>
          </el-table>
          <el-table v-else :data="tab==='概览'?connections.slice(0,8):rows(connections)" empty-text="没有连接请求">
            <el-table-column label="来源设备" min-width="190"><template #default="{row}">{{deviceName(row.source_id)}}</template></el-table-column>
            <el-table-column label="目标设备" min-width="190"><template #default="{row}">{{deviceName(row.target_id)}}</template></el-table-column>
            <el-table-column label="连接状态" width="110"><template #default="{row}"><el-tag :type="row.state==='approved'?'success':row.state==='pending'?'warning':'info'">{{states[row.state]}}</el-tag></template></el-table-column>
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

          <el-pagination v-if="count>10" v-model:current-page="page" layout="total, prev, pager, next" :total="count" :page-size="10" background/>
        </section>
      </template>
    </main>
    <el-dialog :model-value="!!dialog" :title="dialog" width="min(440px,94vw)" @close="dialog=''" @closed="resetForm" destroy-on-close>
      <el-form label-position="top" @submit.prevent="save">
        <el-form-item v-if="dialog==='新增用户'||dialog==='重命名设备'" :label="dialog==='新增用户'?'登录账号或邮箱':'设备名称'">
          <el-input v-model.trim="form.name" autocomplete="off" required/>
        </el-form-item>
        <p v-else class="help">{{form.name||account}} · 操作后将注销该账号的所有登录</p>
        <el-form-item v-if="dialog==='新增用户'||dialog==='修改角色'" label="角色">
          <el-select v-model="form.role"><el-option label="普通用户" value="user"/><el-option label="管理员" value="admin"/></el-select>
        </el-form-item>
        <el-form-item v-if="dialog==='修改密码'" label="当前密码"><el-input v-model="form.old" type="password" autocomplete="current-password" required/></el-form-item>
        <template v-if="['新增用户','重置密码','修改密码'].includes(dialog)">
          <el-form-item label="新密码"><el-input v-model="form.password" required type="password" placeholder="12 至 128 字节" autocomplete="new-password" show-password/></el-form-item>
          <el-form-item label="确认密码"><el-input v-model="form.confirm" required type="password" autocomplete="new-password" show-password/></el-form-item>
        </template>
        <div class="actions"><el-button @click="dialog=''">取消</el-button><el-button type="primary" native-type="submit" :loading="busy">保存</el-button></div>
      </el-form>
    </el-dialog>
  </div>
</template>
