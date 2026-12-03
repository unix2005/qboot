---
name: qboot-Oracle-ODPI-C-驱动
overview: 在 qboot 现有数据库抽象层下新增基于 ODPI-C 的 Oracle 驱动，按 MySQL 驱动模式接入注册、连接池、预处理、结果集、方言与构建体系，并补充可选构建与验证方案。
todos:
  - id: audit-vtable
    content: 使用 [subagent:code-explorer] 审计 q_db_ops_t 初始化与调用点
    status: completed
  - id: add-oracle-skeleton
    content: 新增 Oracle 驱动骨架、注册入口与事务回调
    status: completed
    dependencies:
      - audit-vtable
  - id: implement-oracle-core
    content: 实现 ODPI-C 连接、执行、绑定与结果集
    status: completed
    dependencies:
      - add-oracle-skeleton
  - id: build-integration
    content: 接入 CMake、安装、pkg-config 与 CMake config
    status: completed
    dependencies:
      - add-oracle-skeleton
  - id: tests-docs
    content: 补充单测、冒烟脚本与构建使用文档
    status: completed
    dependencies:
      - implement-oracle-core
      - build-integration
---

## User Requirements

在现有数据库访问框架中新增 Oracle 数据库驱动支持，使上层业务无需感知数据库差异即可连接 Oracle、执行 SQL、使用预处理语句、绑定参数并逐行读取结果。

## Product Overview

新增一个独立、可选启用的 Oracle 驱动模块。驱动使用统一的驱动注册入口和方言接口，支持 Oracle 的占位符、分页、事务与常用类型映射；缺少 Oracle 客户端依赖时不影响其他数据库模块构建。

## Core Features

- 通过统一数据源配置连接 Oracle，支持服务名或等效连接串。
- 支持普通 SQL 执行、查询语句结果集、受影响行数统计。
- 支持预处理语句、位置参数绑定、NULL、整数、浮点、字符串和二进制类型。
- 支持 Oracle 方言：占位符改写、OFFSET/FETCH 分页、序列与 RETURNING 使用策略。
- 适配事务开始语义，兼容现有事务提交与回滚流程。
- 提供可单测的 SQL 改写与方言逻辑，以及可选真库冒烟验证。

## 技术栈选择

- 现有工程：C11 和 CMake，库产物为 `libq_x.a`，并通过 `q_derive_shared()` 自动派生 `.so`。
- 复用抽象：`q_db.h` 中的 `q_db_ops_t`、`q_db_driver_t`、`q_dialect_t`、`q_dsn_t` 和驱动注册表。
- 数据库依赖：ODPI-C 作为可选开发依赖；运行期依赖 Oracle Instant Client 基础包。
- 构建策略：参照 MySQL 驱动的 `find_path` / `find_library` 模式；缺少 ODPI-C 时跳过 `libq_db_oracle`，不阻断其他模块。

## Implementation Approach

### 总体策略

新增独立 `libq_db_oracle`，按 MySQL 驱动的 vtable 注册模式实现完整 `q_db_ops_t`。通用层只做一处最小扩展：为事务开始提供可选回调，避免把 MySQL 的 `START TRANSACTION` 硬编码强加给 Oracle。

### 关键决策

1. **事务扩展**：在 `q_db_ops_t` 尾部追加可选 `tx_begin` 回调；`q_tx_begin()` 优先调用它，为空时保留现有行为。Oracle 使用无操作或 `SET TRANSACTION` 语义，COMMIT 和 ROLLBACK 继续走现有 `exec`。
2. **占位符改写**：框架 SQL 统一使用 `?`，Oracle 驱动在 prepare 和 exec 前改写为 `:1`、`:2`。扫描器需跳过单引号字符串、双引号标识符、行注释和块注释；若同时出现 `?` 与已有 `:name` 绑定，返回明确的 `Q_ERR_INVAL`，避免静默错绑。
3. **资源管理**：进程级懒初始化单个 `dpiContext`，以互斥锁保护首次创建，生命周期延续到进程退出；每个连接持有 `dpiConn`，每个语句持有 `dpiStmt`，结果集持有语句与列缓冲直到 `res_free`。
4. **结果映射**：NUMBER 整数映射为 `Q_VAL_INT`，浮点映射为 `Q_VAL_DOUBLE`，VARCHAR2、CHAR、DATE、TIMESTAMP、CLOB、RAW 等按字符串或字节映射为 `Q_VAL_STRING` 或 `Q_VAL_BLOB`；NULL 通过 ODPI-C 的 null 指示器判断。
5. **方言策略**：`placeholder` 为 `:`，分页生成 `OFFSET n ROWS FETCH NEXT m ROWS ONLY`，面向 Oracle 12c 及以上；不伪造 MySQL 风格的 `insert_id`，序列主键通过 SQL 显式使用 `NEXTVAL`，RETURNING 场景通过结果集返回。
6. **DSN 策略**：沿用 `oracle://user:pass@host:1521/service_name`；`dsn.name` 作为服务名，若其内容以 `(` 开头则视为完整 Oracle connect descriptor。

