# pg_hashids for openGauss

`pg_hashids` 是 PostgreSQL 的短 ID 生成扩展，基于 Hashids 算法把整数（或多个整数）
编码成短字符串，并支持反向解码。本仓库是 **pg_hashids 1.3.0** 的 openGauss 移植版。

- 上游项目：<https://github.com/iCyberon/pg_hashids>
- 上游版本：`pg_hashids.control` 中 `default_version = '1.3'`（1.3.0 发布包）
- 内置算法库：hashids.c 1.2.1（<https://github.com/tzvetkoff/hashids.c>）
- 许可证：Mulan PSL v2（合入 `opengauss/Plugin` 仓要求）；上游原始代码为 MIT，版权与来源声明保留在文件头与本文件第 8 节

## 1. 功能与 SQL 接口

| 函数 | 返回 | 说明 |
| --- | --- | --- |
| `id_encode(bigint [, salt [, min_length [, alphabet]]])` | `text` | 单个整数编码 |
| `id_encode(bigint[] [, salt [, min_length [, alphabet]]])` | `text` | 多个整数编码到同一个字符串 |
| `id_decode(text [, salt [, min_length [, alphabet]]])` | `bigint[]` | 解码为整数数组 |
| `id_decode_once(text [, salt [, min_length [, alphabet]]])` | `bigint` | 只取第一个整数 |
| `hash_encode(...)` | `text` | 1.x 早期兼容接口，内部调用 `id_encode` |
| `hash_decode(text, text, int)` | `int` | 1.x 早期兼容接口，内部调用 `id_decode_once` |

可选参数必须按 `salt → min_length → alphabet` 的顺序给出，且编码与解码必须完全一致，
否则不能还原。

```sql
SELECT id_encode(1001);                                   -- jNl
SELECT id_encode(1234567, 'This is my salt');             -- Pdzxp
SELECT id_encode(1234567, 'This is my salt', 10);         -- PlRPdzxpR7
SELECT id_encode(1234567, 'This is my salt', 10,
                 'abcdefghijABCDxFGHIJ1234567890');       -- 3GJ956J9B9

SELECT id_decode('PlRPdzxpR7', 'This is my salt', 10);    -- {1234567}
SELECT id_decode_once('jNl');                              -- 1001
```

## 2. 上游实现分析

### 2.1 分层结构

```
SQL 层（20 个函数：16 个 id_* 重载 + 4 个 hash_* 兼容函数）
  └── C 入口 4 个：id_encode / id_encode_array / id_decode / id_decode_once
        └── hashids 算法库：hashids_init* / hashids_encode* / hashids_decode*
              └── 内存：palloc0 / pfree（上游已改为 PG 内存上下文）
```

SQL 层只做重载声明与参数个数分派，真正的算法全部在 `hashids.cpp` 中；C 入口负责
参数提取、结果类型转换（`text` / `bigint[]` / `bigint`）和错误上报。

### 2.2 初始化（`hashids_init3`）

1. 对传入的 alphabet 去重，检查长度不小于 16、且不含空格和制表符。
2. 从 alphabet 中摘出默认分隔符 `cfhistuCFHISTU`，得到 separators；用 salt 做一致性
   洗牌（`hashids_shuffle`）。
3. 若分隔符不足（alphabet/separators > 3.5），从 alphabet 头部补充；否则截断。
4. 用 salt 洗牌 alphabet，再从中取出约 `alphabet_length / 12` 个字符作为 guards。
5. 为剩下来的 alphabet 分配两份副本 `alphabet_copy_1/2`，编码/解码时反复洗牌使用。

初始化完成后，同一个 hashids 对象即可无状态地处理任意多组数字。

### 2.3 编码（`hashids_encode`）

1. **lottery 字符**：`numbers_hash = Σ(number % (i + 100))`，取
   `alphabet[numbers_hash % alphabet_length]` 作为输出首字符。
2. **逐个数编码**：
   - 用 `lottery + salt + alphabet` 组成盐串；
   - 用该盐对 `alphabet_copy_1` 洗牌；
   - 以洗牌后的 alphabet 为基数（base-N）做进制转换，结果再反转；
   - 若后面还有数字，用 `number_copy % (ch + i)` 选一个 separator 连接。
3. **最小长度填充**：输出长度小于 `min_length` 时，先加 guard 字符，再按“左右各取
   半个 alphabet”的方式循环填充，直到达到最小长度。
4. 返回字符串长度，调用方按 `hashids_estimate_encoded_size` 预分配缓冲区
   （估计值额外 +2，避免快速 log2/ceil 偶尔少算 1 字节）。

