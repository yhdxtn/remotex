<script setup lang="ts">
import { computed, onUnmounted, ref, watch } from 'vue'
import { ElMessage, ElMessageBox, ElConfigProvider } from 'element-plus'
import zhCn from 'element-plus/es/locale/lang/zh-cn'
import { Grid, User, Monitor, Switch, Tickets, Setting, Plus, Refresh, Search, CopyDocument, SwitchButton, ArrowRight, Connection } from '@element-plus/icons-vue'

interface User { id:string; email:string; enabled:boolean; admin:boolean; devices:number; created_at:string; sessions:number; last_login:string|null }
interface Device { id:string; code:string; owner_id:string; name:string; os:string; version:string; owner_name:string; registered:boolean; active:boolean; owner_enabled:boolean; enabled:boolean; online:boolean; last_seen:string|null; can_launch:boolean }
interface EndpointPair {source_id:string; target_id:string; source_name:string; target_name:string; source_code:string; target_code:string; source_account:string; target_account:string}
interface Connection extends EndpointPair { id:string; state:string; created_at:string; ended_at:string|null }
interface Entry { id:number; event:string; actor:string; user_id:string|null; subject:string; created_at:string }
interface Grant extends EndpointPair {trusted:boolean;created_at:string}
interface LoginSession {id:string; current_session:boolean; created_at:string; refresh_until:string}
interface Policy {registration:boolean; allow_registration:boolean; connections:boolean; minutes:number; limit:number; revision:number}
interface Snapshot {
  totals:{ Users:number; Devices:number; OnlineUsers:number; OnlineDevices:number; Pending:number; Approved:number; Grants:number; P2P:number; TURN:number; Sent:number; Received:number }
  total:number
  users?:User[]; devices?:Device[]; connections?:Connection[]; audit?:Entry[]; grants?:Grant[]
}
const sections = ['概览','用户管理','设备管理','授权管理','连接管理','审计日志','系统设置','账号管理'] as const
type Section=(typeof sections)[number]
const lists:Partial<Record<Section,string>>={'概览':'connections','用户管理':'users','设备管理':'devices','授权管理':'grants','连接管理':'connections','审计日志':'audit'}
const icons=[Grid,User,Monitor,Connection,Switch,Tickets,Setting,User]
const tab=ref<Section>('概览')
const myId=ref('')
const personal=ref<LoginSession[]>([])
const page=ref(1)
const size=ref(10)
const account=ref('')
const email=ref('')
const password=ref('')
const error=ref('')
const busy=ref(false)
const loading=ref(false)
const filter=ref('')
const term=ref('')
const state=ref('')
const snapshot=ref<Snapshot>()
const policy=ref<Policy>()
const savedPolicy=ref<Policy>()
const policyDirty=computed(()=>JSON.stringify(policy.value)!==JSON.stringify(savedPolicy.value))
const lastUpdate=ref<Date>()
const status=ref(false)
let access=''
let refresh=''
let epoch=0
let sequence=0
let renewal:Promise<void>|undefined
let timer:ReturnType<typeof setInterval>|undefined
let debounce:ReturnType<typeof setTimeout>|undefined
const time=(value:string|null)=>value?new Date(value).toLocaleString('zh-CN',{hour12:false}):'—'
const states:Record<string,string>={pending:'待同意',approved:'已授权',denied:'已拒绝',ended:'已终止',expired:'已过期'}
const formatCode=(code:string)=>code?.replace(/(\d{3})(\d{3})(\d{3})/,'$1 $2 $3')
function bytes(n:number) {
  const power=Math.min(4,Math.floor(Math.log(Math.max(n,1))/Math.log(1024)))
  return (n/1024**power).toFixed(power?1:0)+' '+['B','KiB','MiB','GiB','TiB'][power]
}
const cards=computed(()=>{
  const t=snapshot.value?.totals
  if(!t)return []
  return [
    {name:'用户总数',n:t.Users,i:1,hint:'在线账号 '+t.OnlineUsers},
    {name:'设备总数',n:t.Devices,i:2,hint:'在线设备 '+t.OnlineDevices},
    {name:'已授权会话',n:t.Approved,i:4,hint:'待审批 '+t.Pending},
    {name:'活跃连接',n:t.P2P+t.TURN,i:4,hint:'P2P '+t.P2P+' · TURN '+t.TURN}
  ]
})
const count=computed(()=>tab.value==='账号管理'?personal.value.length:(snapshot.value?.total??0))
const originalRole=ref('')
async function jsonRequest(path:string,method='GET',body?:unknown,authenticated=true):Promise<any>{
  const session=epoch
  const initialToken=access
  const send=()=>fetch('/api'+path,{
    method,cache:'no-store',signal:AbortSignal.timeout(12000),
    headers:{...(body===undefined?{}:{'Content-Type':'application/json'}),...(authenticated?{Authorization:'Bearer '+access}:{})},
    body:body===undefined?undefined:JSON.stringify(body)
  })
  let response=await send()
  if(session!==epoch) throw Error('登录状态已变更')
  if(response.status===401 && authenticated && refresh &&
     (await response.clone().json().catch(()=>({}))).error==='authentication_required'){
    if(initialToken===access) {
      renewal??=(async()=>{
        const tokens=await jsonRequest('/auth/refresh','POST',{refresh_token:refresh},false)
        if(session!==epoch)return
        access=tokens.access_token
        refresh=tokens.refresh_token
      })().finally(()=>{if(session===epoch)renewal=undefined})
      try{await renewal}catch{
        if(session===epoch)clear()
        throw Error('会话已过期，请重新登录。')
      }
    }
    if(session!==epoch)throw Error('登录状态已变更')
    response=await send()
  }
  if(!response.ok){
    const value=await response.json().catch(()=>({}))
    const errors:Record<string,string>={
      settings_changed:'另一位管理员已修改设置，请刷新后重试',invalid_settings:'请检查并发上限和授权时长',
      invalid_filter:'请缩短搜索内容并检查筛选条件',authentication_required:'登录已过期，请重新登录',
      transition_unavailable:'会话状态已经变化，请刷新列表',device_not_found:'设备已失效，请刷新列表',
      account_exists:'该登录账号已存在',device_grant_required:'请先在目标设备上信任当前控制端',invalid_device:'设备名称或 ID 无效',protected_admin:'管理员请在账号管理中自行修改密码',invalid_user:'无法对当前账号进行此操作',invalid_password:'新密码需要 12 至 128 字节',invalid_email_or_password:'请输入邮箱或 3 至 64 位账号，密码需要 12 至 128 字节',invalid_credentials:'账号或密码错误。', admin_required:'该账号没有管理员权限。',
      try_again_later:'请求频率过高，请稍后再试。', dependency_unavailable:'服务依赖暂不可用。',
    }

    if(authenticated && session===epoch && ['admin_required','authentication_required'].includes(value.error))clear()
    throw Error(errors[value.error]??('请求失败（HTTP '+response.status+'）'))
  }
  return response.status===204?undefined:response.json()
}