### 性能与可靠性

- SQL 改写为单次线性扫描 `O(n)`，仅在 prepare 或 exec 时执行一次，改写后的 SQL 存入驱动语句对象复用。
- 结果集保持流式语义，不一次性物化全部行；内存为 `O(列数 * 列缓冲上限)`。
- 预处理语句缓存继续依赖上层连接私有缓存，不在驱动内新增全局缓存，避免跨线程共享非线程安全的 `dpiStmt`。
- 主要瓶颈是 Oracle 网络往返和大字段缓冲；通过流式 fetch、合理列缓冲上限和现有慢 SQL 日志控制开销。

## Implementation Notes

- 在 `q_db_ops_t` 尾部追加字段，并同步 MySQL、Mock 和 Oracle 的位置初始化；通用层保留 fallback，确保现有调用方行为不变。
- ODPI-C 错误需通过官方错误接口提取并写入 `err`；不要记录 DSN 密码或绑定参数值，复用现有 `q_error` 和 `q_warn_cat("sql", ...)` 风格。
- Oracle 默认隐式开启事务，连接创建后不要启用自动提交；`tx_begin` 不执行 MySQL 专有语句。
- `q_value_t.str` 的有效期遵循现有契约：只在当前行有效，换到下一行或释放结果集后失效。
- 无结果集的 DML 返回 `res == NULL`，并填写 `affected`；`insert_id` 保持 0，避免误导上层。
- CMake 需把 `q_db_oracle` 加入共享库派生、安装目标、pkg-config 库清单、CMake config 依赖列表和系统私有链接库列表。
- 运行期需保证 Oracle Instant Client 可被动态加载；文档说明 `LD_LIBRARY_PATH` 或 `ldconfig` 配置。

## Architecture Design

```mermaid
flowchart LR
    App[业务或 Mapper] --> DB[q_db 通用层]
    DB --> Reg[驱动注册表]
    Reg --> My[q_db_mysql]
    Reg --> Ora[q_db_oracle]
    Reg --> Mock[q_db_mock]
    Ora --> SQL[占位符改写与方言]
    Ora --> Ctx[dpiContext 单例]
    Ctx --> Conn[dpiConn]
    Conn --> Stmt[dpiStmt]
    Stmt --> Res[流式结果集]
    Conn --> IC[Oracle Instant Client]
```

- `q_db` 保持统一入口、连接池、结果包装和事务 API。
- `q_db_oracle` 只负责 ODPI-C 资源生命周期、Oracle SQL 差异和类型映射。
- `q_db_oracle_int.h` 仅暴露纯逻辑辅助函数给单元测试，不安装为公开 API。

## Directory Structure