### 2.4 解码（`hashids_decode`）

1. 若设置了 `min_length`，跳过 guard 之前的填充字符。
2. 取首字符作为 lottery，重建同样的盐串，先洗牌一次。
3. 逐个字符查表得到其在当前 alphabet 中的下标，累加 `number = number * N + index`。
4. 遇到 separator 就保存当前数字，重新洗牌 alphabet，继续解析下一个数。
5. `hashids_numbers_count` 会先扫描一遍，用于分配数组和识别非法字符；
   `hashids_decode` 的返回值必须与之一致才是合法结果。

### 2.5 内存与错误处理

- 所有临时对象使用 `palloc0`，函数结束前 `pfree`，无需额外内存上下文。
- 算法库通过 `hashids_errno` 传递错误码，C 入口 `hashids_error()` 映射为
  `ereport(ERROR, ...)`，包括内存不足、alphabet 过短、alphabet 含空白、非法 hash。
- 数组结果由 `new_intArrayType()` 手工构造（参考 contrib/intarray），省去逐元素
  `construct_array` 的开销。

### 2.6 算法特性

- 编码是**确定性混淆**，不是加密：没有密钥强度，不能防止暴力枚举，只用于隐藏自增 ID。
- `salt` 只影响字符置换；`min_length` 只影响填充长度，不增加信息熵。
- 解码不校验“hash 是否由本人生成”。任意符合字符集的字符串都能解出某个数字，
  业务上若需要防篡改，应额外加签名/校验位。

## 3. openGauss 移植改造

| 差异点 | openGauss 现状 | 本移植的处理 |
| --- | --- | --- |
| 编译语言 | contrib 扩展源码为 `.cpp`，用 g++ / `-std=c++14` 编译 | 源文件改为 `hashids.cpp`、`pg_hashids.cpp`，按 C++ 语法整改 |
| 符号导出 | `PG_FUNCTION_INFO_V1`、`PG_MODULE_MAGIC` 内部使用 `extern "C"`，C++ 默认名称修饰会使 SQL 找不到函数 | 每个 SQL 入口增加 `extern "C" PGDLLEXPORT Datum ...` 声明 |
| 构建系统 | 源码树 contrib 构建（`src/Makefile.global` + `contrib/contrib-global.mk`），也提供 `pg_config`/PGXS 路径 | `Makefile` 同时支持两种方式，清理 `-fPIE` 并显式加 `-fPIC` |
| ArrayType 布局 | openGauss 的 `ArrayType` 没有 `dimensions[1]` 柔性成员，dims/lbound 位于结构体之后 | 不直接访问布局，统一使用 `ARR_NDIM/ARR_DIMS/ARR_LBOUND/ARR_DATA_PTR/ARR_OVERHEAD_NONULLS` |
| 线程模型 | 单进程多线程（不是 PG 的进程模型） | `hashids_errno` 改为 `__thread` 线程局部变量，避免并发串扰 |
| C++ 类型检查 | 不允许 `void*` 隐式转换，字符串字面量/`const` 规则更严格 | 补充显式类型转换；算法逻辑不变 |
| 数组输入 | 可能为空数组、多维数组、含 NULL | 空数组编码为空串；多维数组、含 NULL、非 bigint[] 明确报错 |
| 解码缓冲区 | 原实现把 `int64*` 强转为 `unsigned long long*` | 使用独立 `uint64` 缓冲区，再逐元素转回 `int64`，避免别名问题 |
| 健壮性 | 原实现对 NULL salt、超长 salt、负 `min_length` 依赖未定义行为 | NULL salt 等价空串；超长 salt 安全截断；负 `min_length` 报错；解码返回值校验 |

> 说明：openGauss 社区代码规范推荐使用 `securec.h` 安全函数。本移植优先保持与上游
> 算法的逐字节一致，未替换 `strncpy/memmove` 等调用；若要合入 openGauss Plugin 仓，可按
> 社区评审意见再做一轮安全函数整改（替换点集中在 `hashids_shuffle` 与 `hashids_init3`）。

## 4. 目录结构

```
contrib/pg_hashids/
├── Makefile
├── pg_hashids.control
├── pg_hashids--1.3.sql              # 全新安装
├── pg_hashids--1.0--1.1.sql         # 升级脚本（保持上游兼容）
├── pg_hashids--1.1--1.2.sql
├── pg_hashids--1.2--1.3.sql
├── pg_hashids--1.2.1--1.3.sql
├── hashids.h
├── hashids.cpp                      # Hashids 算法库
├── pg_hashids.cpp                   # openGauss C 入口
├── sql/pg_hashids.sql               # 回归测试
├── expected/pg_hashids.out
├── LICENSE
└── README.md
```