function clear(){
  epoch++
  sequence++
  clearInterval(timer)
  clearTimeout(debounce)
  renewal=undefined
  access=refresh=account.value=password.value=myId.value=''
  dialog.value=''
  resetForm()
  snapshot.value=lastUpdate.value=policy.value=savedPolicy.value=undefined
  personal.value=[]
  status.value=loading.value=false
  tab.value='概览'
  state.value=term.value=filter.value=''
  page.value=1
}

function report(reason:unknown){
  error.value=reason instanceof Error?reason.message:'网络请求失败，请重试。'
  if(account.value)ElMessage.error(error.value)
}

async function load(background=false){
  if(!account.value || (background && (loading.value || busy.value || dialog.value || document.hidden || policyDirty.value)))return
  const id=++sequence
  loading.value=true
  try{
    if(tab.value==='系统设置'){
      const value:Policy=await jsonRequest('/admin/settings')
      if(id!==sequence)return
      if(background && policyDirty.value)return
      savedPolicy.value=value
      policy.value={...value}
    }else if(tab.value==='账号管理'){
      const sessions:LoginSession[]=await jsonRequest('/auth/sessions')
      if(id!==sequence)return
      personal.value=sessions
    }else{
      const overview=tab.value==='概览'
      const params=new URLSearchParams({section:lists[tab.value]!,page:String(page.value),page_size:String(overview?8:size.value),q:term.value,state:state.value})
      const [value,health]=await Promise.all([
        jsonRequest('/admin/snapshot?'+params),
        overview?jsonRequest('/health','GET',undefined,false).then(()=>true,()=>false):false
      ])
      if(id!==sequence)return
      if(value.total===undefined)throw Error('服务端版本过低，请先升级 RemoteX API')
      snapshot.value=value
      if(overview)status.value=health
    }
    if(tab.value!=='概览' && page.value>1 && (page.value-1)*size.value>=count.value){
      page.value=Math.max(1,Math.ceil(count.value/size.value))
      return
    }
    error.value=''
    lastUpdate.value=new Date()
  }catch(reason){
    if(id===sequence || !account.value) {
      if(background)error.value='自动刷新失败，显示上次成功加载的内容。'
      else report(reason)
    }
  }finally{ if(id===sequence)loading.value=false }
}