```text
/home/qiao/work/qboot/qboot/
├── db/
│   ├── include/q_db.h
│   │   # [MODIFY] 增加 q_db_register_oracle() 声明；在 q_db_ops_t 尾部增加可选 tx_begin 回调，并补充用途注释。
│   ├── src/db.c
│   │   # [MODIFY] q_tx_begin() 优先调用 ops->tx_begin，空指针时保留现有 START TRANSACTION fallback。
│   ├── driver/mysql/q_db_mysql.c
│   │   # [MODIFY] 更新 mysql_ops 初始化以匹配新增 tx_begin 字段，保持 MySQL 行为不变。
│   ├── driver/mock/q_db_mock.c
│   │   # [MODIFY] 更新 mock_ops 初始化以匹配新增 tx_begin 字段，保持 Mock 行为不变。
│   ├── driver/oracle/q_db_oracle.c
│   │   # [NEW] Oracle 驱动主实现。负责 dpiContext 懒初始化、连接、ping、close、exec、prepare、bind、execute、结果列信息、逐行 fetch、结果释放、错误映射、占位符改写、分页方言和注册入口。
│   ├── driver/oracle/q_db_oracle_int.h
│   │   # [NEW] 内部测试头。声明占位符改写、分页生成和类型映射等纯逻辑函数，不安装到公开 include 目录。
│   └── CMakeLists.txt
│       # [MODIFY] 参照 MariaDB 依赖发现方式查找 ODPI-C 头文件和库；新增 q_db_oracle 静态库并链接 q_db 与 ODPI-C；依赖缺失时跳过并打印说明。
├── CMakeLists.txt
│   # [MODIFY] 将 q_db_oracle 加入 QBOOT_ALL_LIBS、QBOOT_PC_LIBS 和系统依赖变量扫描列表，使动态库派生、安装、pkg-config 与 CMake config 生效。
├── cmake/qboot-config.cmake.in
│   # [MODIFY] 增加 q_db_oracle 导入目标及其对 q_db 的依赖，保持静态目标系统依赖传递。
├── tests/CMakeLists.txt
│   # [MODIFY] 在 q_db_oracle 目标存在时新增 test_db_oracle，链接 q_db_oracle、q_db 和 q_core。
├── tests/test_db_oracle.c
│   # [NEW] 纯逻辑单元测试。验证 ? 到 :n 改写、字符串和注释跳过、混合占位符拒绝、Oracle 分页生成、驱动注册与方言字段。
├── scripts/smoke_oracle.sh
│   # [NEW] 可选真库冒烟脚本。通过环境变量读取 DSN 和 SQL，验证连接、建表、预处理插入、查询、事务提交与回滚；默认不纳入 test_all.sh。
├── docs/BUILD.md
│   # [MODIFY] 增加 ODPI-C 和 Oracle Instant Client 依赖说明、可选构建日志、产物清单、静态链接顺序和运行期库路径配置。
├── docs/USAGE.md
│   # [MODIFY] 增加 q_db_register_oracle() 使用示例、oracle DSN 格式、事务注意事项和 RETURNING 使用策略。
├── docs/architecture-v1.md
│   # [MODIFY] 将 Oracle 从后期预留更新为实现状态，补充占位符改写、分页和事务适配决策。
└── README.md
    # [MODIFY] 更新数据库驱动支持列表和构建产物说明。
```

## Key Code Structures

```c
typedef struct q_db_ops {
    int  (*connect)(void **out, const q_dsn_t *dsn, char *err, size_t errlen);
    void (*close)(void *h);
    int  (*ping)(void *h, char *err, size_t errlen);

    int  (*exec)(void *h, const char *sql, size_t len, void **res,
                 uint64_t *affected, uint64_t *insert_id, char *err, size_t errlen);

    int  (*prepare)(void *h, void **stmt, const char *sql, size_t len,
                    int *nparams, char *err, size_t errlen);
    void (*stmt_close)(void *stmt);
    int  (*stmt_bind)(void *stmt, const q_value_t *params, int n, char *err, size_t errlen);
    int  (*stmt_exec)(void *stmt, void **res,
                      uint64_t *affected, uint64_t *insert_id, char *err, size_t errlen);

    int  (*res_cols)(void *res, const char ***names, int *ncols);
    int  (*res_row)(void *res, q_value_t *vals, int ncols, char *err, size_t errlen);
    void (*res_free)(void *res);

    int  (*tx_begin)(void *h, char *err, size_t errlen);
} q_db_ops_t;
```

## Agent Extensions

### SubAgent

- **code-explorer**
- Purpose: 审计 `q_db_ops_t` 的所有初始化点、调用链、CMake 目标和安装配置引用，确认新增 `tx_begin` 与 `q_db_oracle` 的完整影响面。
- Expected outcome: 输出需同步修改的文件清单、潜在遗漏点和共享库派生风险，避免事务兼容层或构建接线遗漏。