## 5. 编译与安装

### 5.1 在 openGauss 源码树中编译（推荐）

```bash
# 1. 拷贝到 contrib
cp -r contrib/pg_hashids $CODE_BASE/contrib/pg_hashids

# 2. 准备 openGauss 编译环境（按实际路径修改）
export CODE_BASE=/path/to/openGauss-server
export GAUSSHOME=$CODE_BASE/dest
export BINARYLIBS=/path/to/binarylibs
export PATH=$GAUSSHOME/bin:$PATH
export LD_LIBRARY_PATH=$GAUSSHOME/lib:$LD_LIBRARY_PATH

# 3. 编译安装
cd $CODE_BASE/contrib/pg_hashids
make -j4
make install
```

前提是内核已经完成过一次编译，`$CODE_BASE/src/Makefile.global` 已生成。
也可以把目录加入 openGauss 的 contrib 构建流程，随 `build.sh` 一起编译。

### 5.2 基于已安装的 openGauss（PGXS）

```bash
export GAUSSHOME=/path/to/openGauss
export PATH=$GAUSSHOME/bin:$PATH
export LD_LIBRARY_PATH=$GAUSSHOME/lib:$LD_LIBRARY_PATH

make USE_PGXS=1
make USE_PGXS=1 install
```

若发行版未提供 `pg_config`，请使用 5.1 的源码树方式。

### 5.3 创建扩展

以数据库管理员身份连接任意数据库执行：

```sql
CREATE EXTENSION pg_hashids;
```

扩展的 `.so` 安装到 `$GAUSSHOME/lib/postgresql/`，控制文件和 SQL 安装到
`$GAUSSHOME/share/postgresql/extension/`。安装后无需重启数据库。

## 6. 验证

### 6.1 回归测试

```bash
cd $CODE_BASE/contrib/pg_hashids
make installcheck
```

`sql/pg_hashids.sql` 与 `expected/pg_hashids.out` 沿用上游测试向量，用于确认移植后
输出与 PostgreSQL 版本逐字节一致（`jNl`、`Pdzxp`、`PlRPdzxpR7`、`3GJ956J9B9`）。

### 6.2 手工验证数组与边界值

```sql
-- 多数值编码/解码
SELECT id_decode(id_encode(ARRAY[1,2,3]));                       -- {1,2,3}
SELECT id_decode(id_encode(ARRAY[1,2,3], 'This is my salt'));    -- {1,2,3}

-- 负数和 64 位边界（按无符号 64 位编码，解码后还原同一 bit 模式）
SELECT id_decode_once(id_encode(-1));                            -- -1
SELECT id_decode_once(id_encode(9223372036854775807));           -- 9223372036854775807

-- min_length 只影响长度
SELECT length(id_encode(1, '', 10));                             -- 10

-- 非法 alphabet 应报错
SELECT id_encode(1, '', 0, 'abc');
-- ERROR: alphabet is too short
```

## 7. 已知限制

- 仅支持 `bigint`；负数按二进制补码转换为无符号 64 位参与编码，解码后仍是原负数。
- 不支持多维数组；数组元素不允许 NULL（与上游一致）。
- `hash_decode` 的 SQL 返回类型仍是 `INT`，C 层返回 `BIGINT`。这是上游 1.x 的兼容
  行为，超大值请使用 `id_decode_once`。
- 未暴露 `hashids_decode_safe`（解码后重新编码比对）接口，与上游 SQL 接口一致。
- Hashids 不是加密算法，不应作为安全边界使用。
- 本仓库在 Windows 工作区完成源码分析与静态整改，未在真实 openGauss 实例上执行
  编译/回归；合入前请在目标 openGauss 版本（建议 5.0 及以上）上执行第 5、6 节步骤。

## 8. 许可证

本模块按 **Mulan PSL v2（木兰宽松许可证第 2 版）** 发布，与 `opengauss/Plugin` 仓保持一致，
完整文本见 `LICENSE`。

本模块源自 `pg_hashids` 1.3.0 及其内置的 `hashids.c` 1.2.1，原始代码采用 MIT 许可证，
`Copyright (c) 2013 Magnus Persson`。该版权声明保留在 `hashids.h`、`hashids.cpp`、
`pg_hashids.cpp` 的文件头中，符合 MIT 对保留版权与许可声明的要求。