function select(value:Section,query='',mode=''){
  if(tab.value===value && !query && !mode && value==='系统设置')return
  if(tab.value==='系统设置' && policyDirty.value && !window.confirm('离开将放弃未保存的更改，继续吗？'))return
  clearTimeout(debounce)
  policy.value=savedPolicy.value=undefined
  if (tab.value!==value) {
    snapshot.value=lastUpdate.value=undefined
    personal.value=[]
  }
  tab.value=value
  filter.value=term.value=query
  state.value=mode
  page.value=1
}
function search(value:string){
  clearTimeout(debounce)
  debounce=setTimeout(()=>{page.value=1;term.value=value.trim()},280)
}
function refreshPage(){
  if(policyDirty.value && !window.confirm('刷新将放弃未保存的更改，继续吗？'))return
  void load()
}
watch([tab,page,size,term,state],()=>{
  if(!account.value)return
  void load()
})
async function run(task:()=>Promise<void>){
  if(busy.value){ElMessage.info('上一项操作正在提交，请稍候');return}
  busy.value=true
  error.value=''
  try{await task()}catch(reason){report(reason)}finally{busy.value=false}
}
const login=()=>run(async()=>{
  const value=await jsonRequest('/auth/login','POST',{email:email.value,password:password.value},false)
  password.value=''
  access=value.access_token
  refresh=value.refresh_token
  if(!value.admin){
    try{await jsonRequest('/auth/logout','POST')}finally{clear()}
    throw Error('该账号没有管理员权限。')
  }
  account.value=value.email
  myId.value=value.user_id
  timer=setInterval(()=>void load(true),15000)
  void load()
})
const logout=()=>run(async()=>{
  try{await jsonRequest('/auth/logout','POST')}finally{clear()}
})
function restorePolicy(){if(savedPolicy.value)policy.value={...savedPolicy.value}}
function savePolicy(){
  const value=policy.value
  if(!value || !policyDirty.value)return
  void run(async()=>{
    const {registration,connections,limit,minutes,revision}=value
    if(!Number.isInteger(limit)||!Number.isInteger(minutes))throw Error('并发上限和授权时长必须是整数')
    await jsonRequest('/admin/settings','PUT',{registration,connections,limit,minutes,revision})
    ElMessage.success('设置已生效')
    await load()
  })
}
const dialog=ref('')
const form=ref({id:'',name:'',role:'user',password:'',old:'',confirm:''})
function resetForm(){form.value={id:'',name:'',role:'user',password:'',old:'',confirm:''}}
function show(title:string,row?:User|Device){
  resetForm()
  if(row){
    form.value.id=row.id
    form.value.name='email' in row?row.email:row.name
    if('admin' in row)originalRole.value=form.value.role=row.admin?'admin':'user'
  }
  dialog.value=title
}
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
    if(dialog.value==='修改角色' && f.role===originalRole.value)return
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
        <div class="tools"><span v-if="lastUpdate" class="caption">更新于 {{lastUpdate.toLocaleTimeString()}}</span><el-button :icon="Refresh" @click="refreshPage" :loading="loading">刷新</el-button></div>
      </header>
      <p v-if="error" role="alert" class="error">{{error}}</p>
      <div v-if="loading && !lastUpdate" class="health" role="status">正在加载{{tab}}…</div>
      <section v-if="tab==='系统设置' && policy" class="table-panel settings">
        <h2>访问策略</h2>
        <el-form label-position="top" @submit.prevent="savePolicy" :disabled="busy">
          <div class="setting">
            <div><b>用户自行注册</b><small>{{policy.allow_registration?'通过平台注册接口创建普通账号':'部署配置已关闭公开注册，管理员仍可创建账号'}}</small></div>
            <el-switch v-model="policy.registration" :disabled="!policy.allow_registration" aria-label="用户自行注册"/>
          </div>
          <div class="setting">
            <div><b>允许发起远程连接</b><small>关闭后暂停新的连接请求与审批，已建立的会话按原授权到期。</small></div>
            <el-switch v-model="policy.connections" aria-label="允许发起远程连接"/>
          </div>
          <div class="setting">
            <div><b>单次授权时长（分钟）</b><small>对新批准的会话生效，范围为 1 至 15 分钟。</small></div>
            <el-input-number v-model="policy.minutes" :min="1" :max="15" :precision="0" aria-label="单次授权时长"/>
          </div>
          <div class="setting">
            <div><b>同时授权会话上限</b><small>全平台共享，填 0 表示不限制。</small></div>
            <el-input-number v-model="policy.limit" :min="0" :max="10000" :precision="0" aria-label="同时授权会话上限"/>
          </div>
          <div class="actions">
            <el-button :disabled="!policyDirty" @click="restorePolicy()">还原</el-button>
            <el-button type="primary" native-type="submit" :loading="busy" :disabled="!policyDirty">保存设置</el-button>
          </div>
        </el-form>
      </section>
      <template v-else-if="snapshot || (tab==='账号管理' && lastUpdate)">
        <div v-if="tab==='概览'" class="cards">
          <button v-for="c in cards" class="metric" :key="c.name" @click="select(sections[c.i],'',c.i===4?'live':'')"><el-icon><component :is="icons[c.i]"/></el-icon><p>{{c.name}}</p><strong>{{c.n}}</strong><small>{{c.hint}}</small></button>
        </div>
        <div v-if="tab==='概览' && snapshot" class="health">
          <span :class="['dot',{ok:status}]"></span>{{status?'API、PostgreSQL 与 Redis 正常':'健康检查失败'}}
          <span class="caption">主机累计上报　发送 {{bytes(snapshot.totals.Sent)}}　接收 {{bytes(snapshot.totals.Received)}}</span>
          <el-button link type="primary" @click="select('授权管理')">授权设备对 {{snapshot.totals.Grants}}</el-button>
        </div>
        <div v-if="tab==='账号管理'" class="health profile"><el-icon><User/></el-icon><div><b>{{account}}</b><small>管理员 · {{myId}}</small></div><el-button @click="show('修改密码')">修改密码</el-button></div>
        <section class="table-panel" :aria-busy="loading">
          <div class="table-head">
            <h2>{{tab==='概览'?'最近连接':tab==='账号管理'?'登录会话':tab+' · '+count}}</h2>
            <div class="tools">
              <el-select v-if="tab==='连接管理'" v-model="state" aria-label="连接状态" style="width:130px" @change="page=1">
                <el-option label="全部状态" value=""/><el-option label="待处理与进行中" value="live"/>
                <el-option v-for="(label,key) in states" :label="label" :value="key" :key="key"/>
              </el-select>
              <el-input v-if="!['概览','账号管理'].includes(tab)" v-model="filter" @input="search" maxlength="64" :prefix-icon="Search" clearable :placeholder="tab==='设备管理'?'名称、设备码、账号或 ID':'搜索名称、账号或 ID'" aria-label="筛选当前列表" />
              <el-button v-if="tab==='用户管理'" type="primary" :icon="Plus" @click="show('新增用户')">新增用户</el-button>
              <el-button v-if="tab==='概览'" link type="primary" @click="select('连接管理')">查看全部<el-icon><ArrowRight/></el-icon></el-button>
            </div>
          </div>
          <el-table v-if="tab==='用户管理'" :data="snapshot?.users ?? []" empty-text="没有匹配用户">
            <el-table-column label="登录账号 / 用户 ID" min-width="235"><template #default="{row}"><b>{{row.email}}</b><small>{{row.id}}</small></template></el-table-column>
            <el-table-column label="角色" width="85"><template #default="{row}">{{row.admin?'管理员':'用户'}}</template></el-table-column>
            <el-table-column label="设备" width="66"><template #default="{row}"><el-button link type="primary" @click="select('设备管理',row.id)">{{row.devices}}</el-button></template></el-table-column>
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
          <el-table v-else-if="tab==='账号管理'" :data="personal.slice((page-1)*size,page*size)" empty-text="暂无登录记录">
            <el-table-column label="会话 ID" prop="id" min-width="280"/>
            <el-table-column label="登录时间" min-width="165"><template #default="{row}">{{time(row.created_at)}}</template></el-table-column>
            <el-table-column label="有效期至" min-width="165"><template #default="{row}">{{time(row.refresh_until)}}</template></el-table-column>
            <el-table-column label="操作" width="105"><template #default="{row}"><el-tag v-if="row.current_session">当前会话</el-tag><el-button v-else link type="danger" @click="action('注销此登录会话？','/auth/sessions/'+row.id)">注销</el-button></template></el-table-column>
          </el-table>
          <template v-else-if="tab==='设备管理'">
            <p class="help">首次连接时，在已登录的客户端输入对方设备码。对方选择「允许并信任」后，可从这里直接连接。</p>
            <el-table :data="snapshot?.devices ?? []" empty-text="没有匹配设备">
              <el-table-column label="设备名称 / 设备 ID" min-width="316"><template #default="{row}">
                <b>{{row.name}}</b>
                <el-button v-if="row.code" link type="primary" aria-label="复制设备码" @click="copy(row.code,'设备码')">{{formatCode(row.code)}} <el-icon><CopyDocument/></el-icon></el-button>
                <div class="uuid">{{row.id}} <el-button link type="primary" :icon="CopyDocument" aria-label="复制设备 ID" @click="copy(row.id)"/></div>
              </template></el-table-column>
              <el-table-column label="所属账号" prop="owner_name" min-width="138" show-overflow-tooltip/>
              <el-table-column label="系统 / 版本" min-width="118"><template #default="{row}">{{row.os}}<small>v{{row.version}}</small></template></el-table-column>
              <el-table-column label="状态 / 最后在线" min-width="164"><template #default="{row}"><el-tag :type="row.online?'success':'info'">{{!row.registered?'已注销':!row.owner_enabled?'账号禁用':!row.active?'已暂停':row.online?'在线':'离线'}}</el-tag><small>{{time(row.last_seen)}}</small></template></el-table-column>
              <el-table-column label="操作" width="246" fixed="right"><template #default="{row}">
                <el-button size="small" type="primary" :disabled="!row.online||!row.can_launch" :title="!row.online?'设备不在线':!row.can_launch?'目标未授权给当前账号下的设备':'用本机客户端连接'" @click="handoff(row.id)">连接</el-button>
                <template v-if="row.registered">
                  <el-button link type="primary" @click="show('重命名设备',row)">改名</el-button>
                  <el-button link type="primary" @click="action('确认'+(row.active?'暂停':'恢复')+' '+row.name+'？','/admin/devices/'+row.id,'PATCH',{enabled:!row.active})">{{row.active?'暂停':'恢复'}}</el-button>
                  <el-button link type="danger" @click="action('注销 '+row.name+' 并撤销其所有凭证与授权？','/devices/'+row.id)">注销</el-button>
                </template>
              </template></el-table-column>
            </el-table>
          </template>

          <el-table v-else-if="tab==='授权管理'" :data="snapshot?.grants ?? []" empty-text="暂无授权，请在被控设备上设置">
            <el-table-column label="控制端" min-width="255"><template #default="{row}"><b>{{row.source_name}}</b><small>{{row.source_account}} · {{formatCode(row.source_code)}}</small><small>{{row.source_id}}</small></template></el-table-column>
            <el-table-column label="被控端" min-width="255"><template #default="{row}"><b>{{row.target_name}}</b><small>{{row.target_account}} · {{formatCode(row.target_code)}}</small><small>{{row.target_id}}</small></template></el-table-column>
            <el-table-column label="方式" width="110"><template #default="{row}"><el-tag :type="row.trusted?'success':'info'">{{row.trusted?'可信设备':'逐次同意'}}</el-tag></template></el-table-column>
            <el-table-column label="授权时间" min-width="170"><template #default="{row}">{{time(row.created_at)}}</template></el-table-column>
            <el-table-column label="操作" width="100"><template #default="{row}"><el-button link type="danger" @click="action('撤销此授权并终止当前连接？','/devices/'+row.target_id+'/grants/'+row.source_id)">撤销</el-button></template></el-table-column>
          </el-table>
          <el-table v-else-if="tab==='审计日志'" :data="snapshot?.audit ?? []" empty-text="没有日志">
            <el-table-column prop="event" label="事件" min-width="200" />
            <el-table-column label="操作账号 / 用户 ID" min-width="250"><template #default="{row}">{{row.actor||'系统或设备'}}<small>{{row.user_id}}</small></template></el-table-column>
            <el-table-column prop="subject" label="对象" min-width="250" />
            <el-table-column label="时间" min-width="175"><template #default="{row}">{{time(row.created_at)}}</template></el-table-column>
          </el-table>
          <el-table v-else :data="snapshot?.connections ?? []" empty-text="没有连接请求">
            <el-table-column label="来源设备" min-width="190"><template #default="{row}"><b>{{row.source_name}}</b><small>{{row.source_account}} · {{formatCode(row.source_code)}}</small></template></el-table-column>
            <el-table-column label="目标设备" min-width="190"><template #default="{row}"><b>{{row.target_name}}</b><small>{{row.target_account}} · {{formatCode(row.target_code)}}</small></template></el-table-column>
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

          <ElConfigProvider v-if="tab!=='概览' && count>10" :locale="zhCn">
            <el-pagination v-model:current-page="page" v-model:page-size="size" :page-sizes="[10,25,50,100]" @size-change="page=1" layout="total, sizes, prev, pager, next" :total="count" :pager-count="5" background/>
          </ElConfigProvider>
        </section>
      </template>
    </main>
    <el-dialog :model-value="!!dialog" :title="dialog" width="min(440px,94vw)" @close="dialog=''" @closed="resetForm" :close-on-click-modal="false" :close-on-press-escape="!busy" :show-close="!busy" destroy-on-close>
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
        <div class="actions"><el-button :disabled="busy" @click="dialog=''">取消</el-button><el-button type="primary" native-type="submit" :disabled="dialog==='修改角色' && form.role===originalRole" :loading="busy">保存</el-button></div>
      </el-form>
    </el-dialog>
  </div>
</template>
