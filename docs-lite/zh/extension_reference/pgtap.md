# pgtap

## 概述

pgtap 提供 SQL 测试断言和 TAP 文本输出，扩展版本为 1.2.0。可以检查表达式、查询结果、异常、性能及数据库对象定义，并组织测试函数的运行。

## 限制

- 无需手动配置 `shared_preload_libraries`。
- 安装完整的 1.2.0 扩展，不提供独立 core/schema 拆分包、历史升级链或 Perl pg_prove 客户端。
- 断言失败通常返回 not ok 文本，不直接使 SQL 报错；自动化程序需解析 TAP，不能仅检查 gsql 退出码。
- 相等断言 is 涉及关键字，应使用 `"is"(...)` 或 schema 限定形式。
- 会话计数器使用临时 Astore 表，保存点回滚会回退断言编号。
- 物化结果比较不支持 EXECUTE 带参数的预备语句，明确报 0A000。
- 分区、策略等断言范围以 openGauss 当前支持的目录和功能为准；不支持的结构化异常诊断字段留空。
- 默认不支持删除本扩展。将 `support_extended_features` 设为 `on` 并重启实例后，若没有其他对象依赖本扩展，即可执行 `DROP EXTENSION`。

## 安装

编译环境要求请参见[搭建轻量版编译环境](https://docs.opengauss.org/zh/docs/latest-lite/compilation_guide/setting_up_the_build_environment.html)。以下命令需要已通过 configure/Make 完成编译的 openGauss 轻量版源码树。

将 [Plugin 仓](https://atomgit.com/opengauss/Plugin)中的 `contrib/pgtap` 放入该源码树的 `contrib` 目录，在 openGauss 源码根目录下单独编译安装：

```bash
make -C contrib/pgtap all install
```

本插件为纯 SQL 扩展，上述命令用于准备并安装扩展文件，不生成独立共享库。

每个安装或测试连接需保留已有 behavior_compat_options 并加入 accept_empty_str 和 bind_procedure_searchpath。后者使测试函数按 search_path 解析插件函数。以下语句保留已有选项并补齐缺少的项。

在目标数据库执行以下语句：

```sql
SELECT set_config('behavior_compat_options',
    array_to_string(ARRAY(
        SELECT DISTINCT option_name
        FROM unnest(string_to_array(current_setting('behavior_compat_options'), ',')
             || ARRAY['accept_empty_str', 'bind_procedure_searchpath']) AS option_name
        WHERE option_name <> ''), ','), false);
CREATE EXTENSION pgtap;
```

管理员创建扩展，普通用户在具备相关对象权限后运行断言。自定义 schema 中的测试函数可显式限定插件函数名。

## 接口参考

多数断言有带描述文本和省略描述的重载，涉及目录名称时建议显式使用 name、text、name[] 等类型。

| 功能 | 代表接口与行为 |
|---|---|
| 计划与完成 | plan(n)、no_plan()、finish()；声明数量、动态计数与结束诊断 |
| 基础断言 | ok、pass、fail、is、isnt、cmp_ok、isa_ok |
| 文本匹配 | alike/ialike、unalike/unialike、matches/imatches、doesnt_match 等 LIKE/正则匹配 |
| 异常 | throws_ok、throws_like、throws_ilike、throws_matching、throws_imatching、lives_ok |
| 集合 | set_eq/ne/has/hasnt，忽略顺序与重复次数 |
| 多重集 | bag_eq/ne/has/hasnt，保留重复次数 |
| 有序结果 | results_eq/ne、row_eq、is_empty、isnt_empty；按接口支持 SQL、数组、游标重载 |
| 表与列 | has_table、has_column、columns_are、col_type_is、col_not_null、默认值及 check 断言 |
| 约束与索引 | 主键、唯一键、外键、fk_ok、索引类型/列/表达式/属性等断言 |
| 函数与类型 | has_function、function_returns、strict/volatility/definer 等属性；域、枚举、复合类型断言 |
| 其他目录对象 | schema、视图、物化视图、外表、序列、触发器、规则、语言、数据库、表空间、cast、operator、opclass、extension |
| 角色与权限 | 角色属性、成员关系以及数据库、表、列、函数、schema、序列、FDW/server 等权限断言 |
| 分区与策略 | is_partitioned、partitions_are、is_partition_of、policies_are、policy_cmd_is、policy_roles_are |
| 耗时 | performs_ok、performs_within；结果受环境负载影响 |
| 测试组织 | skip、todo、todo_start/end、diag、findfuncs、do_tap、runtests |
| 版本信息 | pgtap_version、pg_version、pg_version_num、os_name |

runtests 支持测试函数与 setup/teardown/startup/shutdown 生命周期。检查默认表达式或异常文本时，应以原生反解析及诊断输出为准。

## 使用示例

以下示例选取常用断言，假定扩展安装在 public。每组在事务内运行，最后回滚示例对象和测试计数。

### 基础断言与表结构检查

```sql
BEGIN;
CREATE TABLE tap_example(id integer PRIMARY KEY, label text NOT NULL)
WITH (storage_type=astore);
INSERT INTO tap_example VALUES (1, 'Alice'), (2, 'Bob');
SELECT plan(10);
SELECT ok(1 + 1 = 2, '布尔断言');
SELECT "is"('Alice'::text, 'Alice'::text, '文本相等');
SELECT isnt(1, 2, '不相等');
SELECT cmp_ok(3, '>', 2, '运算符比较');
SELECT has_table('public'::name, 'tap_example'::name, '表存在');
SELECT has_column('public'::name, 'tap_example'::name, 'label'::name, '列存在');
SELECT col_type_is('public'::name, 'tap_example'::name, 'label'::name,
    'text'::text, '列类型'::text);
SELECT col_not_null('public'::name, 'tap_example'::name, 'label'::name, '非空列');
SELECT has_pk('public'::name, 'tap_example'::name, '存在主键');
SELECT results_eq('SELECT id FROM tap_example ORDER BY id', ARRAY[1,2], '查询结果');
SELECT * FROM finish();
ROLLBACK;
```

返回 1..10 计划行和 10 条 ok；断言失败则返回 not ok 及诊断信息。

### 异常、文本与结果集合

```sql
BEGIN;
SELECT * FROM no_plan();
SELECT throws_ok('SELECT 1/0', '22012'::char(5), NULL, '捕获除零异常');
SELECT lives_ok('SELECT 42', '语句正常执行');
SELECT alike('abcdef'::text, 'abc%', 'LIKE 匹配');
SELECT matches('abc123'::text, '^abc[0-9]+$', '正则匹配');
SELECT set_eq('VALUES (1),(2),(2)', 'VALUES (2),(1)', '忽略顺序和重复次数');
SELECT bag_eq('VALUES (1),(1),(2)', 'VALUES (2),(1),(1)', '保留重复次数');
SELECT is_empty('SELECT 1 WHERE false', '空结果');
SELECT * FROM finish();
ROLLBACK;
```

no_plan 用于事先无法确定断言数量的测试，finish 输出最终计数。

### 组织测试函数

```sql
BEGIN;
CREATE SCHEMA tap_example_suite;
CREATE FUNCTION tap_example_suite.test_one() RETURNS SETOF text
AS $$ BEGIN RETURN NEXT public.ok(1 + 1 = 2, '测试函数'); END; $$ LANGUAGE plpgsql;
SELECT * FROM runtests('tap_example_suite'::name, '^test_');
ROLLBACK;
```

runtests 查找并运行匹配的测试函数，支持 startup、setup、teardown、shutdown 生命周期函数。

## 删除扩展

```sql
DROP EXTENSION pgtap;
```
