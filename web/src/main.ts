import { createApp } from 'vue'
import { ElDialog, ElIcon, ElPagination, ElSelect, ElOption, ElButton, ElForm, ElFormItem, ElInput, ElTable, ElTableColumn, ElTag } from 'element-plus'
import 'element-plus/dist/index.css'
import App from './App.vue'
import './style.css'

const app = createApp(App)
for (const component of [ElDialog, ElIcon, ElPagination, ElSelect, ElOption, ElButton, ElForm, ElFormItem, ElInput, ElTable, ElTableColumn, ElTag]) app.use(component)
app.mount('#app')

