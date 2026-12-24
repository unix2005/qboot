export interface ApiResult<T> {
  code: number
  message?: string
  data: T
}

export interface Role {
  role_id: string
  role_code: string
  role_name: string
  role_desc?: string | null
  role_sort_no?: number | null
}

export interface Permission {
  perm_id: string
  parent_perm_id: string | null
  perm_code: string
  perm_name: string
  perm_type: number
  menu_path: string | null
  sort_order?: number
}

export interface FuncRef {
  func_id: number
}

export interface DataPermission {
  data_type: string
  data_id: string
  source: 'USER' | 'ROLE'
}

export interface UserPermission {
  roles: Role[]
  permissions: Permission[]
  funcs: FuncRef[]
  dataPermissions: DataPermission[]
}

export interface OrgNode {
  orgId: number
  orgShortName: string
  parentOrgId: number
  children?: OrgNode[]
}

export interface PageResult<T> {
  total: number
  offset: number
  size: number
  items: T[]
}
